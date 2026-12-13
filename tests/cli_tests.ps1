param(
    [Parameter(Mandatory)]
    [string] $Exe
)

$ErrorActionPreference = 'Stop'
$PSNativeCommandUseErrorActionPreference = $false

function Invoke-Cli([int] $ExpectedCode, [string[]] $Arguments) {
    $result = & $Exe @Arguments 2>&1
    $actualCode = $LASTEXITCODE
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

$status = Invoke-Cli 0 @('status', '--json') | ConvertFrom-Json -AsHashtable
foreach ($field in @('playback', 'clip', 'display', 'fit', 'launch_at_sign_in', 'play_during_fullscreen', 'frames_rendered', 'frames_dropped')) {
    if (!$status.Contains($field)) { throw "Status JSON is missing $field." }
}
if ($status.playback -notin @('stopped', 'loading', 'playing', 'paused', 'suspended', 'error')) {
    throw "Invalid playback state $($status.playback)."
}
if ($status.fit -notin @('fill', 'contain') -or $status.launch_at_sign_in -isnot [bool] -or
    $status.play_during_fullscreen -isnot [bool]) {
    throw "Invalid fit mode, startup setting, or fullscreen preference."
}
