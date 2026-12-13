#requires -Version 7.0
<#
.SYNOPSIS
Sample an isolated, already running TurboWallpaper controller on Windows.
.DESCRIPTION
By default this is read-only. Set up a disposable Windows profile and launch
the matching TurboWallpaper.App.exe first. -Prepare applies the clip and mode
in that profile and leaves them selected. Never use -Prepare on a daily profile.
Use baseline for builds without a visualizer. For on/paused, play the same
reference audio externally for every run. This script never starts any audio.
GPU columns sum matching per-process engine counters and can exceed 100% on
multi-engine hardware. Blank means unavailable. RAM columns are MiB. Frame
columns are cumulative counters. Elapsed time excludes the warm-up.
.EXAMPLE
./scripts/Measure-Playback.ps1 -Exe ./out/build/Release/turbowallpaper.exe -Clip C:\Fixtures\4k60.mp4 -Mode on -Prepare -DurationSeconds 60 -Output ./out/run-on.csv
#>
[CmdletBinding()]
param(
    [Parameter(Mandatory)][string] $Exe,
    [Parameter(Mandatory)][string] $Clip,
    [ValidateRange(2,86400)][int] $DurationSeconds = 60,
    [Parameter(Mandatory)][ValidateSet('baseline','off','on','paused')][string] $Mode,
    [Parameter(Mandatory)][string] $Output,
    [int] $ControllerId,
    [switch] $Prepare
)

$ErrorActionPreference = 'Stop'
$PSNativeCommandUseErrorActionPreference = $false
$Exe = (Resolve-Path -LiteralPath $Exe).ProviderPath
$Clip = (Resolve-Path -LiteralPath $Clip).ProviderPath
$Output = $ExecutionContext.SessionState.Path.GetUnresolvedProviderPathFromPSPath($Output)
if ([IO.Path]::GetExtension($Output) -ine '.csv') { throw 'Use a CSV output path.' }
if (Test-Path -LiteralPath $Output) { throw "Choose a new CSV path. Already exists: $Output" }
[void][IO.Directory]::CreateDirectory([IO.Path]::GetDirectoryName($Output))
$expectedApp = Join-Path (Split-Path -LiteralPath $Exe) 'TurboWallpaper.App.exe'
$controllers = @(Get-Process -Name TurboWallpaper.App -ErrorAction SilentlyContinue |
    Where-Object { $_.SessionId -eq [Diagnostics.Process]::GetCurrentProcess().SessionId })
if ($ControllerId) {
    if (!$env:TURBOWALLPAPER_TEST_PROFILE) { throw 'Selecting a controller ID requires an isolated test profile.' }
    $controllers = @($controllers | Where-Object Id -eq $ControllerId)
}
if ($controllers.Count -ne 1 -or $controllers[0].Path -ine $expectedApp) {
    throw "Run exactly one isolated controller in this session at $expectedApp"
}
$app = $controllers[0]

function Invoke-WallpaperCli([string[]] $Arguments) {
    $response = & $Exe @Arguments 2>&1
    if ($LASTEXITCODE) { throw "Command '$Arguments' failed: $response" }
    $response
}

function Read-PlaybackStatus {
    $status = Invoke-WallpaperCli @('status','--json') | ConvertFrom-Json
    $expected = if ($Mode -eq 'paused') { 'paused' } else { 'playing' }
    if ($status.clip -ine $Clip -or $status.playback -ne $expected) {
        throw "Expected $expected for the test clip. Observed $($status.playback) $($status.reason)"
    }
    if ($Mode -in 'on','off' -and $status.visualizer.enabled -ne ($Mode -eq 'on')) {
        throw "Expected visualizer $Mode. Use baseline for a release without visualizer support."
    }
    $status
}

if ($Prepare) {
    if ($Mode -ne 'baseline') {
        $state = if ($Mode -eq 'off') { 'off' } else { 'on' }
        $null = Invoke-WallpaperCli @('visualizer',$state)
    }
    $null = Invoke-WallpaperCli @('set',$Clip)
    if ($Mode -eq 'paused') {
        Start-Sleep -Seconds 2
        $null = Invoke-WallpaperCli @('pause')
    }
    Start-Sleep -Seconds 3
}
$null = Read-PlaybackStatus

# One category snapshot supports all adapter/engine instances. Use matching
# instance pairs rather than reporting absent GPU counters as zero usage.
$gpu = [Diagnostics.PerformanceCounterCategory]::new('GPU Engine')
$instancePattern = '^pid_' + $app.Id + '_.*_engtype_(3D|VideoDecode)$'
function Read-EngineSamples {
    $samples = @{}
    if ($gpu) {
        try {
            $all = $gpu.ReadCategory()['Utilization Percentage']
            if ($null -eq $all) { throw 'GPU Engine utilization counter unavailable.' }
            foreach ($name in $all.Keys) {
                if ($name -match $instancePattern) { $samples[$name] = $all[$name].Sample }
            }
        } catch {
            Write-Warning "GPU metrics unavailable. $($_.Exception.Message)"
            $script:gpu = $null
        }
    }
    $samples
}

