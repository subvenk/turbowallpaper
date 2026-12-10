[CmdletBinding()]
param([switch] $Uninstall)

Set-StrictMode -Version 3.0
$ErrorActionPreference = 'Stop'

$localAppData = [Environment]::GetFolderPath('LocalApplicationData')
$programsMenu = [Environment]::GetFolderPath('Programs')
if (-not $localAppData -or -not $programsMenu) {
    throw 'Windows did not provide the per-user application and Start menu folders.'
}

$installDirectory = [IO.Path]::GetFullPath((Join-Path $localAppData 'Programs\TurboWallpaper'))
$appPath = Join-Path $installDirectory 'TurboWallpaper.App.exe'
$cliPath = Join-Path $installDirectory 'turbowallpaper.exe'
$shortcutPath = Join-Path $programsMenu 'TurboWallpaper.lnk'
$installedNames = @(
    'TurboWallpaper.App.exe'
    'turbowallpaper.exe'
    'Install-TurboWallpaper.ps1'
    'Uninstall-TurboWallpaper.ps1'
)

function Test-InstallPath([string] $Entry) {
    $expanded = [Environment]::ExpandEnvironmentVariables($Entry.Trim().Trim('"'))
    return $expanded.TrimEnd('\', '/') -ieq $installDirectory
}

function Update-PathEntries([string] $PathValue, [bool] $Add) {
    $entries = [Collections.Generic.List[string]]::new()
    $found = $false
    if ($PathValue) {
        foreach ($entry in $PathValue.Split(';')) {
            if (-not (Test-InstallPath $entry)) {
                $entries.Add($entry)
            } elseif ($Add -and -not $found) {
                $entries.Add($installDirectory)
                $found = $true
            }
        }
    }
    if ($Add -and -not $found) {
        $entries.Add($installDirectory)
    }
    return [string]::Join(';', $entries)
}

function Send-EnvironmentChange {
    if (-not ('TurboWallpaper.InstallEnvironment' -as [type])) {
        Add-Type -TypeDefinition @'
using System;
using System.Runtime.InteropServices;

namespace TurboWallpaper {
    public static class InstallEnvironment {
        [DllImport("user32.dll", CharSet = CharSet.Unicode)]
        private static extern IntPtr SendMessageTimeout(
            IntPtr window, uint message, UIntPtr wParam, string lParam,
            uint flags, uint timeout, out UIntPtr result);

        public static void Broadcast() {
            UIntPtr ignored;
            SendMessageTimeout(new IntPtr(0xffff), 0x001a, UIntPtr.Zero, "Environment", 0x0002, 1000, out ignored);
        }
    }
}
'@
    }
    [TurboWallpaper.InstallEnvironment]::Broadcast()
}

function Set-InstallOnPath([bool] $Add) {
    $changed = $false
    $user = [Microsoft.Win32.Registry]::CurrentUser
    $environment = $user.OpenSubKey('Environment', $true)
    if (-not $environment -and $Add) {
        $environment = $user.CreateSubKey('Environment')
    }
    if ($environment) {
        try {
            $original = [string] $environment.GetValue('Path', '', 'DoNotExpandEnvironmentNames')
            $updated = Update-PathEntries $original $Add
            if ($updated -cne $original) {
                $kind = [Microsoft.Win32.RegistryValueKind]::ExpandString
                if ($environment.GetValueNames() -contains 'Path') {
                    $kind = $environment.GetValueKind('Path')
                }
                $environment.SetValue('Path', $updated, $kind)
                $changed = $true
            }
        } finally {
            $environment.Dispose()
        }
    }
    $env:Path = Update-PathEntries ([string] $env:Path) $Add
    if ($changed) {
        Send-EnvironmentChange
    }
}

function Close-InstalledWallpaper {
    $sessionId = [Diagnostics.Process]::GetCurrentProcess().SessionId
    $running = @(Get-Process -Name 'TurboWallpaper.App' -ErrorAction SilentlyContinue |
        Where-Object { $_.SessionId -eq $sessionId -and $_.Path -ieq $appPath })
    if ($running.Count -eq 0) {
        return
    }
    if (-not (Test-Path -LiteralPath $cliPath -PathType Leaf)) {
        throw 'Exit TurboWallpaper from its tray menu, then run this script again.'
    }
    & $cliPath exit
    if ($LASTEXITCODE -ne 0) {
        throw 'Could not exit TurboWallpaper. Exit from the tray menu and run this script again.'
    }
    foreach ($wallpaper in $running) {
        if (-not $wallpaper.WaitForExit(10000)) {
            throw 'TurboWallpaper is still running. Exit from the tray menu and run this script again.'
        }
    }
}

function Install-Files([string] $SourceDirectory) {
    $stage = Join-Path $installDirectory ('.setup-' + [Guid]::NewGuid().ToString('N'))
    $null = [IO.Directory]::CreateDirectory($stage)
    $updatedNames = [Collections.Generic.List[string]]::new()
    $preserveBackups = $false
    try {
        foreach ($name in $installedNames) {
            [IO.File]::Copy((Join-Path $SourceDirectory $name), (Join-Path $stage $name))
        }
        foreach ($name in $installedNames) {
            $source = Join-Path $stage $name
            $target = Join-Path $installDirectory $name
            if ([IO.File]::Exists($target)) {
                [IO.File]::Replace($source, $target, (Join-Path $stage "$name.backup"), $true)
            } else {
                [IO.File]::Move($source, $target)
            }
            $updatedNames.Add($name)
        }
    } catch {
        for ($index = $updatedNames.Count - 1; $index -ge 0; $index--) {
            $name = $updatedNames[$index]
            $target = Join-Path $installDirectory $name
            $backup = Join-Path $stage "$name.backup"
            try {
                if ([IO.File]::Exists($backup)) {
                    [IO.File]::Replace($backup, $target, [NullString]::Value, $true)
                } else {
                    [IO.File]::Delete($target)
                }
            } catch {
                $preserveBackups = $true
                Write-Warning "Could not restore $target. Setup backups are in $stage."
            }
        }
        throw
    } finally {
        if (-not $preserveBackups) {
            foreach ($name in $installedNames) {
                [IO.File]::Delete((Join-Path $stage $name))
                [IO.File]::Delete((Join-Path $stage "$name.backup"))
            }
            [IO.Directory]::Delete($stage)
        }
    }
}

$installItem = Get-Item -LiteralPath $installDirectory -Force -ErrorAction SilentlyContinue
if ($installItem -and (
    -not $installItem.PSIsContainer -or ($installItem.Attributes -band [IO.FileAttributes]::ReparsePoint)
)) {
    throw "The install path must be a regular directory: $installDirectory"
}

if (-not $Uninstall) {
    if ([IO.Path]::GetFullPath($PSScriptRoot).TrimEnd('\') -ieq $installDirectory) {
        throw 'Run the installer from an extracted TurboWallpaper ZIP outside the install directory.'
    }
    foreach ($name in $installedNames) {
        if (-not (Test-Path -LiteralPath (Join-Path $PSScriptRoot $name) -PathType Leaf)) {
            throw "Missing $name. Extract the entire TurboWallpaper ZIP before running the installer."
        }
    }
}

$shell = New-Object -ComObject WScript.Shell
$shortcut = $null
if ([IO.File]::Exists($shortcutPath)) {
    $shortcut = $shell.CreateShortcut($shortcutPath)
    if ($shortcut.TargetPath -ine $appPath) {
        if (-not $Uninstall) {
            throw "A Start menu shortcut already uses this name: $shortcutPath"
        }
        $shortcut = $null
    }
}

Close-InstalledWallpaper

if ($Uninstall) {
    Set-InstallOnPath $false
    $run = [Microsoft.Win32.Registry]::CurrentUser.OpenSubKey('Software\Microsoft\Windows\CurrentVersion\Run', $true)
    if ($run) {
        try {
            $run.DeleteValue('TurboWallpaper', $false)
        } finally {
            $run.Dispose()
        }
    }
    if ($shortcut) {
        [IO.File]::Delete($shortcutPath)
    }
    if ($installItem) {
        foreach ($name in $installedNames) {
            [IO.File]::Delete((Join-Path $installDirectory $name))
        }
        if (-not (Get-ChildItem -LiteralPath $installDirectory -Force | Select-Object -First 1)) {
            [IO.Directory]::Delete($installDirectory)
        }
    }
    Write-Host 'TurboWallpaper was removed.'
    return
}

$null = [IO.Directory]::CreateDirectory($installDirectory)
Install-Files $PSScriptRoot

if (-not $shortcut) {
    $shortcut = $shell.CreateShortcut($shortcutPath)
}
$shortcut.TargetPath = $appPath
$shortcut.IconLocation = "$appPath,0"
$shortcut.WorkingDirectory = $installDirectory
$shortcut.Description = 'Set and control your live wallpaper'
$shortcut.Save()
Set-InstallOnPath $true

Write-Host "TurboWallpaper is installed at $installDirectory"
Write-Host 'Open TurboWallpaper from Start or run turbowallpaper --help in a new PowerShell window.'
