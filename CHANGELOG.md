# TurboWallpaper releases

## 0.5.0-rc.1 · OLED care, performance profiles and diagnostics

This is a prerelease. v0.4.0 remains the latest stable download. No v0.5.0 performance
measurements have been recorded yet. See
[docs/v0.5.0-verification.md](docs/v0.5.0-verification.md) for passed automated
checks and open hardware, visual and benchmark verification.

- Include Windows 10 x64 support from build 19041 and pause behind maximized
  apps even when the taskbar remains visible. The fullscreen preference
  controls both fullscreen and maximized apps.
- Add opt-in OLED care for the wallpaper layer: dim-after timer, 10–80% dim
  opacity, black-after timer that suspends playback, five-second preview, and
  Fill-only pixel shift (at most ±2 px on a 16-step loop, one step per minute).
  Manual pause/stop and existing suspension reasons retain priority; the
  compositor cover fails open and reports an unavailable state. Default off.
- Add Original, Balanced and Eco performance profiles as runtime upper limits,
  with native-video preference in Eco and optional **Use Eco on battery** with
  one-second AC/battery debounce. Caps are not saved into wallpaper settings.
  Default Original; battery override default off.
- Add on-demand diagnostics with a bounded 32-event ring, 1 Hz GUI sampling only
  while the Diagnostics tab is visible and not minimized, process CPU/memory
  and presentation measurements, and allowlisted safe reports (text/JSON) for
  GUI copy and CLI. No background profiler or new telemetry.
- Add Settings tabs for General, OLED care, Performance and Diagnostics, tray
  profile and OLED actions, and v0.5 IPC controls (`profile`, `oled`,
  `diagnostics`, `policy reset`, `status_v5`). Existing playback settings,
  commands and legacy status clients remain compatible; a missing, malformed
  or newer policy file uses safe defaults while preserving unreadable bytes
  until explicit `policy reset`.
- Automated checks on 2026-12-23: release build and CTest 12/12
  (`depth-uninstall`, `library`, `visual-options`, `overlay`, `audio`,
  `analysis`, `catalog`, `cli`, `state`, `policy`, `pipe`, `diagnostics`), plus
  isolated controller/CLI and GUI smoke checks against temporary test profiles.
  Manual OLED/compositor/HDR/DPI/battery checks, installer and MSIX upgrade
  checks on real devices and performance benchmarks remain open.

## 0.4.0 · Prism

- Turn photos into live wallpapers with mouse parallax and cinematic camera movement. Six built-in scenes include depth maps. Import your own map or generate one locally with the optional AI engine.
- Adjust color, bloom and particles. Save presets or keep different effects for each wallpaper. Use **Hold to compare** to check the original.
- Open the library and effects from Home, preview Fill and Fit on your display, and click slider values for exact adjustments.
- Manage the optional depth engine and cache independently from the GUI or PowerShell.

The stable release uses the RC2 application code. Windows 11 acceptance checks covered HDR, display reconnection, sleep and wake, startup, browser video and audio output changes. After an Explorer restart, the running app reattached to the new desktop and resumed rendering without losing the wallpaper selection.

## 0.4.0-rc.2 · Prism

- Reduced tearing around foreground edges when moving the mouse with 3D depth enabled.
- Redrew sliders to prevent visual trails. Hold Shift while dragging for finer control, use the arrow keys to step, or click a value to type it. Hover over settings for help.
- Redesigned Home around the wallpaper preview. Open Effects or built-in wallpapers directly from Home. Import multiple files or folders from Library.
- Preview Fill and Fit on the selected display before applying changes.
- Added an animated Skyline to the README with a still version for reduced motion.

## 0.4.0-rc.1 · Prism

- Apply a JPEG, PNG, BMP or TIFF photo as your wallpaper. Still photos render once until something changes.
- Open **Effects** for color grading, bloom, fog, particles, presets and per-wallpaper settings. Video grading can fall back to native playback if it cannot keep up.
- Try six built-in 1440p scenes with depth maps. Start with **Library → Built-in → Ronin** and try **Cinematic drift** under **Effects → 3D Depth**.
- Import a grayscale depth map or install the optional local AI engine. The engine downloads about 155 MiB once. Photos stay local. Parallax simulates depth and cannot reveal scenery hidden behind foreground objects.
- Manage the engine and generated maps independently from the GUI or PowerShell. Run `turbowallpaper depth usage --json` to check disk usage.

### Windows checks and remaining validation

On one Windows 11 PC, two 10-second 4K60 samples each reported 600 frames with zero drops. Native playback averaged 0.49% CPU and 0.22% GPU 3D. Grading with bloom averaged 0.62% CPU and 3.44% GPU 3D. Results vary with hardware and load.

A 60-minute hidden photo rendering test presented 76,995 frames. Private memory ranged from 97.74 to 98.50 MiB after warm-up. This test exercised the renderer separately from the desktop scheduler.

