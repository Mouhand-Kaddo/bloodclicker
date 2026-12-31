<#
.SYNOPSIS
Builds the website into dist/site. To look at it: python -m http.server 8765 --bind 127.0.0.1 --directory dist/site
#>
. "$PSScriptRoot/env.ps1"
Set-Location $root
$folder = 'dist/site'
if (Test-Path $folder) { Remove-Item $folder -Recurse -Force }
New-Item -ItemType Directory -Force $folder | Out-Null
Invoke-Checked blood @('run', 'site.main', '--', 'site/static', $folder)
Invoke-Checked blood @('build', 'pulse.pulse_size', '-o', "$folder/pulse.wasm", '--emit', 'cdylib', '--target', 'wasm32-unknown-unknown', '--opt', 'z', '--lto', 'full')
Write-Host "Built $folder"
