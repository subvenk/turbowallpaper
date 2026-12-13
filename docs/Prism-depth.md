# Optional automatic photo depth

Prism can generate a depth map from a local photo with Depth Anything V2
Small. The worker processes each requested photo once, then exits. The app can
reuse the generated map for parallax. Manually imported maps work with the
standard TurboWallpaper installation.

## Set up the worker

Use 64-bit Python 3.12 on Windows 11. Run the following from the TurboWallpaper
source folder, where `scripts\Prism-Depth.py` is available. The virtual
environment keeps the dependencies separate from your other Python packages.

```powershell
$engine = Join-Path $env:LOCALAPPDATA 'TurboWallpaper\depth-engine'
New-Item -ItemType Directory -Path $engine -Force
py -3.12 -m venv (Join-Path $engine '.venv')
$depthPython = Join-Path $engine '.venv\Scripts\python.exe'
& $depthPython -m pip install numpy Pillow onnxruntime-directml
Copy-Item -LiteralPath '.\scripts\Prism-Depth.py' -Destination $engine
```

For a CPU-only environment, use `onnxruntime` in the install command in place
of `onnxruntime-directml`. Install one of the two runtime packages in the
virtual environment. The DirectML package can also run inference on the CPU.
[ONNX Runtime installation](https://onnxruntime.ai/docs/install/)

Download the full-precision `onnx/model.onnx` export and save it as
`depth-anything-v2-small.onnx` inside `$engine`. Download the companion
`onnx/model.onnx_data` into the same folder with its original filename.
The model uses one RGB NCHW float input and one relative-depth output. The Small model
uses Apache 2.0. The upstream Base, Large and Giant weights have
noncommercial terms. [Small ONNX export](https://huggingface.co/onnx-community/depth-anything-v2-small-ONNX/blob/main/onnx/model.onnx) · [Upstream license information](https://github.com/DepthAnything/Depth-Anything-V2#license)

The controller looks in `%LOCALAPPDATA%\TurboWallpaper\depth-engine` for
these three paths.

| Path | Purpose |
| --- | --- |
| `.venv\Scripts\python.exe` | Worker interpreter and installed dependencies |
| `Prism-Depth.py` | Worker entry point |
| `depth-anything-v2-small.onnx` | Local model graph |
| `model.onnx_data` | Companion model weights for the documented export |

Select a still image and choose **Generate depth** in TurboWallpaper. The
worker reads the photo and model locally and writes a 16-bit grayscale PNG
with lighter values for nearer surfaces. It uses DirectML when available and
can retry on CPU. Preparation follows the Small model’s RGB normalization
and patch size. The PNG follows the source’s oriented aspect ratio.
[Model preprocessing](https://huggingface.co/onnx-community/depth-anything-v2-small-ONNX/blob/main/preprocessor_config.json)

## Check the worker directly

```powershell
& $depthPython (Join-Path $engine 'Prism-Depth.py') `
    (Join-Path $engine 'depth-anything-v2-small.onnx') `
    'D:\Wallpapers\Mountain.png' 'D:\Wallpapers\Mountain-depth.png'
```

Choose a writable folder for the output. The worker writes an adjacent
`.part` file and moves it into place after saving the complete PNG. A
successful run returns exit code 0. Errors go to standard error. If the
worker reports a flat map, use a manually prepared depth map or check how the
source looks with a simpler camera drift.
