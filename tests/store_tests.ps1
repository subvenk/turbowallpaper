$ErrorActionPreference = 'Stop'
$root = Split-Path $PSScriptRoot
& "$root\scripts\Package-Store.ps1" -TestPackage
$package = "$root\dist\TurboWallpaper-TEST-1.0.0.0-x64.msix"
$zip = [IO.Compression.ZipFile]::OpenRead($package)
try {
    $reader = [IO.StreamReader]::new($zip.GetEntry('AppxManifest.xml').Open())
    try { [xml]$manifest = $reader.ReadToEnd() } finally { $reader.Dispose() }
    $identity = $manifest.Package.Identity
    if ($identity.Name -ne 'TurboWallpaper.PackagingTest' -or $identity.ProcessorArchitecture -ne 'x64') {
        throw 'Wrong test identity or architecture'
    }
    # The installer and packaged app must accept the same Windows 10 baseline.
    $setup = Get-Content -LiteralPath "$root/scripts/TurboWallpaper.iss" -Raw
    if ($setup -notmatch '(?m)^MinVersion=10\.0\.19041\r?$' -or
        $manifest.Package.Dependencies.TargetDeviceFamily.MinVersion -ne '10.0.19041.0') {
        throw 'Windows 10 version 2004 must be accepted by both packages'
    }
    $app = $manifest.Package.Applications.Application
    $task = $app.Extensions.Extension | Where-Object Category -eq 'windows.startupTask'
    $cli = $app.Extensions.Extension | Where-Object Category -eq 'windows.appExecutionAlias'
    if ($task.StartupTask.TaskId -ne 'TurboWallpaperStartup' -or $task.StartupTask.Enabled -ne 'false' -or
        $task.Parameters -ne '--startup' -or $task.Executable -ne $app.Executable) { throw 'Incorrect startup registration' }
    if ($cli.AppExecutionAlias.ExecutionAlias.Alias -ne 'turbowallpaper.exe' -or
        $cli.AppExecutionAlias.Subsystem -ne 'console') { throw 'Incorrect CLI registration' }
    foreach ($exe in $app.Executable,$cli.Executable) {
        $stream = $zip.GetEntry($exe).Open()
        try {
            if ((Get-FileHash -InputStream $stream).Hash -ne (Get-FileHash "$root\out\build\Release\$exe").Hash) {
                throw "Unexpected binary for $exe"
            }
        } finally { $stream.Dispose() }
    }
    foreach ($logo in $manifest.Package.Properties.Logo,$app.VisualElements.Square44x44Logo,$app.VisualElements.Square150x150Logo) {
        if (!$zip.GetEntry($logo.Replace('\','/'))) { throw "Missing artwork $logo" }
    }
    if ($zip.Entries.FullName -match '\.ps1$|Setup-x64.exe') { throw 'Installer inside MSIX' }
} finally { $zip.Dispose() }
