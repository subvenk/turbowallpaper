#requires -Version 7.0
# Interactive Windows desktop required. Only the temporary controller receives test notifications.
param(
    [string] $Exe = "$PSScriptRoot/../out/build/Release/turbowallpaper.exe",
    [switch] $Fullscreen,
    [switch] $Audio,
    [switch] $Maximized
)
$ErrorActionPreference = 'Stop'
$Exe = (Resolve-Path -LiteralPath $Exe).Path
$app = Join-Path (Split-Path $Exe) 'TurboWallpaper.App.exe'
$oldProfile = $env:TURBOWALLPAPER_TEST_PROFILE
$folder = Join-Path ([IO.Path]::GetTempPath()) "TurboWallpaper-Test-$([guid]::NewGuid())"
$photo = (Resolve-Path "$PSScriptRoot/../wallpapers/prism/Ronin.jpg").Path
$map = (Resolve-Path "$PSScriptRoot/../wallpapers/prism/Ronin.depth.png").Path

Add-Type -TypeDefinition @'
using System;
using System.Runtime.InteropServices;
public static class TurboTestWindow {
    [DllImport("user32.dll", CharSet=CharSet.Unicode)]
    static extern IntPtr FindWindowEx(IntPtr parent, IntPtr after, string cls, string title);
    [DllImport("user32.dll")]
    static extern uint GetWindowThreadProcessId(IntPtr window, out uint pid);
    [DllImport("user32.dll", CharSet=CharSet.Unicode)]
    public static extern uint RegisterWindowMessage(string name);
    [DllImport("user32.dll", CharSet=CharSet.Unicode)]
    static extern IntPtr SendMessageTimeout(IntPtr hwnd, uint msg, UIntPtr w, IntPtr l,
                                            uint flags, uint timeout, out UIntPtr result);
    public static void Notify(uint pid, uint msg, uint code) {
        IntPtr h = IntPtr.Zero;
        while ((h = FindWindowEx(IntPtr.Zero, h, "TurboWallpaper.Controller", null)) != IntPtr.Zero) {
            GetWindowThreadProcessId(h, out uint owner);
            if (owner != pid) continue;
            if (SendMessageTimeout(h, msg, (UIntPtr)code, IntPtr.Zero, 2, 3000, out _) != IntPtr.Zero) return;
            throw new Exception("Controller notification timed out");
        }
        throw new Exception("Isolated controller not found");
    }
}
'@
function Invoke-TestCli {
    $output = & $Exe @args
    if ($LASTEXITCODE) { throw "Failed [$args] $output" }
    $output
}
function Read-TestState { Invoke-TestCli status --json | ConvertFrom-Json }
function Assert-Motion([string]$expected, [string]$label) {
    Start-Sleep -Milliseconds 550
    $a = Read-TestState
    Start-Sleep -Milliseconds 500
    $b = Read-TestState
    $delta = $b.effects.frames - $a.effects.frames
    if ($a.playback -ne $expected -or $b.playback -ne $expected -or
        $b.last_error -or $b.effects.error -or
        ($expected -eq 'playing' ? $delta -le 0 : ($delta -ne 0 -or $a.visualizer.frames -ne $b.visualizer.frames))) {
        throw "$label expected $expected, got $($b.playback) $($b.reason) delta=$delta $($b.last_error) $($b.effects.error)"
    }
    "$label passed ($expected, +$delta effect frames)"
}
$null = New-Item -ItemType Directory -Path $folder
try {
    $env:TURBOWALLPAPER_TEST_PROFILE = $folder
    $controller = Start-Process $app '--background' -WindowStyle Hidden -PassThru
    Start-Sleep -Milliseconds 600
    Invoke-TestCli play-during-fullscreen on | Out-Null
    Invoke-TestCli set $photo | Out-Null
    Invoke-TestCli depth import $map | Out-Null
    foreach ($cmd in 'effects on','depth on','camera mode cinematic','particles on','bloom on') {
        $parts = $cmd.Split(' ')
        Invoke-TestCli @parts | Out-Null
    }
    if ($Audio) {
        Invoke-TestCli visualizer on | Out-Null
        Invoke-TestCli visualizer bass-pulse on | Out-Null
    }
    Assert-Motion playing 'Cinematic depth'
    Invoke-TestCli camera mode mouse | Out-Null
    $state = Read-TestState
    if (!$state.effects.depth -or !$state.effects.bloom -or !$state.effects.particles -or
        $state.effects.camera_mode -ne 'mouse') { throw 'Combined effect settings failed' }
    Assert-Motion playing 'Mouse parallax, bloom and particles'
    if ($Fullscreen -or $Maximized) {
        $kind = if ($Maximized) { "Maximized" } else { "Fullscreen" }
        Invoke-TestCli play-during-fullscreen off | Out-Null
        Assert-Motion suspended "$kind foreground app"
        if ((Read-TestState).reason -ne "$kind app on the selected display") { throw "Expected a $kind foreground app" }
        Invoke-TestCli play-during-fullscreen on | Out-Null
        Assert-Motion playing 'Fullscreen override'
    }
    # Simulate lock and suspend on this process only, including overlapping pause reasons.
    [TurboTestWindow]::Notify($controller.Id, 0x2b1, 7)
    Assert-Motion suspended 'Session lock message'
    [TurboTestWindow]::Notify($controller.Id, 0x218, 4)
    [TurboTestWindow]::Notify($controller.Id, 0x2b1, 8)
    Assert-Motion suspended 'Unlock while asleep'
    [TurboTestWindow]::Notify($controller.Id, 0x218, 18)
    Assert-Motion playing 'Automatic resume message'
    Invoke-TestCli pause | Out-Null
    [TurboTestWindow]::Notify($controller.Id, 0x2b1, 7)
    [TurboTestWindow]::Notify($controller.Id, 0x2b1, 8)
    Assert-Motion paused 'Manual pause priority'
    Invoke-TestCli resume | Out-Null
    [TurboTestWindow]::Notify($controller.Id, 0x7e, 0)
    [TurboTestWindow]::Notify($controller.Id, [TurboTestWindow]::RegisterWindowMessage('TaskbarCreated'), 0)
    Assert-Motion playing 'Display and taskbar notifications'
    if ($Audio) {
        foreach ($style in 'spectrum','waveform') {
            Invoke-TestCli visualizer style $style | Out-Null
            $start = (Read-TestState).visualizer.frames
            Assert-Motion playing $style
            $v = (Read-TestState).visualizer
            if (!$v.enabled -or !$v.bass_pulse -or $v.style -ne $style -or $v.error) { throw "Visualizer failed $($v.error)" }
            if (!$v.available -or $v.silent -or !$v.rendering -or $v.frames -le $start) {
                throw "Expected active audio and advancing $style frames. Keep music playing during -Audio."
            }
            "$style rendered $($v.frames - $start) visualizer frames"
        }
    }
    Invoke-TestCli effects save | Out-Null
    $saved = (Read-TestState).effects.settings
    Invoke-TestCli exit | Out-Null
    if (!$controller.WaitForExit(5000)) { throw 'Controller did not exit' }
    $controller = Start-Process $app '--background' -WindowStyle Hidden -PassThru
    Start-Sleep -Milliseconds 600
    Invoke-TestCli set $photo | Out-Null
    $restored = Read-TestState
    if (!$restored.effects.overridden -or $restored.effects.settings -ne $saved) { throw 'Lost wallpaper override' }
    Invoke-TestCli effects global | Out-Null
    Invoke-TestCli effects reset | Out-Null
    $entry = Invoke-TestCli library list --json | ConvertFrom-Json | Where-Object clip -eq $photo
    $globalEffects = (Read-TestState).effects
    if (!$entry.id -or $globalEffects.overridden -or $globalEffects.camera_mode -ne 'cinematic') {
        throw 'Library or global settings reset failed'
    }
    Invoke-TestCli library favorite $entry.id on | Out-Null
    if ($entry.id -notin (Invoke-TestCli library favorites --json | ConvertFrom-Json).id) { throw 'Favorite missing' }
    Invoke-TestCli library favorite $entry.id off | Out-Null
    if ($entry.id -in (Invoke-TestCli library favorites --json | ConvertFrom-Json).id) { throw 'Favorite retained' }
    'Restart, wallpaper overrides, global reset and favorites passed'
} finally {
    try {
        if ($env:TURBOWALLPAPER_TEST_PROFILE -eq $folder) {
            & $Exe exit | Out-Null
            if ($controller -and $controller.WaitForExit(5000) -and
                (Resolve-Path -LiteralPath $folder).Path -eq $folder -and
                (Split-Path $folder) -eq [IO.Path]::TrimEndingDirectorySeparator([IO.Path]::GetTempPath()) -and
                (Split-Path $folder -Leaf) -match '^TurboWallpaper-Test-[0-9a-f-]{36}$') {
                Remove-Item -LiteralPath $folder -Recurse -Force
            }
        }
    } finally { $env:TURBOWALLPAPER_TEST_PROFILE = $oldProfile }
}
