#requires -Version 7.0
param(
    [string] $Exe = "$PSScriptRoot/../out/build/Release/turbowallpaper.exe",
    [string] $Video = "$PSScriptRoot/../wallpapers/Afterglow.mp4"
)
$ErrorActionPreference = 'Stop'
$Exe = (Resolve-Path -LiteralPath $Exe).Path
$Video = (Resolve-Path -LiteralPath $Video).Path
$photo = (Resolve-Path -LiteralPath "$PSScriptRoot/../wallpapers/prism/Ronin.jpg").Path
$map = (Resolve-Path -LiteralPath "$PSScriptRoot/../wallpapers/prism/Ronin.depth.png").Path
$oldProfile = $env:TURBOWALLPAPER_TEST_PROFILE
$profile = Join-Path ([IO.Path]::GetTempPath()) "TurboWallpaper-Prism-$([Guid]::NewGuid())"
function Invoke-PrismCli {
    $result = & $Exe @args
    if ($LASTEXITCODE) { throw "Request failed [$args] $result" }
    $result
}
function Read-PrismStatus { Invoke-PrismCli status --json | ConvertFrom-Json }
function Wait-PrismState([scriptblock] $Condition, [string] $Description) {
    foreach ($attempt in 1..60) {
        $state = Read-PrismStatus
        if (& $Condition $state) { return $state }
        Start-Sleep -Milliseconds 150
    }
    throw "$Description. Last state $($state | ConvertTo-Json -Depth 8 -Compress)"
}

try {
    $env:TURBOWALLPAPER_TEST_PROFILE = $profile
    Invoke-PrismCli play-during-fullscreen on | Out-Null
    Invoke-PrismCli set $photo | Out-Null
    $still = Read-PrismStatus
    Start-Sleep -Milliseconds 350
    $next = Read-PrismStatus
    if ($next.effects.render_path -ne 'photo' -or $next.frames_rendered -ne $still.frames_rendered) {
        throw 'A still image should render once.'
    }
    Invoke-PrismCli depth import $map | Out-Null
    Invoke-PrismCli depth on | Out-Null
    Invoke-PrismCli effects on | Out-Null
    Invoke-PrismCli particles style petals | Out-Null
    Invoke-PrismCli particles on | Out-Null
    $moving = Wait-PrismState { param($state) $state.effects.frames -gt 5 } 'Photo depth did not render'
    Invoke-PrismCli pause | Out-Null
    $paused = Read-PrismStatus
    Start-Sleep -Milliseconds 350
    $after = Read-PrismStatus
    if ($after.effects.frames -ne $paused.effects.frames -or $after.frames_rendered -ne $paused.frames_rendered) {
        throw 'Paused photo presented frames.'
    }
    $preset = Join-Path $profile 'petals.json'
    Invoke-PrismCli preset save 'Prism Test' | Out-Null
    Invoke-PrismCli preset export 'Prism Test' $preset
    Invoke-PrismCli preset remove 'Prism Test' | Out-Null
    Invoke-PrismCli preset import $preset | Out-Null
    if ((Invoke-PrismCli preset list) -notcontains 'Prism Test') { throw 'Preset did not round trip.' }

    Invoke-PrismCli set $Video | Out-Null
    Invoke-PrismCli effects on | Out-Null
    Invoke-PrismCli effects brightness -12 | Out-Null
    $graded = Wait-PrismState { param($state) $state.effects.render_path -eq 'processed-video' -and
        $state.playback -eq 'playing' -and $state.frames_rendered -gt 3 } 'Video processing did not render'
    Invoke-PrismCli effects off | Out-Null
    $native = Wait-PrismState { param($state) $state.effects.render_path -eq 'native-video' -and
        $state.playback -eq 'playing' } 'Video did not return to native playback'
    [pscustomobject]@{
        PhotoFrames = $moving.frames_rendered
        PausedFrames = $paused.frames_rendered
        ProcessedVideoFrames = $graded.frames_rendered
        FinalPath = $native.effects.render_path
    }
} finally {
    & $Exe exit | Out-Null
    $env:TURBOWALLPAPER_TEST_PROFILE = $oldProfile
}
