<#
.SYNOPSIS
Runs the tests of every package, or only of the named ones, side by side.
#>
param([string[]]$Package)
. "$PSScriptRoot/env.ps1"
Set-Location $root
if (-not $Package) { $Package = Get-Member }
$checkout = [Convert]::ToHexString([Security.Cryptography.SHA256]::HashData([Text.Encoding]::UTF8.GetBytes($root.ToLowerInvariant()))).Substring(0, 12)
$caches = Join-Path $env:LOCALAPPDATA "bloodclicker-db\$checkout"
$runs = foreach ($name in $Package) {
    Start-ThreadJob -ThrottleLimit 8 -Name $name -ArgumentList $name, $root, $caches {
        param($name, $root, $caches)
        Set-Location $root
        $said = @(& blood --db "$caches\$name" test "$name/" 2>&1 | ForEach-Object { "$_" })
        [pscustomobject]@{ Name = $name; Status = $LASTEXITCODE; Said = $said }
    }
}
$failed = 0
foreach ($run in $runs | Receive-Job -Wait -AutoRemoveJob) {
    Write-Host "== $($run.Name)"
    if ($run.Status -eq 0) { Write-Host $run.Said[-1] } else { $run.Said | Write-Host; $failed++ }
}
exit $failed
