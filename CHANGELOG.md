# TurboWallpaper releases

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
