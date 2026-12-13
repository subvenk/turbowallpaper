"""Generate a relative depth map once for a local TurboWallpaper image."""

import argparse
import os
from pathlib import Path
import sys
import warnings


PATCH_SIZE = 14
REFERENCE_SIZE = 518
MAX_DYNAMIC_SIZE = 770
MAX_IMAGE_SIDE = 16384
MAX_IMAGE_PIXELS = 64 * 1024 * 1024
MAX_MODEL_BYTES = 256 * 1024 * 1024
_FLOAT_INPUTS = {"tensor(float)", "tensor(float16)"}


def model_dimension(value):
    if isinstance(value, int) and value > 0:
        if value < PATCH_SIZE or value > 1024 or value % PATCH_SIZE:
            raise ValueError("Model image axes must be multiples of 14 between 14 and 1024.")
        return value
    return None


def model_size(shape, image_size):
    if len(shape) != 4 or (isinstance(shape[0], int) and shape[0] != 1):
        raise ValueError("Expected a single-image NCHW depth model.")
    if isinstance(shape[1], int) and shape[1] != 3:
        raise ValueError("Expected a three-channel RGB depth model.")
    height, width = (model_dimension(axis) for axis in shape[2:])
    if width and height:
        return width, height
    image_width, image_height = image_size
    if width:
        scale = width / image_width
    elif height:
        scale = height / image_height
    else:
        scale = min(REFERENCE_SIZE / min(image_size), MAX_DYNAMIC_SIZE / max(image_size))

    def aligned(value):
        return min(MAX_DYNAMIC_SIZE, max(PATCH_SIZE * 2, round(value / PATCH_SIZE) * PATCH_SIZE))

    return width or aligned(image_width * scale), height or aligned(image_height * scale)


def decode_photo(path, image, image_ops):
    with image.open(path) as source:
        if source.format not in {"BMP", "JPEG", "PNG", "TIFF"}:
            raise ValueError("Choose a BMP, JPEG, PNG or TIFF photo.")
        width, height = source.size
        if max(width, height) > MAX_IMAGE_SIDE or width * height > MAX_IMAGE_PIXELS:
            raise ValueError("Photo dimensions exceed the wallpaper limit.")
        orientation = source.getexif().get(274, 1)
        oriented_size = (height, width) if orientation in (5, 6, 7, 8) else source.size
        # JPEG can reduce its decode allocation before reading any pixels.
        source.draft("RGB", (1200, 1200))
        source.thumbnail((1200, 1200), image.Resampling.LANCZOS)
        photo = image_ops.exif_transpose(source)
        rgba = photo.convert("RGBA")
        rgb = image.new("RGB", rgba.size)
        rgb.paste(rgba, mask=rgba.getchannel("A"))
        return rgb, oriented_size


def depth_plane(result, np):
    depth = np.asarray(result, dtype=np.float32)
    while depth.ndim > 2 and depth.shape[0] == 1:
        depth = depth[0]
    if (
        depth.ndim != 2
        or min(depth.shape) < 2
        or max(depth.shape) > 2048
        or not np.isfinite(depth).all()
    ):
        raise ValueError("Expected a finite, single-channel depth image in the model output.")
    return depth


def estimate(model, photo, oriented_size, ort, np, image):
    directml = "DmlExecutionProvider"
    cpu = "CPUExecutionProvider"
    available = ort.get_available_providers()
    candidates = [provider for provider in (directml, cpu) if provider in available]
    if not candidates:
        raise ValueError("ONNX Runtime did not provide DirectML or CPU inference.")
    errors = []
    for provider in candidates:
        session = None
        try:
            options = ort.SessionOptions()
            options.enable_mem_pattern = False
            options.execution_mode = ort.ExecutionMode.ORT_SEQUENTIAL
            options.intra_op_num_threads = min(2, os.cpu_count() or 1)
            options.inter_op_num_threads = 1
            options.add_session_config_entry("session.intra_op.allow_spinning", "0")
            options.log_severity_level = 3
            providers = [directml, cpu] if provider == directml and cpu in available else [provider]
            session = ort.InferenceSession(str(model), sess_options=options, providers=providers)
            inputs = session.get_inputs()
            if len(inputs) != 1 or inputs[0].type not in _FLOAT_INPUTS:
                raise ValueError("Expected one float32 or float16 RGB tensor input.")
            input_info = inputs[0]
            size = model_size(input_info.shape, oriented_size)
            pixels = np.asarray(photo.resize(size, image.Resampling.BICUBIC), dtype=np.float32) / 255
            mean = np.array([0.485, 0.456, 0.406], dtype=np.float32)
            std = np.array([0.229, 0.224, 0.225], dtype=np.float32)
            values = ((pixels - mean) / std).transpose(2, 0, 1)[None, ...]
            dtype = np.float16 if input_info.type == "tensor(float16)" else np.float32
            tensor = np.ascontiguousarray(values, dtype=dtype)
            outputs = session.get_outputs()
            if not outputs:
                raise ValueError("The model has no depth output.")
            output_name = next((item.name for item in outputs if item.name == "predicted_depth"), outputs[0].name)
            depth, = session.run([output_name], {input_info.name: tensor})
            return depth_plane(depth, np)
        except Exception as error:
            # A DirectML adapter or graph can fail while the same export works on CPU.
            errors.append(f"{provider} {error}")
        finally:
            session = None
    raise RuntimeError("Depth inference failed. " + " | ".join(errors))