The hardware checks pending at RC1 were completed before the stable release.

## 0.3.0 · Resonance

- Turn on **Music visualizer** to see Spectrum or Waveform react to the
  default Windows audio output. Audio stays local. Capture starts disabled.
- Use automatic wallpaper colors, grayscale, custom colors or gradients.
  Add bass pulse, adjust placement and save overrides per wallpaper.
  Reset defaults preserves the on/off switch.
- Choose **Built-in** from the Library dropdown for eight original, silent
  16-second 1440p30 loops. The first launch adds them without changing playback.
  Sun and moon edges use soft transitions. Highlights drift and vary in
  brightness, including the rim of Solar Eclipse.
- Home mirrors the playing video while in front. Inactive windows use a
  cached still. The Visualizer tab draws audio over a still.
- PowerShell supports visualizer controls and JSON diagnostics, including
  saved preferences when the controller is offline.

### Performance on one Windows 11 PC

The 0.3 candidate used live system audio on a 2560 × 1440 desktop.
These are 15-second process averages after warmup with controls hidden,
fullscreen playback allowed and Spectrum set to 30 FPS when enabled.
CPU is normalized across logical processors. GPU percentages sum matching
engine counters. The 0.1.1 baseline is repeated for comparison.

| Video and mode | CPU % | GPU 3D % | GPU decode % | Working set MiB | Overlay frames |
|---|---:|---:|---:|---:|---:|
| 1080p30 · 0.1.1 | 0.14 | 0.19 | 1.74 | 112 | — |
| 1080p30 · off | 0.09 | 0.07 | 1.57 | 126 | 0 |
| 1080p30 · on | 0.45 | 1.39 | 2.10 | 132 | 451 |
| 1080p30 · paused | 0.01 | 0 | 0 | 126 | 0 |
| 4K60 · 0.1.1 | 0.71 | 0.85 | 16.02 | 250 | — |
| 4K60 · off | 1.05 | 2.26 | 24.75 | 266 | 0 |
| 4K60 · on | 1.12 | 1.89 | 17.47 | 268 | 451 |
| 4K60 · paused | 0 | 0 | 0 | 204 | 0 |

No video drops were reported in the short benchmark matrix. Neither counter
advanced while paused. GPU load varied between runs, especially at 4K.
On the updated build, the latest audio packet was 7.6 ms old on average
at overlay presentation (12.4 ms p95, 35 nonzero observations). This
excludes display scan-out and does not measure end-to-end response.

### Extended check and known limitations

A 60-minute mixed-use run on the earlier candidate sampled the process
361 times across clip switches, silence and manual adjustments. Private
memory fluctuated from 237 to 535 MiB and ended at 298 MiB. No sustained
increase was apparent. This run preceded the live Home preview and bundled
scenes. A separate Home test verified motion, pause and resume.

One AV1 loop reported 266 dropped frames around the time a user saw
transient color artifacts in Chrome. CPU and memory rose and GPU decode
activity disappeared from a spot check. The cause is unconfirmed.
Reopening the same 1440p60 clip showed GPU decode activity and zero drops
over 725 frames. Try SDR H.264 if AV1 playback is unstable.

Silence and recovery were observed. A physical output switch was not
confirmed. The test MSIX validates packaging only. Store certification
and signed distribution remain pending.

## 0.2.0 · Skyline

The new dashboard shows a static wallpaper preview, recently applied clips and
five colors sampled from the video. Import a folder once, search your library
and mark favorites. Use the Library and Palette commands from PowerShell.
Local files stay in place. The installer upgrades the previous version in place.

### Windows checks

On a 2560 × 1440 desktop with fullscreen playback allowed, 15-second samples
after warmup gave the following process averages. Working set is in MiB.
GPU columns sum per-process engine utilization percentages. Results are
specific to this machine and the two clips, with controls hidden.

| Version and video | CPU % | GPU 3D % | GPU decode % | Working set | Dropped |
|---|---:|---:|---:|---:|---:|
| 0.1.1 · 1080p30 | 0.14 | 0.19 | 1.74 | 112 | 0 |
| 0.2 candidate · 1080p30 | 0.10 | 0.10 | 1.43 | 135 | 0 |
| 0.1.1 · 4K60 | 0.71 | 0.85 | 16.02 | 250 | 0 |
| 0.2 candidate · 4K60 | 0.65 | 1.03 | 17.21 | 274 | 0 |

The candidate used about 23–24 MiB more working set in these short runs
following thumbnail generation. Private memory fell during both samples.
Six local H.264 and HEVC clips were indexed twice with cache reuse. HEVC
depends on available Windows codecs. A corrupt replacement kept the previous
wallpaper active. Offscreen UI checks covered 100–200% DPI, keyboard
traversal, compact layout and simulated high contrast.

The Windows installer is unsigned. Windows may show a SmartScreen prompt.
Store distribution is pending.
