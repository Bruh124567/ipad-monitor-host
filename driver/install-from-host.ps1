# Elevated entry point for ipad_host. Keep signing and installation in one UAC request.
param([Parameter(Mandatory = $true)][string]$Vdctl)

$ErrorActionPreference = 'Stop'
try {
  Set-Location -LiteralPath (Split-Path -Parent $PSScriptRoot)
  & (Join-Path $PSScriptRoot 'package-and-sign.ps1')
  if ($LASTEXITCODE -ne 0) { throw 'Signing failed.' }
} catch {
  Write-Error $_ -ErrorAction Continue
  exit 10
}

try {
  & $Vdctl install (Join-Path $PSScriptRoot 'package\IpadMonitorIdd.inf')
  if ($LASTEXITCODE -ne 0) { throw 'vdctl install failed.' }
} catch {
  Write-Error $_ -ErrorAction Continue
  exit 11
}
exit 0
