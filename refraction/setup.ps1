#Requires -RunAsAdministrator
# Installs the refraction helper, or replaces the one that is there. Started by setup.ps1 with full rights.
param([switch]$Remove)
$ErrorActionPreference = 'Stop'
try {
    if ($Remove) { & "$PSScriptRoot\uninstall.ps1" }
    elseif (Get-Service SmoothRefraction -ErrorAction SilentlyContinue) { & "$PSScriptRoot\update.ps1" }
    else { & "$PSScriptRoot\install.ps1" -Auto }
    exit 0
} catch {
    Write-Host $_ -ForegroundColor Red
    Read-Host 'Enter'
    exit 1
}
