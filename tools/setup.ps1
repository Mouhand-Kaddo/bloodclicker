<#
.SYNOPSIS
Installs the Blood toolchain this repository uses, for this account only, and turns on the commit hook.
#>
Set-StrictMode -Version Latest
$ErrorActionPreference = 'Stop'
$ProgressPreference = 'SilentlyContinue'
$root = Split-Path $PSScriptRoot
$version = [regex]::Match([IO.File]::ReadAllText("$root/workspace.blood"), 'toolchain: "(.*)"').Groups[1].Value
$sum = '096ab95093b94792736121437f43f5eed7a240d14030196c126db79dd1f6aa0b'
$folder = Join-Path $env:LOCALAPPDATA "Programs\blood-$version"

if (-not (Test-Path "$folder\bin\blood.exe")) {
    $place = Join-Path ([IO.Path]::GetTempPath()) "blood-setup-$([guid]::NewGuid())"
    $archive = Join-Path $place 'blood.zip'
    New-Item -ItemType Directory $place, (Split-Path $folder) -Force | Out-Null
    try {
        Invoke-WebRequest "https://github.com/anomalyco/blood/releases/download/v$version/blood-$version-windows-x86_64.zip" -OutFile $archive
        if ((Get-FileHash $archive -Algorithm SHA256).Hash -ne $sum) { throw "The download of Blood $version is not the expected file. Nothing was installed." }
        Expand-Archive $archive "$place\blood"
        Move-Item "$place\blood" $folder
    } finally {
        Remove-Item $place -Recurse -Force
    }
}
git -C $root config core.hooksPath .githooks
Write-Host 'Ready. Next: pwsh tools/build.ps1. Blood also needs LLVM (Clang 16 or newer) and the Visual Studio C++ build tools.'
