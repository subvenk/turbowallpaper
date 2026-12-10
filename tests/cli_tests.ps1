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
if ($help -notmatch 'set <clip\.mp4>' -or $help -notmatch 'status \[--json\]') {
    throw "Expected usage for both set and status."
}

$null = Invoke-Cli 2 @('unknown')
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

$status = Invoke-Cli 0 @('status', '--json') | ConvertFrom-Json -AsHashtable
foreach ($field in @('playback', 'clip', 'display', 'fit', 'launch_at_sign_in', 'frames_rendered', 'frames_dropped')) {
    if (!$status.Contains($field)) { throw "Status JSON is missing $field." }
}
if ($status.playback -notin @('stopped', 'loading', 'playing', 'paused', 'suspended', 'error')) {
    throw "Invalid playback state $($status.playback)."
}
if ($status.fit -notin @('fill', 'contain') -or $status.launch_at_sign_in -isnot [bool]) {
    throw "Invalid fit mode or startup setting."
}
