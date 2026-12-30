<#
.SYNOPSIS
Builds dist/windows, a folder that runs from anywhere. bloodclicker.exe opens the window; bloodclicker.com is the same program for terminals.
#>
. "$PSScriptRoot/env.ps1"
Set-Location $root
$folder = Join-Path $root 'dist\windows'
$console = Join-Path $folder 'bloodclicker.com'
$window = Join-Path $folder 'bloodclicker.exe'
New-Item -ItemType Directory -Force $folder | Out-Null
Invoke-Checked blood @('build', 'app.main', '--release', '-o', $window)
$bytes = [IO.File]::ReadAllBytes($window)
$subsystem = [BitConverter]::ToInt32($bytes, 0x3c) + 0x5c
if ($bytes[$subsystem] -notin 2, 3) { throw 'The built program has an unknown layout.' }
$bytes[$subsystem] = 3
[IO.File]::WriteAllBytes($console, $bytes)
$bytes[$subsystem] = 2
[IO.File]::WriteAllBytes($window, $bytes)
Write-Host "Built $folder"