function Get-EngineLoad($First, $Last, [string] $Engine) {
    $load = $null
    foreach ($key in $Last.Keys) {
        if (!$key.EndsWith($Engine,[StringComparison]::OrdinalIgnoreCase) -or !$First.ContainsKey($key)) { continue }
        $value = [Diagnostics.CounterSample]::Calculate($First[$key], $Last[$key])
        if ([float]::IsFinite($value) -and $value -ge 0) { $load = [double]$load + $value }
    }
    if ($null -ne $load) { [Math]::Round($load, 4) }
}

function Get-FrameDelta($Before, $After) {
    if ($null -ne $Before -and $null -ne $After -and $After -ge $Before) { $After - $Before }
}

$previousGpu = Read-EngineSamples
$first = Read-PlaybackStatus
$app.Refresh()
$previousCpu = $app.TotalProcessorTime.TotalSeconds
$previousTime = 0
$startPrivate = $app.PrivateMemorySize64 / 1MB
$clock = [Diagnostics.Stopwatch]::StartNew()
$rows = [Collections.Generic.List[object]]::new()
for ($second = 1; $second -le $DurationSeconds; ++$second) {
    $delay = 1000 * $second - $clock.ElapsedMilliseconds
    if ($delay -gt 0) { Start-Sleep -Milliseconds $delay }
    $status = Read-PlaybackStatus
    $currentGpu = Read-EngineSamples
    $app.Refresh()
    if ($app.HasExited) { throw 'Controller exited during playback measurement.' }
    $cpu = $app.TotalProcessorTime.TotalSeconds
    $now = $clock.Elapsed.TotalSeconds
    $usage = 100 * ($cpu - $previousCpu) / (($now - $previousTime) * [Environment]::ProcessorCount)
    $row = [pscustomobject]@{
        Mode              = $Mode
        ElapsedSeconds    = [Math]::Round($now, 3)
        CpuPercent        = [Math]::Round($usage, 4)
        Gpu3DPercent      = Get-EngineLoad $previousGpu $currentGpu '3D'
        VideoDecodePercent = Get-EngineLoad $previousGpu $currentGpu 'VideoDecode'
        WorkingSetMiB     = [Math]::Round($app.WorkingSet64 / 1MB, 3)
        PrivateMiB        = [Math]::Round($app.PrivateMemorySize64 / 1MB, 3)
        FramesRendered    = $status.frames_rendered
        FramesDropped     = $status.frames_dropped
        VisualizerFrames  = $status.visualizer.frames
    }
    $rows.Add($row)
    $row | Export-Csv -LiteralPath $Output -Append -Encoding utf8
    $previousCpu = $cpu
    $previousTime = $now
    $previousGpu = $currentGpu
}

function Get-SampleMean([string] $Property) {
    $mean = ($rows | Where-Object { $null -ne $_.$Property } | Measure-Object -Property $Property -Average).Average
    if ($null -ne $mean) { [Math]::Round($mean, 4) }
}

$summary = [pscustomobject]@{
    Output = $Output
    Mode = $Mode
    Samples = $rows.Count
    ElapsedSeconds = $rows[-1].ElapsedSeconds
    MeanCpuPercent = Get-SampleMean CpuPercent
    MeanGpu3DPercent = Get-SampleMean Gpu3DPercent
    MeanVideoDecodePercent = Get-SampleMean VideoDecodePercent
    MeanWorkingSetMiB = Get-SampleMean WorkingSetMiB
    MeanPrivateMiB = Get-SampleMean PrivateMiB
    PrivateChangeMiB = [Math]::Round($rows[-1].PrivateMiB - $startPrivate, 3)
    FramesRendered = Get-FrameDelta $first.frames_rendered $status.frames_rendered
    FramesDropped = Get-FrameDelta $first.frames_dropped $status.frames_dropped
    VisualizerFrames = Get-FrameDelta $first.visualizer.frames $status.visualizer.frames
}
$summary
if ($Mode -eq 'paused' -and ($summary.FramesRendered -gt 0 -or $summary.VisualizerFrames -gt 0)) {
    throw 'Frame counters advanced during pause.'
}
if ($Mode -eq 'on' -and !($summary.VisualizerFrames -gt 0)) {
    Write-Warning 'No visualizer frames measured. Verify the loopback endpoint and reference audio.'
}
