[CmdletBinding()]
param()

$ErrorActionPreference = 'Stop'
$installer = Join-Path $PSScriptRoot 'Install-TurboWallpaper.ps1'
if (-not (Test-Path -LiteralPath $installer -PathType Leaf)) {
    throw 'Run the uninstaller from the TurboWallpaper installation folder or an extracted TurboWallpaper ZIP.'
}
& $installer -Uninstall
