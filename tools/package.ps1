<#
.SYNOPSIS
Builds the Windows download, dist/bloodclicker-VERSION-windows-x86_64.zip. It runs on every x86-64 PC and carries the Visual C++ runtime.
#>
. "$PSScriptRoot/env.ps1"
$env:BLOOD_CPU = 'generic'
& "$PSScriptRoot/build.ps1"
$app = [regex]::Match([IO.File]::ReadAllText("$root/app/package.blood"), 'version: "(.*)"').Groups[1].Value
$name = "bloodclicker-$app-windows-x86_64"
$folder = Join-Path $root "dist/$name"
$archive = "$folder.zip"
$studio = & "${env:ProgramFiles(x86)}\Microsoft Visual Studio\Installer\vswhere.exe" -latest -products * -property installationPath
$runtime = Get-ChildItem "$studio\VC\Redist\MSVC\*\x64\Microsoft.VC*.CRT\vcruntime140.dll" | Sort-Object { $_.VersionInfo.FileVersionRaw } | Select-Object -Last 1
if (-not $runtime) { throw 'The Visual C++ runtime is missing. Install the Visual Studio C++ build tools.' }
if (Test-Path $folder) { Remove-Item $folder -Recurse -Force }
New-Item -ItemType Directory $folder | Out-Null
Copy-Item "$root/dist/windows/bloodclicker.exe", "$root/dist/windows/bloodclicker.com", $runtime, "$root/LICENSE", "$root/licenses" $folder -Recurse
Compress-Archive "$folder/*" $archive -Force
Write-Host "Built $archive"
