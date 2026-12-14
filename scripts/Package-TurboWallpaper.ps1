[CmdletBinding()]
param(
    [string] $BuildDirectory = (Join-Path $PSScriptRoot '..\out\build\Release'),
    [string] $OutputPath = (Join-Path $PSScriptRoot '..\dist\TurboWallpaper-win-x64.zip')
)

Set-StrictMode -Version 3.0
$ErrorActionPreference = 'Stop'

$files = [ordered]@{
    'TurboWallpaper.App.exe'       = Join-Path $BuildDirectory 'TurboWallpaper.App.exe'
    'turbowallpaper.exe'           = Join-Path $BuildDirectory 'turbowallpaper.exe'
    'Install-TurboWallpaper.ps1'   = Join-Path $PSScriptRoot 'Install-TurboWallpaper.ps1'
    'Uninstall-TurboWallpaper.ps1' = Join-Path $PSScriptRoot 'Uninstall-TurboWallpaper.ps1'
    'README.md'                   = Join-Path $PSScriptRoot '..\README.md'
    'assets/skyline-idle.svg'      = Join-Path $PSScriptRoot '..\assets\skyline-idle.svg'
    'assets/scenes.webp'           = Join-Path $PSScriptRoot '..\assets\scenes.webp'
    'assets/resonance.webp'        = Join-Path $PSScriptRoot '..\assets\resonance.webp'
    'assets/walkthrough.webp'      = Join-Path $PSScriptRoot '..\assets\walkthrough.webp'
    'assets/skyline.png'           = Join-Path $PSScriptRoot '..\assets\skyline.png'
    'assets/library.png'           = Join-Path $PSScriptRoot '..\assets\library.png'
    'assets/visualizer.png'        = Join-Path $PSScriptRoot '..\assets\visualizer.png'
    'assets/prism.png'             = Join-Path $PSScriptRoot '..\assets\prism.png'
    'docs/Prism-depth.md'          = Join-Path $PSScriptRoot '..\docs\Prism-depth.md'
    'scripts/Prism-Depth.py'       = Join-Path $PSScriptRoot 'Prism-Depth.py'
}
foreach ($source in $files.Values) {
    if (-not (Test-Path -LiteralPath $source -PathType Leaf)) {
        throw "Missing package file: $source"
    }
}

Add-Type -AssemblyName System.IO.Compression, System.IO.Compression.FileSystem
$archivePath = $ExecutionContext.SessionState.Path.GetUnresolvedProviderPathFromPSPath($OutputPath)
if ([IO.Path]::GetExtension($archivePath) -ine '.zip') {
    throw 'The package output path must end in .zip.'
}
$outputDirectory = [IO.Path]::GetDirectoryName($archivePath)
$null = [IO.Directory]::CreateDirectory($outputDirectory)
$temporary = Join-Path $outputDirectory ('.turbowallpaper-' + [Guid]::NewGuid().ToString('N') + '.zip')

try {
    $archive = [IO.Compression.ZipFile]::Open($temporary, [IO.Compression.ZipArchiveMode]::Create)
    try {
        foreach ($name in $files.Keys) {
            $source = (Resolve-Path -LiteralPath $files[$name]).ProviderPath
            $null = [IO.Compression.ZipFileExtensions]::CreateEntryFromFile(
                $archive, $source, $name, [IO.Compression.CompressionLevel]::Optimal)
        }
    } finally {
        $archive.Dispose()
    }
    if ([IO.File]::Exists($archivePath)) {
        [IO.File]::Replace($temporary, $archivePath, [NullString]::Value)
    } else {
        [IO.File]::Move($temporary, $archivePath)
    }
} finally {
    [IO.File]::Delete($temporary)
}
Get-Item -LiteralPath $archivePath
