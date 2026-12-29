#Requires -RunAsAdministrator
# Puts the refraction helper for Smooth in place and starts it.
# -Auto: also start it with Windows. Without it, a restart of the PC leaves it off.
param([switch]$Auto)
$ErrorActionPreference = 'Stop'
$name = 'SmoothRefraction'
$app = "$env:ProgramFiles\Smooth Refraction"
$data = "$env:ProgramData\SmoothRefraction"
$from = Join-Path $PSScriptRoot 'bin'
function Invoke-Tool { param($exe) & $exe @args | Out-Null; if ($LASTEXITCODE) { throw "$exe $args : $LASTEXITCODE" } }
if (Get-Service $name -ErrorAction SilentlyContinue) { throw 'Already installed. Run uninstall.ps1 first.' }
if (Get-Service 'OpenGlassHost' -ErrorAction SilentlyContinue) { throw 'OpenFluidGlass or OpenGlass is installed. Both at once would break the desktop.' }
New-Item -ItemType Directory -Force $app, $data, "$data\symbols", "$data\dumps" | Out-Null
Copy-Item "$from\OpenGlass.dll", "$from\OpenGlassHost.exe" $app -Force
# What runs with full rights can be changed by administrators only. S-1-5-90-0 is the compositor.
$base = '*S-1-5-18:(OI)(CI)F', '*S-1-5-32-544:(OI)(CI)F'
Invoke-Tool icacls.exe $app /inheritance:r /grant:r @base '*S-1-5-32-545:(OI)(CI)RX' '*S-1-5-90-0:(OI)(CI)RX'
Invoke-Tool icacls.exe $data /inheritance:r /grant:r @base '*S-1-5-32-545:(OI)(CI)RX' '*S-1-5-90-0:(OI)(CI)RX'
Invoke-Tool icacls.exe "$data\symbols" /inheritance:r /grant:r @base '*S-1-5-32-545:(OI)(CI)R' '*S-1-5-90-0:(OI)(CI)RWD'
Invoke-Tool icacls.exe "$data\dumps" /inheritance:r /grant:r @base '*S-1-5-90-0:(OI)(CI)M'
$start = if ($Auto) { 'Automatic' } else { 'Manual' }
New-Service -Name $name -BinaryPathName "`"$app\OpenGlassHost.exe`"" -DisplayName 'Smooth refraction' -Description 'Lets the glass of Smooth bend what is behind it.' -StartupType $start | Out-Null
# The helper draws the round window buttons as well while Smooth runs and wants them. Off without this value.
Set-ItemProperty 'HKLM:\SOFTWARE\Microsoft\Windows\DWM' -Name SmoothMacButtons -Value 1 -Type DWord
Start-Service $name
Get-Service $name
