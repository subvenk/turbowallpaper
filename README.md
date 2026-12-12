# ![TurboWallpaper](assets/readme-header.png)

TurboWallpaper is a native Windows live wallpaper app. It plays a local video
behind the desktop icons on a chosen display, with a GUI and a PowerShell CLI.

**[Download the Windows 11 x64 installer](https://github.com/subvenk/turbowallpaper/releases/latest/download/TurboWallpaper-Setup-x64.exe)** · [Portable ZIP](https://github.com/subvenk/turbowallpaper/releases/latest/download/TurboWallpaper-win-x64.zip)

## Demo

The walkthrough shows how to apply and replace a wallpaper with **Choose
video**, see it play behind the desktop icons, and drag an MP4 into the app.

https://github.com/user-attachments/assets/4e974e5b-8335-456f-a959-5e8fd84db86c

## Install and use

TurboWallpaper targets Windows 11 x64 with Windows Media Foundation available.
Use a local SDR H.264 MP4 up to 4K60. Playback is muted and loops automatically.
Windows uses the display adapter's hardware decoder when available.

1. Double-click **TurboWallpaper-Setup-x64.exe**, select **Install**, then
   **Finish**. Setup opens TurboWallpaper and adds it to Start for your account.
   No administrator access, extraction or PowerShell commands are required.
   The installer is unsigned, so Windows may display a publisher warning.
2. Pick a **Display** and a sizing mode. **Fill** crops the video to cover the
   screen. **Fit** keeps the entire frame in view.
3. Select **Choose video** and open a local MP4, or drop the file into the window.
   Playback starts automatically.

To change the monitor or sizing after selecting a clip, select **Apply display
settings**. Closing the window leaves the controls in the notification area.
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
~~~

Pause returns the display to its Windows background and keeps the video position
for the current session. Resume replays the last clip if the session has been
stopped. Launch at sign-in is off by default. Enable it in the GUI or with
turbowallpaper startup on. It restores playback at sign-in only if playback was
active when the previous session ended.

Playback suspends when Windows locks, sleeps, turns off the display, or a
foreground fullscreen app covers the selected screen. It resumes when all
automatic pause conditions clear, provided that you did not pause or stop it
manually. Enable **Keep playing during fullscreen apps** in the GUI or run
`turbowallpaper play-during-fullscreen on` to keep playing under fullscreen apps.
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

See [Microsoft Store packaging](store/README.md) for the separate MSIX
build and pre-submission checks.

In an interactive
Windows session with playback stopped, run the desktop test using an MP4 fixture.
It checks playback, corrupt replacement handling, pause, resume, and stop.

~~~powershell
pwsh -NoProfile -File .\tests\desktop_tests.ps1 -Clip "C:\Wallpapers\Test.mp4"
~~~

TurboWallpaper uses Explorer's desktop windows to place video behind the icons.
If the desktop layout changes after a Windows update and attachment fails, the
app reports the error and Windows displays its normal background.
