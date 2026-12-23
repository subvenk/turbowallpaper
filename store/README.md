# Microsoft Store packaging

Build the Release binaries as described in the project README. Use Windows
PowerShell 7 with a Windows 11 SDK installed. Run from the repository root.

~~~powershell
./tests/store_tests.ps1
~~~

This builds an unsigned TEST package with a placeholder identity. CI verifies
the manifest, both executable hashes, artwork, console alias and opt-in startup
task. Do not upload or redistribute the TEST file.

## Submission build

Reserve TurboWallpaper as an MSIX app in [Partner Center](https://partner.microsoft.com/dashboard/windows/overview).
Copy the name, publisher (including CN=) and publisher display name from Product
identity. Supply them when prompted by the following command.

~~~powershell
./scripts/Package-Store.ps1 -Version 1.0.0.0
~~~

Increase the third field for updates and keep the fourth at zero. Submit only
the matching dist/TurboWallpaper-Store-*-x64.msix to Partner Center. Microsoft
handles Store signing. This does not sign separate GitHub downloads.

## Pre-submission checks

- Use clean x64 test accounts on Windows 10 (build 19041 or later) and Windows 11. An existing desktop install can
  conflict with the CLI alias, sign-in task and single session controller.
- Test the packaged app through a private Store flight before public rollout.
  Launch from Start, choose an H.264 MP4, check that icons remain clickable,
  and test Fill, Fit, Pause, Resume, fullscreen and Stop.
- Run turbowallpaper status --json in a fresh terminal. Verify that the GUI
  and console control the same playback and that output can be redirected.
- Enable Launch at sign-in. Sign out and back in. Check that playback resumes
  without opening the controls. Disable the option and repeat. Check the
  disabled-by-user case in Windows Startup settings.
- Test update and uninstall. Verify the alias and startup task disappear
  on uninstall and the original video remains.
- Use original or licensed wallpaper footage for listing screenshots. Check
  rights to the car artwork before submission. Complete age ratings, markets,
  privacy disclosures and pricing in Partner Center.

## Draft listing

**TurboWallpaper** plays a video you choose behind your Windows desktop icons.
Drop an MP4 into the app, choose a display and select Fill or Fit. Pause from
the tray or use PowerShell to switch clips. Playback pauses during fullscreen
apps by default. You can keep it running while you play or present.

Requires Windows 10 (build 19041 or later) or Windows 11, x64 with Media Foundation. Use a local SDR H.264 MP4.
Playback is muted. No wallpaper videos are included.

## Certification notes and runFullTrust justification

TurboWallpaper uses a native Win32 controller, tray menu and command-line
client. Full trust enables a desktop video window behind Explorer icons,
local file playback via Media Foundation and communication over a user-scoped
named pipe. No elevation is requested. Sign-in launch is optional.

For review, select a local H.264 MP4 with Choose video. Stop or exit from the
tray to restore the normal background. The renderer uses Explorer window
classes Progman, WorkerW and SHELLDLL_DefView and undocumented message 0x052C.
This dependency requires review under [Store policy 10.2](https://learn.microsoft.com/windows/apps/publish/store-policies).
Packaging validation alone does not establish certification.
