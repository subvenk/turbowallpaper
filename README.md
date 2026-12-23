<p align="center">
  <img src="assets/skyline-idle.svg" width="380" alt="Blue R34 Skyline idling with glowing taillights and exhaust vapor">
</p>
<h1 align="center">TurboWallpaper</h1>

Turn a local video or photo into a live wallpaper on Windows. Add depth,
particles and a music visualizer that picks up the colors of your wallpaper.
Control playback from the native app, the system tray or PowerShell.

**[Download the Windows 11 x64 installer](https://github.com/subvenk/turbowallpaper/releases/latest/download/TurboWallpaper-Setup-x64.exe)** · [Portable ZIP](https://github.com/subvenk/turbowallpaper/releases/latest/download/TurboWallpaper-win-x64.zip)

**[v0.4.0 · Prism](https://github.com/subvenk/turbowallpaper/releases/tag/v0.4.0)** is the latest stable release. Try **Home → Built-in → Ronin**, then open **Edit effects → 3D Depth** and choose **Mouse parallax**. The six included depth scenes work offline without installing the optional AI engine.

<picture>
  <source media="(prefers-reduced-motion: reduce)" srcset="assets/skyline.png">
  <img src="assets/scenes.webp" alt="Three built-in live wallpapers in motion — Emerald Sky, Solar Eclipse and Ultraviolet" width="840">
</picture>

*Three of the eight included video wallpapers, shown at 2× speed.* [See how to apply one](#demos) · [See the music visualizer](#music-visualizer)

While Home is in front, the preview shares the desktop video surface.
Switching apps or tabs, minimizing, pausing or using high contrast brings
back the cached still. No second video decoder runs for the preview.

## OLED care, profiles and diagnostics (v0.5.0-rc.1 preview)

[Download the preview installer for Windows 10 and 11 x64](https://github.com/subvenk/turbowallpaper/releases/download/v0.5.0-rc.1/TurboWallpaper-Setup-x64.exe)
or [see the preview notes and portable ZIP](https://github.com/subvenk/turbowallpaper/releases/tag/v0.5.0-rc.1).
OLED care and automatic Eco on battery start off. The default profile is Original.
Hardware, visual and performance checks
are tracked in [the v0.5.0 verification checklist](docs/v0.5.0-verification.md);
no v0.5.0 performance measurements have been recorded yet.

### OLED care

Open **Settings → OLED care** or use `turbowallpaper oled ...`. OLED care only
changes TurboWallpaper's own desktop wallpaper layer. It never dims or moves the
taskbar, desktop icons, other apps or the monitor itself, and it cannot promise
to prevent burn-in. Brightness here means a black overlay opacity, not a panel
brightness setting.

- **Dim after**: off or 1–120 minutes without keyboard or mouse activity in the
  Windows session. After the timeout the wallpaper darkens by **Dim amount**
  (10–80% black overlay, default 40) while video keeps playing. **Preview
  dimming** shows the chosen tint for five seconds without saving settings,
  triggering blackout or changing the Windows idle clock.
- **Black after**: off or 2–240 minutes of inactivity, and it must be longer than
  Dim after when both are enabled. The wallpaper becomes black and playback
  suspends, preserving the scene and position; session input restores it.
  Manual Pause and Stop, lock, sleep, display-off, missing-display and
  fullscreen or maximized apps still take priority. **Keep playing in fullscreen or maximized apps**
  bypasses only the foreground app check. Input during a manual pause reveals a paused frame
  instead of resuming playback.
- **Pixel shift** (Fill sizing only): moves wallpaper content including effects
  and the visualizer by at most two pixels per axis on a 16-step loop, with one
  step per minute of active playback. Each move is at most one pixel per axis.
  Fit keeps static edges visible, so pixel shift stays off with Fit.
- Turning care off removes tint, blackout and shift while retaining the saved
  timers and opacity. If the compositor cover cannot be created, the app keeps
  ordinary playback and reports the care limitation instead of failing
  playback.

### Performance profiles

Open **Settings → Performance**, the tray menu or use `turbowallpaper profile ...`.
Profiles are runtime upper limits: they never raise a lower saved visualizer or
particle value, and the applied caps are not written back into your settings.

| Behavior | Original (default) | Balanced | Eco |
|---|---|---|---|
| Animated photos and independent effects | Saved setting | Up to 30 FPS | Up to 15 FPS |
| Particles | Saved limit | Up to 512 | Up to 128 |
| Visualizer | Saved setting | Up to 30 FPS, 64 bands | Up to 15 FPS, 32 bands; glow and bass pulse off |
| Bloom, fog, light rays, depth of field | Saved settings | Saved settings | Off |
| Video path | Saved settings | Saved settings | Prefers native video and bypasses graded frame-server processing |

Source video cadence, speed and resolution are unchanged, so native 4K60
video can remain expensive even in Eco. **Use Eco on battery** defaults off.
When enabled and Windows reports battery power, Eco is applied without changing
your selected profile; reconnecting AC power restores the selection. Power is
read on enable, startup, resume and power notifications with a one-second
debounce, not continuously on the render path. Unknown power uses the selected
profile. A profile change that requires a different video path uses the normal
pending replacement transaction and preserves playback position; switches are
deferred while paused, blacked out or suspended.

### Diagnostics

Open **Settings → Diagnostics** or use `turbowallpaper diagnostics`. The page
shows playback state and suspension reason, active media and render path,
resolution and known source frame rate, process CPU and memory, audio capture
and visualizer state, and recent transition events. The 1 Hz sampling timer runs
only while the Diagnostics tab is visible and the window is not minimized;
leaving the tab or closing the window stops it. Normal playback and status
reads do not start a profiling sampler.

**Copy safe report** and `turbowallpaper diagnostics report` use a separate
allowlisted report in text or JSON. It includes app, Windows and architecture
information, counters and relative event ages, and excludes clip names, paths,
raw errors, device identifiers, window titles and audio content. Regular
`status --json` remains available for local scripting and may contain paths, so
do not share raw status output. `diagnostics sample` takes two snapshots one
second apart in the CLI for measured CPU and presentation rate; missing or
stale counters appear as unavailable or JSON `null`.

## Library

Open **Library**, change **Recently used** to **Built-in**, then double-click
a scene. The library includes six [depth scenes](#prism-effects) and eight video wallpapers. Each video is a silent 16-second
2560 × 1440 H.264 loop at 30 FPS.

| Landscapes | Cities and skies |
| --- | --- |
| Afterglow | Blue Hour |
| Sakura | Solar Eclipse |
| Lunar Peaks | Emerald Sky |
| Golden Mist | Ultraviolet |

The first launch adds the scenes without changing your current wallpaper.
Removing a card keeps it out of the library on restart. To bring it back,
import the MP4 from `%LOCALAPPDATA%\TurboWallpaper\Wallpapers`.

On OLED screens, the built-in scenes move bright features gradually and
soften highlights. Some elements remain stationary, including the Windows
icons and taskbar. Animation cannot prevent burn-in. Use a comfortable
brightness and set Windows to turn off the screen when you're away.

Use **Import files** or **Add folder** to index local videos and photos, including subfolders.
Search by filename, double-click a card to apply it, or right-click for favorites,
relinking and removal. Removing a card leaves the original clip untouched.
Successful playback also adds a clip automatically. Previews and five sampled
colors are cached locally. The screenshot shows the original design mockup.

![Library showing sample wallpapers](assets/library.png)

## Music visualizer

Start a wallpaper, play music and turn on **Music visualizer** in the
**Visualizer** tab. Choose **Spectrum** or **Waveform**. **Auto** samples
five frames once per clip and keeps the colors steady. Choose a custom
color or gradient to override them. **Bass pulse** adds a subtle glow.

<picture>
  <source media="(prefers-reduced-motion: reduce)" srcset="assets/visualizer.png">
  <img src="assets/resonance.webp" alt="Spectrum bars and a waveform moving in the colors of Afterglow" width="800">
</picture>

*Spectrum and waveform with simulated audio levels.* [Watch the full visualizer demo](https://github.com/user-attachments/assets/b7583552-6dbb-4eea-aaab-07e8f34b0e33)

The controls initially edit global defaults. **Save for wallpaper** copies
those settings to the current clip. Further edits apply to that clip.
**Use global settings** removes its override. **Reset defaults** restores
the default appearance and keeps the visualizer on or off as you left it.
The preview shares the audio
analysis with the desktop and draws over a cached still.

The visualizer starts off. While enabled and playing, it analyzes the default
Windows output locally, including other apps and notifications. It never
uses the microphone or saves or transmits audio. Switching the default output
reconnects capture. Muted, exclusive or protected playback may produce no
visuals. During silence the overlay fades away. Pausing or stopping releases
the capture stream.

## Prism effects

Hover over a slider for help. Click its number or press **F2** to type an
exact value, then press **Enter** to apply or **Esc** to cancel. Hold
**Shift** while dragging for finer movement. The arrow keys move one step.

Open **Effects** to adjust color, bloom,
weather and motion. **Hold to compare** shows the original. Use **Save for
wallpaper** to keep a combination for one library entry.

![Prism effects controls with a lake at sunset](assets/prism.png)

Use **Choose wallpaper** to select an MP4 or a JPEG, PNG, BMP, or TIFF photo.
Open **Effects → 3D Depth → Install AI depth** for an optional 155 MiB
download. Apply a photo and select **Generate depth**. Your photo stays
local and the generated map is cached. You can also use **Import map**
with a grayscale PNG matching the photo's aspect ratio, without installing AI.
Enable **GPU effects** and **3D depth**, then choose **Cinematic drift**.
Lighter areas move more with the camera. Try inverted depth or background blur.
[Automatic depth setup](docs/Prism-depth.md)

PowerShell supports the same AI depth controls. Use `turbowallpaper depth install`
to set up the engine and `turbowallpaper depth usage --json` to check storage.
`turbowallpaper depth clear-cache` removes generated maps.
`turbowallpaper depth uninstall` keeps the maps and removes the engine.
Both removal commands ask for confirmation. Use `--yes` in scripts.

The **Built-in** library filter includes six 1440p scenes with depth already
authored. Apply Bayside, Ronin, Event Horizon, Silent Summit, Neon District,
or Emberfall to try depth without installing the optional worker.

~~~powershell
turbowallpaper set "C:\Wallpapers\Mountains.jpg"
turbowallpaper depth import "C:\Wallpapers\Mountains-depth.png"
turbowallpaper depth on
turbowallpaper effects on
turbowallpaper camera mode cinematic
turbowallpaper preset apply "Frozen Night"
turbowallpaper effects save
turbowallpaper effects status --json
~~~

Photo wallpapers render once when still. Overlay effects share the
selected display's GPU and run at 30 FPS by default. Video grading and bloom
use a separate GPU presentation path. If it fails, TurboWallpaper can use
the ordinary video path and report which effects are unavailable.

## Demos

### From a local video to your desktop

Pick a video, close the controls and watch it play behind your icons. Drag another MP4 onto the app to switch scenes.

<picture>
  <source media="(prefers-reduced-motion: reduce)" srcset="assets/skyline.png">
  <img src="assets/walkthrough.webp" alt="Choosing a local video, seeing it play behind the desktop icons and switching wallpapers by drag and drop" width="768">
</picture>

*Accelerated walkthrough from an earlier version. In Prism, use **Choose wallpaper**.* [Watch at normal speed](https://github.com/user-attachments/assets/4e974e5b-8335-456f-a959-5e8fd84db86c)

## Install and use

This compatibility preview targets x64 Windows 10 version 2004 (build 19041)
and later, including Windows 11. Check your build with `winver`. The stable
v0.4.0 installer linked above requires Windows 11. For Windows 10, use the
installer or portable ZIP from the compatibility preview. The first compatibility
preview ran on Windows 10 22H2 (build 19045).

Windows Media Foundation is required. On N editions, install the Media
Feature Pack through Windows Optional Features and restart before testing.
Use a local SDR H.264 MP4 up to 4K60. Playback is muted and loops automatically.
Windows uses the display adapter's hardware decoder when available.
Other codecs depend on installed Windows decoders. If playback stutters
or colors look wrong, stop the wallpaper and try an SDR H.264 clip.

1. Double-click **TurboWallpaper-Setup-x64.exe**, select **Install**, then
   **Finish**. Setup opens TurboWallpaper and adds it to Start for your account.
   No administrator access, extraction or PowerShell commands are required.
   The installer is unsigned, so Windows may display a publisher warning.
2. On **Home**, select **Choose wallpaper**, drop a photo or video into the
   window, or double-click a scene in **Library**. Playback starts automatically.
3. Open **Displays** to preview the monitor and sizing. **Fill** crops the
   wallpaper to cover the screen. **Fit** keeps the entire frame in view.
   Select **Apply display settings** to save the change.

Closing the window leaves the controls in the notification area.
Use **Stop** to restore the Windows background and free playback resources.
The clip stays where you saved it.

For portable use, extract the ZIP and open `TurboWallpaper.App.exe` directly.
Run its companion CLI with `.\turbowallpaper.exe` in the extracted folder.

## PowerShell commands

After installation, open a new PowerShell session.

~~~powershell
turbowallpaper monitors
turbowallpaper set "C:\Wallpapers\Ocean.mp4" --display 1 --fit fill
turbowallpaper status --json
turbowallpaper pause
turbowallpaper resume
turbowallpaper stop
turbowallpaper gui
turbowallpaper play-during-fullscreen on
turbowallpaper library add "C:\Wallpapers"
turbowallpaper library list --json
turbowallpaper library favorite 1 on
turbowallpaper library favorites
turbowallpaper library apply 1
turbowallpaper library locate 1 "C:\Wallpapers\Moved.mp4"
turbowallpaper library remove 1
turbowallpaper library cancel
turbowallpaper palette --json
turbowallpaper palette refresh
~~~

Replace 1 with an ID from your library. Imports run in the background.
Check `importing`, `processed` and `library_error` in JSON status for progress.

### Visualizer commands

~~~powershell
turbowallpaper visualizer on
turbowallpaper visualizer style waveform
turbowallpaper visualizer color auto
turbowallpaper visualizer color monochrome
turbowallpaper visualizer color "#3478FF"
turbowallpaper visualizer gradient "#3478FF" "#00E5FF"
turbowallpaper visualizer bass-pulse on
turbowallpaper visualizer position bottom-center
turbowallpaper visualizer save
turbowallpaper visualizer sensitivity 65
turbowallpaper visualizer status --json
turbowallpaper visualizer global
turbowallpaper visualizer reset
turbowallpaper visualizer off
~~~

Use one setting per command. Quote colors in PowerShell.

| Setting | Values |
|---|---|
| style | spectrum or waveform |
| sensitivity, smoothing, opacity, glow | 0–100 |
| width, height | 10–100 and 3–50 percent of the display |
| spacing, thickness | 0–90 percent for bars and 1–12 pixels for waves |
| bands, fps | 32/64/128 bands and 15/30/60 FPS |
| intensity, decay | 0–100 for bass pulse |
| position | top, center or bottom joined by a hyphen to left, center or right |

`status --json` includes a `visualizer` object with the effective settings,
palette, device availability, rendering flag, frame count and any error.
`packet_age_us` estimates the time from the latest audio packet timestamp
to the overlay's presentation call returning. It excludes display scan-out.

### Performance, OLED care and diagnostics commands

~~~powershell
turbowallpaper profile status --json
turbowallpaper profile set balanced
turbowallpaper profile battery on
turbowallpaper profile reset

turbowallpaper oled status --json
turbowallpaper oled on
turbowallpaper oled dim-after 5
turbowallpaper oled dim-amount 40
turbowallpaper oled black-after 20
turbowallpaper oled shift on
turbowallpaper oled preview
turbowallpaper oled off
turbowallpaper oled reset

turbowallpaper diagnostics
turbowallpaper diagnostics --json
turbowallpaper diagnostics sample --json
turbowallpaper diagnostics report
turbowallpaper diagnostics report --json
turbowallpaper policy reset
~~~

Profiles accept `original`, `balanced` or `eco`; battery and shift accept `on`
or `off`. Timers accept `off` or whole minutes (`dim-after` 1–120, `black-after`
2–240), and `dim-amount` accepts 10–80, the default 40 included. `policy reset`
is the explicit recovery for an unreadable or newer policy file; until then the
app uses safe defaults and leaves the file untouched. Preferences are stored in
a small versioned `policy.txt` next to the playback settings file, or under
`TURBOWALLPAPER_TEST_PROFILE` when that isolated profile variable is set.

`status --json` includes `profile`, `oled` and `policy_error` alongside the
existing fields when the controller supports the v0.5 protocol. An older
controller falls back to the legacy status fields with a notice on stderr.
Offline reads show stored policy and never start the controller; a mutation can
start the normal background controller without applying a wallpaper or
changing startup registration.

Pause returns the display to its Windows background and keeps the video position
for the current session. Resume replays the last clip if the session has been
stopped. Launch at sign-in is off by default. Enable it in the GUI or with
turbowallpaper startup on. It restores playback at sign-in only if playback was
active when the previous session ended.

Playback suspends when Windows locks, sleeps, turns off the display, or a
foreground app fills the selected display in fullscreen or maximized mode,
even with the taskbar visible. Snapped windows and the TurboWallpaper
controls keep playback running. It resumes when all
automatic pause conditions clear, provided that you did not pause or stop it
manually. Enable **Keep playing in fullscreen or maximized apps** in the GUI or run
`turbowallpaper play-during-fullscreen on` to keep playing in either case.
Run `turbowallpaper play-during-fullscreen off` to restore the default behavior.
The `play_during_fullscreen` field in `turbowallpaper status --json` reports
the current preference.

To uninstall the setup version, open **Settings → Apps → Installed apps**,
find **TurboWallpaper** and choose **Uninstall**. Your clips and saved
selection stay in place. If you previously installed with the v0.1.0 script,
run the new installer to upgrade in place.

## Build and verify

Use Visual Studio 2022 or its Build Tools with Desktop development with C++ and
a Windows SDK. Run the commands from a Developer PowerShell with CMake and
PowerShell 7 available.

~~~powershell
cmake --preset windows-x64
cmake --build --preset release
ctest --preset release
pwsh -NoProfile -File .\scripts\Package-TurboWallpaper.ps1
~~~

The ZIP is written to dist/TurboWallpaper-win-x64.zip. To also build the
installer, compile `scripts\TurboWallpaper.iss` with Inno Setup 6.
The resulting `TurboWallpaper-Setup-x64.exe` is written to `dist`.

The `policy` and `diagnostics` CTest targets cover deterministic care,
profile, storage and report checks. See
[docs/v0.5.0-verification.md](docs/v0.5.0-verification.md) for the automated
checks run on v0.5.0-rc.1 and the hardware, visual,
benchmark and packaging checks that remain open.

See [Microsoft Store packaging](store/README.md) for the separate MSIX
build and pre-submission checks.

In an interactive
Windows session with playback stopped, run the desktop test using an MP4 fixture.
It checks playback, corrupt replacement handling, pause, resume, and stop.

~~~powershell
pwsh -NoProfile -File .\tests\desktop_tests.ps1 -Clip "C:\Wallpapers\Test.mp4"
~~~

For an isolated check of effects, pause priority, restart persistence and
favorites, run the script below in an interactive Windows session. It briefly
draws a test wallpaper. Lock, sleep, display and taskbar notifications are
simulated on the test controller only. Add `-Audio` with music playing or
`-Fullscreen` with a fullscreen app in front on the primary display, or use
`-Maximized` with a maximized foreground app and a visible taskbar.

~~~powershell
pwsh -NoProfile -File .\tests\acceptance_tests.ps1
~~~

TurboWallpaper uses Explorer's desktop windows to place video behind the icons.
If the desktop layout changes after a Windows update and attachment fails, the
app reports the error and Windows displays its normal background.
