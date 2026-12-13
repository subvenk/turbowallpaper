# Optional automatic photo depth

Prism can generate a depth map from a local photo with Depth Anything V2
Small. The worker processes each requested photo once, then exits. The app can
reuse the generated map for parallax. Manually imported maps work with the
standard TurboWallpaper installation.

## Install from the app

Open **Effects → 3D Depth** and select **Install AI depth**. The download
is about 155 MiB and needs 500 MiB of free space during setup. The installed
engine uses about 270 MiB, plus up to 512 MiB for cached depth maps. Setup
works while a video is playing and does not require administrator access.

The installer downloads embedded Python from python.org, runtime packages
from PyPI and the model from Hugging Face. It uses Windows curl and tar,
checks each download against a pinned SHA-256 digest, and tests the model
before making the engine available. You can cancel and retry. Setup preserves
existing manual installations. If setup reports an incomplete folder, move
`%LOCALAPPDATA%\TurboWallpaper\depth-engine` aside and retry.

Once installed, apply a photo and click **Generate depth**. The worker runs
locally and exits after generating the map. Importing your own grayscale PNG
or using a built-in depth scene requires no download.

## Manage AI depth from PowerShell

~~~powershell
turbowallpaper depth install
turbowallpaper depth usage
$usage = turbowallpaper depth usage --json | ConvertFrom-Json
$usage | Select-Object installed, engine_bytes, cache_bytes, cached_maps
~~~

The usage command works with the controller closed. Sizes in JSON are byte
counts. Unreadable sizes are `null` and the command exits with a nonzero code.
Installation waits for the verified engine to be ready. An existing installation
is reused without downloading it again.

Run `turbowallpaper depth clear-cache` to remove generated maps or
`turbowallpaper depth uninstall` to remove the engine while keeping the maps.
Both default to **No**. For unattended use, append `--yes` to the chosen
command. Check `$LASTEXITCODE` for zero before continuing.

## Free up space

**Effects → 3D Depth** shows the size of the installed AI engine and the
total size of completed, generated depth maps. **Clear cache** removes only
these generated maps after confirmation. It works even after uninstalling
the engine. Photos, manually imported maps, built-in scenes and the engine
stay in place. Select **Generate depth** to recreate a cleared map.

Select **Effects → 3D Depth → Uninstall AI depth** and confirm. This removes
the local model, worker and dedicated Python environment, freeing about
270 MiB for a standard installation. Photos, imported maps and cached maps
stay available. Wait for generation to finish or cancel it first. Use
**Install AI depth** again whenever you want to generate new maps.

## Manual setup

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
