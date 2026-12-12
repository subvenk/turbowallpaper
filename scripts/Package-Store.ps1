[CmdletBinding(DefaultParameterSetName='Store')]
param(
    [Parameter(Mandatory, ParameterSetName='Test')][switch] $TestPackage,
    [Parameter(Mandatory, ParameterSetName='Store')][ValidateNotNullOrEmpty()][string] $IdentityName,
    [Parameter(Mandatory, ParameterSetName='Store')][ValidateNotNullOrEmpty()][string] $Publisher,
    [Parameter(Mandatory, ParameterSetName='Store')][ValidateNotNullOrEmpty()][string] $PublisherDisplayName,
    [version] $Version = '1.0.0.0'
)
$ErrorActionPreference = 'Stop'
if ($Version.Major -lt 1 -or $Version.Revision -ne 0) { throw 'Use a Store version such as 1.0.0.0.' }
$root = Split-Path $PSScriptRoot
$compiler = Get-ChildItem "${env:ProgramFiles(x86)}\Windows Kits\10\bin\10.*\x64\makeappx.exe" |
    Sort-Object { [version]$_.Directory.Parent.Name } -Descending | Select-Object -First 1
if (!$compiler) { throw 'Install the Windows SDK with MakeAppx.' }
$stage = Join-Path $root "out\msix\$([guid]::NewGuid())"
$assets = New-Item "$stage\Assets" -ItemType Directory -Force
$dist = New-Item "$root\dist" -ItemType Directory -Force
$label = if ($TestPackage) { 'TEST' } else { 'Store' }
$output = Join-Path $dist "TurboWallpaper-$label-$Version-x64.msix"
[xml]$xml = Get-Content "$root\store\AppxManifest.xml" -Raw
if (!$TestPackage) {
    $xml.Package.Identity.SetAttribute('Name', $IdentityName)
    $xml.Package.Identity.SetAttribute('Publisher', $Publisher)
    $xml.Package.Properties.PublisherDisplayName = $PublisherDisplayName
}
$xml.Package.Identity.SetAttribute('Version', $Version.ToString())
$xml.Save("$stage\AppxManifest.xml")
foreach ($exe in 'TurboWallpaper.App.exe','turbowallpaper.exe') {
    Copy-Item -LiteralPath "$root\out\build\Release\$exe" -Destination $stage
}
Add-Type -AssemblyName System.Drawing
$icon = [Drawing.Image]::FromFile("$root\assets\turbowallpaper.png")
try {
    foreach ($size in 44,50,150) {
        $name = if ($size -eq 50) { 'StoreLogo' } else { "Square$size" }
        $bitmap = [Drawing.Bitmap]::new($icon, $size, $size)
        try { $bitmap.Save("$assets\$name.png", [Drawing.Imaging.ImageFormat]::Png) }
        finally { $bitmap.Dispose() }
    }
} finally { $icon.Dispose() }
& $compiler.FullName pack /o /d $stage /p $output
if ($LASTEXITCODE) { throw 'MakeAppx validation failed.' }
Get-Item $output
