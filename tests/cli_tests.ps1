param(
    [Parameter(Mandatory)]
    [string] $Exe
)

$ErrorActionPreference = 'Stop'

function Invoke-Cli([int] $ExpectedCode, [string[]] $Arguments) {
    # Native stderr is expected for rejected commands. Windows PowerShell 5.1
    # turns redirected stderr into ErrorRecords, so keep that redirection
    # non-terminating here and check the process exit code explicitly.
    $previous = $ErrorActionPreference
    $ErrorActionPreference = 'Continue'
    try {
        $result = & $Exe @Arguments 2>&1
        $actualCode = $LASTEXITCODE
    } finally {
        $ErrorActionPreference = $previous
    }
    $text = $result -join [Environment]::NewLine
    if ($actualCode -ne $ExpectedCode) {
        throw "Expected exit code $ExpectedCode for [$Arguments], got $actualCode. Output: $text"
    }
    return $text
}

$help = Invoke-Cli 0 @('--help')
if ($help -notmatch 'set <media>' -or $help -notmatch 'status \[--json\]' -or
    $help -notmatch 'play-during-fullscreen on\|off') {
    throw "Expected usage for set, status, and the fullscreen preference."
}

$null = Invoke-Cli 2 @('unknown')
$null = Invoke-Cli 2 @('effects', 'fps', '240')
$null = Invoke-Cli 2 @('particles', 'style', 'invalid')
$null = Invoke-Cli 2 @('depth', 'strength', '-1')
$null = Invoke-Cli 2 @('depth', 'install', '--yes')
$null = Invoke-Cli 2 @('depth', 'uninstall', '--json')
$null = Invoke-Cli 2 @('depth', 'clear-cache', 'all')
$null = Invoke-Cli 2 @('depth', 'usage', '--yes')
$oldProfile = $env:TURBOWALLPAPER_TEST_PROFILE
$root = Join-Path ([IO.Path]::GetTempPath()) "TurboWallpaper-Depth-$([guid]::NewGuid())"
try {
    $env:TURBOWALLPAPER_TEST_PROFILE = $root
    $usage = Invoke-Cli 0 @('depth','usage','--json') | ConvertFrom-Json
    if ($usage.installed -ne $false -or $usage.engine_bytes -ne 0 -or $usage.cache_bytes -ne 0) {
        throw 'New profile should have empty depth storage.'
    }
    $null = New-Item -ItemType Directory -Path "$root/depth-engine/.venv/Scripts","$root/depth-cache" -Force
    # An incomplete installation must fail before any download and reach the CLI as an error.
    if ((Invoke-Cli 1 @('depth','install')) -notmatch 'incomplete depth engine') {
        throw 'Missing installer error.'
    }
    foreach ($name in '.venv/Scripts/python.exe','Prism-Depth.py','depth-anything-v2-small.onnx') {
        [IO.File]::WriteAllText("$root/depth-engine/$name", 'fake')
    }
    [IO.File]::WriteAllText("$root/depth-cache/123.png", 'generated')
    [IO.File]::WriteAllText("$root/depth-cache/my-photo.png", 'keep')
    $usage = Invoke-Cli 0 @('depth','usage','--json') | ConvertFrom-Json
    if (!$usage.installed -or $usage.engine_bytes -ne 12 -or $usage.cache_bytes -ne 9 -or $usage.cached_maps -ne 1) {
        throw 'Unexpected depth usage.'
    }
    $null = Invoke-Cli 0 @('depth','install')
    $null = Invoke-Cli 0 @('depth','clear-cache','--yes')
    $usage = Invoke-Cli 0 @('depth','usage','--json') | ConvertFrom-Json
    if (!$usage.installed -or $usage.cache_bytes -ne 0 -or !(Test-Path -LiteralPath "$root/depth-cache/my-photo.png")) {
        throw 'Clearing cache should only remove generated maps.'
    }
    [IO.File]::WriteAllText("$root/depth-cache/123.png", 'generated')
    $null = Invoke-Cli 0 @('depth','uninstall','--yes')
    $usage = Invoke-Cli 0 @('depth','usage','--json') | ConvertFrom-Json
    if ($usage.installed -or $usage.engine_bytes -ne 0 -or $usage.cache_bytes -ne 9) {
        throw 'Uninstall should retain cached maps.'
    }
} finally {
    & $Exe exit | Out-Null
    $env:TURBOWALLPAPER_TEST_PROFILE = $oldProfile
    if ((Split-Path $root -Parent) -eq [IO.Path]::GetTempPath().TrimEnd('\', '/') -and
        (Split-Path $root -Leaf) -like 'TurboWallpaper-Depth-*' -and (Test-Path -LiteralPath $root)) {
        # The exit reply precedes the controller closing its SQLite handles.
        for ($attempt = 0; $attempt -lt 30; $attempt++) {
            try {
                Remove-Item -LiteralPath $root -Recurse -Force -ErrorAction Stop
                break
            } catch [IO.IOException] {
                if ($attempt -eq 29) { throw }
                Start-Sleep -Milliseconds 100
            }
        }
    }
}
$null = Invoke-Cli 2 @('set')
$null = Invoke-Cli 2 @('set', '--display')
$null = Invoke-Cli 2 @('set', 'clip.mp4', '--display')
$null = Invoke-Cli 2 @('set', 'clip.mp4', '--display', '0')
$null = Invoke-Cli 2 @('set', 'clip.mp4', '--display', '4294967296')
$null = Invoke-Cli 2 @('set', 'clip.mp4', '--display', '1', '--display', '2')
$null = Invoke-Cli 2 @('set', 'clip.mp4', '--fit', 'stretch')
$null = Invoke-Cli 2 @('set', 'clip.mp4', '--fit', 'fill', '--fit', 'contain')
$null = Invoke-Cli 2 @('status', '--json', '--json')
$null = Invoke-Cli 2 @('startup', 'maybe')
$null = Invoke-Cli 2 @('library','favorite','1','maybe')
$null = Invoke-Cli 2 @('library','remove','0')
$null = Invoke-Cli 2 @('library','remove','-1')
$null = Invoke-Cli 2 @('library','apply','999999999999999999999')
$null = Invoke-Cli 2 @('library','list','extra')
$null = Invoke-Cli 2 @('palette','force')
$null = Invoke-Cli 2 @('visualizer','fps','45')
$null = Invoke-Cli 2 @('visualizer','gradient','#ff0000')
$null = Invoke-Cli 2 @('visualizer','color','red')
$null = Invoke-Cli 2 @('visualizer','bass-pulse','invalid')
$null = Invoke-Cli 2 @('visualizer','width','101')
$null = Invoke-Cli 2 @('visualizer','style','invalid')
$null = Invoke-Cli 2 @('visualizer','reset','--json')
$null = Invoke-Cli 2 @('play-during-fullscreen')
$null = Invoke-Cli 2 @('play-during-fullscreen', 'maybe')
$null = Invoke-Cli 2 @('profile')
$null = Invoke-Cli 2 @('profile', 'set', 'turbo')
$null = Invoke-Cli 2 @('profile', 'battery', 'maybe')
$null = Invoke-Cli 2 @('profile', 'status', '--json', 'extra')
$null = Invoke-Cli 2 @('oled')
$null = Invoke-Cli 2 @('oled', 'on', 'extra')
$null = Invoke-Cli 2 @('oled', 'dim-after', '0')
$null = Invoke-Cli 2 @('oled', 'dim-after', '121')
$null = Invoke-Cli 2 @('oled', 'dim-after', 'ten')
$null = Invoke-Cli 2 @('oled', 'black-after', '1')
$null = Invoke-Cli 2 @('oled', 'black-after', '241')
$null = Invoke-Cli 2 @('oled', 'dim-amount', '9')
$null = Invoke-Cli 2 @('oled', 'dim-amount', '81')
$null = Invoke-Cli 2 @('oled', 'shift', 'maybe')
$null = Invoke-Cli 2 @('oled', 'preview', '--json')
$null = Invoke-Cli 2 @('diagnostics', 'bogus')
$null = Invoke-Cli 2 @('policy')
$null = Invoke-Cli 2 @('policy', 'reset', 'extra')

$status = Invoke-Cli 0 @('status', '--json') | ConvertFrom-Json
$statusFields = @($status.PSObject.Properties | ForEach-Object Name)
foreach ($field in @('playback', 'clip', 'display', 'fit', 'launch_at_sign_in', 'play_during_fullscreen', 'frames_rendered', 'frames_dropped', 'profile', 'oled', 'policy_error')) {
    if ($statusFields -notcontains $field) { throw "Status JSON is missing $field." }
}
if ($null -ne $status.profile -and
    $status.profile.selected -notin @('original', 'balanced', 'eco')) {
    throw "Invalid performance profile $($status.profile.selected)."
}
if ($null -ne $status.oled -and
    $status.oled.phase -notin @('off', 'active', 'dimmed', 'black')) {
    throw "Invalid OLED care phase $($status.oled.phase)."
}
if ($status.playback -notin @('stopped', 'loading', 'playing', 'paused', 'suspended', 'error')) {
    throw "Invalid playback state $($status.playback)."
}
if ($status.fit -notin @('fill', 'contain') -or $status.launch_at_sign_in -isnot [bool] -or
    $status.play_during_fullscreen -isnot [bool]) {
    throw "Invalid fit mode, startup setting, or fullscreen preference."
}
