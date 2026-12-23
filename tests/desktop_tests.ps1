param(
    [Parameter(Mandatory)]
    [string] $Clip,
    [string] $Exe = (Join-Path $PSScriptRoot '..\out\build\Release\turbowallpaper.exe'),
    [int] $Display = 1
)

$ErrorActionPreference = 'Stop'
$PSNativeCommandUseErrorActionPreference = $false
$Exe = (Resolve-Path -LiteralPath $Exe).Path
$Clip = (Resolve-Path -LiteralPath $Clip).Path

function Read-Playback {
    $json = & $Exe status --json
    if ($LASTEXITCODE -ne 0) { throw 'Could not read playback status.' }
    $json | ConvertFrom-Json
}

function Invoke-Turbo([string[]] $Arguments, [int] $Expected = 0) {
    $output = & $Exe @Arguments 2>&1
    if ($LASTEXITCODE -ne $Expected) { throw "Unexpected result from [$Arguments]. $output" }
}

$before = Read-Playback
if ($before.playback -ne 'stopped') {
    throw 'Stop the existing wallpaper before running this interactive test.'
}
$fixture = Join-Path ([IO.Path]::GetTempPath()) ("turbo-invalid-" + [guid]::NewGuid() + ".mp4")
[IO.File]::WriteAllText($fixture, 'This file is not an MP4.')
$originalFullscreenPreference = if ($before.play_during_fullscreen) { 'on' } else { 'off' }
$changedFullscreenPreference = $false
try {
    Invoke-Turbo @('set', $fixture, '--display', "$Display") 1
    $failed = Read-Playback
    if ($failed.playback -ne 'error' -or [string]::IsNullOrEmpty($failed.last_error) -or $failed.clip -ne $before.clip) {
        throw 'A failed first attempt should retain its diagnostic and the prior selection.'
    }

    # A maximized test terminal can otherwise suspend the test clip immediately.
    $changedFullscreenPreference = $true
    Invoke-Turbo @('play-during-fullscreen', 'on')
    Invoke-Turbo @('set', $Clip, '--display', "$Display", '--fit', 'contain')
    $playing = Read-Playback
    if ($playing.playback -ne 'playing' -or $playing.clip -ne $Clip -or
        $playing.fit -ne 'contain' -or $playing.display -ne $Display) {
        throw 'The test clip did not start on the chosen display.'
    }

    Invoke-Turbo @('set', $fixture) 1
    $retained = Read-Playback
    if ($retained.clip -ne $Clip -or $retained.playback -ne 'playing') {
        throw 'The corrupt replacement disturbed the active wallpaper.'
    }

    Invoke-Turbo @('pause')
    Start-Sleep -Milliseconds 500
    $paused = Read-Playback
    Start-Sleep -Milliseconds 800
    $stillPaused = Read-Playback
    if ($paused.playback -ne 'paused' -or $paused.frames_rendered -ne $stillPaused.frames_rendered) {
        throw 'Frames continued after pause.'
    }

    $oppositeFullscreenPreference = if ($paused.play_during_fullscreen) { 'off' } else { 'on' }
    Invoke-Turbo @('play-during-fullscreen', $oppositeFullscreenPreference)
    $fullscreenChanged = Read-Playback
    if ($fullscreenChanged.play_during_fullscreen -eq $paused.play_during_fullscreen -or
        $fullscreenChanged.playback -ne 'paused') {
        throw 'Updating the fullscreen preference should preserve a manual pause.'
    }
    Invoke-Turbo @('play-during-fullscreen', 'on')

    Invoke-Turbo @('resume')
    Start-Sleep -Milliseconds 800
    $resumed = Read-Playback
    if ($resumed.playback -ne 'playing' -or $resumed.frames_rendered -eq $stillPaused.frames_rendered) {
        throw 'Playback did not resume.'
    }
} finally {
    try {
        if ($changedFullscreenPreference) {
            Invoke-Turbo @('play-during-fullscreen', $originalFullscreenPreference)
        }
    } finally {
        try {
            Invoke-Turbo @('stop')
        } finally {
            Remove-Item -LiteralPath $fixture -ErrorAction SilentlyContinue
        }
    }
}

$stopped = Read-Playback
if ($stopped.playback -ne 'stopped' -or $stopped.clip -ne $Clip) {
    throw 'Stopping did not retain the clip selection.'
}
Write-Output 'Passed desktop playback, corrupt replacement, pause, resume, and stop.'