def depth_image(depth, size, np, image):
    # The relative-depth Small model assigns larger values to closer surfaces.
    low, high = np.percentile(depth, (2, 98))
    if high - low < 1e-6:
        raise ValueError("The model returned a nearly flat depth map.")
    relative = np.clip((depth - low) / (high - low), 0, 1).astype(np.float32)
    scale = min(1, 1024 / max(size))
    width, height = (max(1, round(side * scale)) for side in size)
    # Restore the photo's aspect ratio. Extremely thin photos need their
    # original dimensions to avoid crossing the native renderer's tolerance.
    ratio = (width * size[1]) / (height * size[0])
    if not 0.996 <= ratio <= 1.004:
        width, height = size
    plane = image.fromarray(relative).resize((width, height), image.Resampling.BILINEAR)
    normalized = np.clip(np.asarray(plane) * 65535, 0, 65535).round().astype(np.dtype("<u2"))
    return image.fromarray(normalized)


def publish(result, output):
    # The controller supplies a unique output path per job and removes its
    # adjacent .part file if it has to terminate the worker.
    partial = output.with_name(output.name + ".part")
    stream = partial.open("xb")
    try:
        with stream:
            result.save(stream, format="PNG")
            stream.flush()
            os.fsync(stream.fileno())
        partial.replace(output)
    finally:
        partial.unlink(missing_ok=True)


def main(argv=None):
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("model", type=Path, help="Local Depth Anything V2 Small ONNX export")
    parser.add_argument("photo", type=Path, help="Local source photo")
    parser.add_argument("output", type=Path, help="Output grayscale PNG")
    args = parser.parse_args(argv)
    try:
        model, photo, output = (path.resolve() for path in (args.model, args.photo, args.output))
        if model.suffix.lower() != ".onnx" or not model.is_file() or not 0 < model.stat().st_size <= MAX_MODEL_BYTES:
            raise ValueError("Choose a local .onnx model up to 256 MiB.")
        if output.suffix.lower() != ".png" or output in (model, photo) or not output.parent.is_dir():
            raise ValueError("Choose a separate PNG output in an existing folder.")
        if not photo.is_file():
            raise ValueError("The source photo is missing.")
    except (OSError, ValueError) as error:
        print(error, file=sys.stderr)
        return 3

    try:
        import numpy as np
        import onnxruntime as ort
        from PIL import Image, ImageOps
    except (ImportError, OSError) as error:
        print(f"Install NumPy, Pillow and ONNX Runtime in the depth environment. {error}", file=sys.stderr)
        return 4

    try:
        ort.disable_telemetry_events()
        with warnings.catch_warnings():
            warnings.simplefilter("error", Image.DecompressionBombWarning)
            image, size = decode_photo(photo, Image, ImageOps)
        depth = estimate(model, image, size, ort, np, Image)
        result = depth_image(depth, size, np, Image)
    except Exception as error:
        print(error, file=sys.stderr)
        return 5

    try:
        publish(result, output)
    except OSError as error:
        print(f"Cannot publish the depth PNG. {error}", file=sys.stderr)
        return 6
    return 0


if __name__ == "__main__":
    try:
        sys.exit(main())
    except KeyboardInterrupt:
        sys.exit(130)
