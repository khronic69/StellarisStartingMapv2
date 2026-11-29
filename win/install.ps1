# Copies version.dll and startingmap\ into the Stellaris folder, or removes them.
# Steam's Play button is left alone. No file that shipped with the game is replaced.

param(
    [string]$GameDir,
    [switch]$Uninstall,
    [switch]$Elevated
)

$ErrorActionPreference = "Stop"
$ProxyMarker = "StellarisStartingMap.proxy"
$ModMarker = "StellarisStartingMap.mod"

function Stop-Install {
    param([string]$Message)
    Write-Host $Message
    exit 1
}

function Test-Marker {
    param([string]$Path, [string]$Marker)
    if (-not (Test-Path -LiteralPath $Path)) {
        return $false
    }
    $bytes = [System.IO.File]::ReadAllBytes($Path)
    $text = [System.Text.Encoding]::ASCII.GetString($bytes)
    return $text.Contains($Marker)
}

function Add-Unique {
    param($List, [string]$Path)
    if (-not $Path) {
        return
    }
    $full = $Path.Trim().TrimEnd('\')
    if (-not $full) {
        return
    }
    foreach ($have in $List) {
        if ($have -ieq $full) {
            return
        }
    }
    [void]$List.Add($full)
}

function Get-SteamLibraries {
    $libs = New-Object System.Collections.Generic.List[string]
    $reg = Get-ItemProperty -Path "HKCU:\Software\Valve\Steam" -ErrorAction SilentlyContinue
    if ($reg -and $reg.SteamPath) {
        Add-Unique $libs ($reg.SteamPath -replace '/', '\')
    }
    $seeds = @($libs)
    foreach ($lib in $seeds) {
        $vdf = Join-Path $lib "steamapps\libraryfolders.vdf"
        if (-not (Test-Path -LiteralPath $vdf)) {
            continue
        }
        $text = Get-Content -LiteralPath $vdf -Raw
        foreach ($match in [regex]::Matches($text, '"path"\s+"([^"]+)"')) {
            Add-Unique $libs ($match.Groups[1].Value -replace '\\\\', '\')
        }
    }
    return $libs
}

function Find-StellarisFolders {
    $found = New-Object System.Collections.Generic.List[string]
    if ($GameDir) {
        $dir = $GameDir.Trim().TrimEnd('\')
        if (-not (Test-Path -LiteralPath (Join-Path $dir "stellaris.exe"))) {
            Stop-Install "stellaris.exe is not in $dir"
        }
        [void]$found.Add($dir)
        return $found
    }
    $keys = @(
        "HKLM:\SOFTWARE\WOW6432Node\Microsoft\Windows\CurrentVersion\Uninstall\*",
        "HKLM:\SOFTWARE\Microsoft\Windows\CurrentVersion\Uninstall\*"
    )
    foreach ($key in $keys) {
        foreach ($app in (Get-ItemProperty $key -ErrorAction SilentlyContinue)) {
            if ($app.DisplayName -ne "Stellaris" -or -not $app.InstallLocation) {
                continue
            }
            $dir = $app.InstallLocation.Trim().TrimEnd('\')
            if (Test-Path -LiteralPath (Join-Path $dir "stellaris.exe")) {
                Add-Unique $found $dir
            }
        }
    }
    foreach ($lib in (Get-SteamLibraries)) {
        $dir = Join-Path $lib "steamapps\common\Stellaris"
        if (Test-Path -LiteralPath (Join-Path $dir "stellaris.exe")) {
            Add-Unique $found $dir
        }
    }
    return $found
}

function Copy-ModFile {
    param([string]$Source, [string]$Dest)
    $folder = Split-Path -Parent $Dest
    if (-not (Test-Path -LiteralPath $folder)) {
        New-Item -ItemType Directory -Path $folder | Out-Null
    }
    Copy-Item -LiteralPath $Source -Destination $Dest -Force
}

function Test-CanWriteFolder {
    param([string]$Folder)
    $probe = Join-Path $Folder (".startmap-write-" + [guid]::NewGuid().ToString("N"))
    try {
        New-Item -ItemType File -Path $probe -Force | Out-Null
        Remove-Item -LiteralPath $probe -Force
        return $true
    } catch {
        return $false
    }
}

function Request-Elevation {
    $batName = "install.bat"
    if ($Uninstall) {
        $batName = "uninstall.bat"
    }
    $bat = Join-Path $here $batName
    $arg = "-Elevated"
    if ($GameDir) {
        $safe = $GameDir.Replace('"', "")
        $arg += " -GameDir `"$safe`""
    }
    Write-Host "The Stellaris folder needs an administrator. Approve the Windows prompt to continue."
    try {
        Start-Process -FilePath $bat -Verb RunAs -ArgumentList $arg | Out-Null
    } catch {
        Stop-Install "The permission prompt was closed. The Stellaris folder was not changed."
    }
    exit 2
}

$here = Split-Path -Parent $MyInvocation.MyCommand.Path
$versionSrc = Join-Path $here "version.dll"
$startmapSrc = Join-Path $here "startingmap\startmap.dll"

if (-not $Uninstall) {
    if (-not (Test-Marker $versionSrc $ProxyMarker)) {
        Stop-Install "version.dll next to install.ps1 is not this package."
    }
    if (-not (Test-Marker $startmapSrc $ModMarker)) {
        Stop-Install "startingmap\startmap.dll next to install.ps1 is not this package."
    }
}

$games = @(Find-StellarisFolders | Where-Object { $_ })
if ($games.Count -eq 0) {
    Write-Host "Stellaris is not ready. Wait until Steam finishes installing, then run this again."
    exit 1
}
if ($games.Count -gt 1 -and -not $GameDir) {
    Write-Host "More than one Stellaris folder was found. Run install.bat -GameDir `"path\to\Stellaris`""
    foreach ($dir in $games) {
        Write-Host "  $dir"
    }
    exit 1
}

$game = $games[0]
$versionDest = Join-Path $game "version.dll"
$startmapDest = Join-Path $game "startingmap\startmap.dll"
$logDest = Join-Path $game "startingmap\stellaris-win.log"
$noteDest = Join-Path $game "startingmap-load.log"
$modDir = Join-Path $game "startingmap"

if (Get-Process -Name stellaris -ErrorAction SilentlyContinue) {
    Stop-Install "Stellaris is running. Close it, then run this again."
}

if ((Test-Path -LiteralPath $versionDest) -and -not (Test-Marker $versionDest $ProxyMarker)) {
    if ($Uninstall) {
        Stop-Install "version.dll in the Stellaris folder is not this editor. It was left in place."
    }
    Stop-Install "The Stellaris folder already has a version.dll, and it is not this editor. Install stopped."
}

$needsWrite = -not $Uninstall
if ($Uninstall) {
    $needsWrite = (Test-Path -LiteralPath $versionDest) -or (Test-Path -LiteralPath $modDir) -or (Test-Path -LiteralPath $noteDest)
}
if ($needsWrite -and -not (Test-CanWriteFolder $game)) {
    if ($Elevated) {
        Stop-Install "Could not change the Stellaris folder. It was left as it was."
    }
    Request-Elevation
}

if ($Uninstall) {
    if (Test-Path -LiteralPath $versionDest) {
        Remove-Item -LiteralPath $versionDest -Force
    }
    if ((Test-Path -LiteralPath $startmapDest) -and (Test-Marker $startmapDest $ModMarker)) {
        Remove-Item -LiteralPath $startmapDest -Force
    }
    if (Test-Path -LiteralPath $logDest) {
        Remove-Item -LiteralPath $logDest -Force
    }
    if (Test-Path -LiteralPath $noteDest) {
        Remove-Item -LiteralPath $noteDest -Force
    }
    if (Test-Path -LiteralPath $modDir) {
        $left = Get-ChildItem -LiteralPath $modDir -Force
        if (-not $left) {
            Remove-Item -LiteralPath $modDir -Force
        }
    }
    Write-Host "Removed the starting map from"
    Write-Host "  $game"
    exit 0
}

try {
    Copy-ModFile $versionSrc $versionDest
    Copy-ModFile $startmapSrc $startmapDest
} catch {
    Stop-Install "Could not copy into the Stellaris folder. Close the game and run install.bat again. $($_.Exception.Message)"
}

Write-Host "Installed. Start Stellaris from Steam as usual."
Write-Host "  $game"
exit 0
