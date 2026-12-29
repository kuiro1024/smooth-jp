#Requires -RunAsAdministrator
# Replaces the refraction helper with the one in bin. How it starts stays as it is.
$ErrorActionPreference = 'Stop'
$name = 'SmoothRefraction'
$app = "$env:ProgramFiles\Smooth Refraction"
$from = Join-Path $PSScriptRoot 'bin'
# The helper draws the round window buttons as well while Smooth runs and wants them. Off without this value.
Set-ItemProperty 'HKLM:\SOFTWARE\Microsoft\Windows\DWM' -Name SmoothMacButtons -Value 1 -Type DWord
Stop-Service $name
(Get-Service $name).WaitForStatus('Stopped', '00:00:20')
# The compositor lets go of the old file a moment after the service has stopped.
for ($i = 0; ; $i++) {
    try { Copy-Item "$from\OpenGlass.dll", "$from\OpenGlassHost.exe" $app -Force; break }
    catch { if ($i -ge 40) { Start-Service $name; throw }; Start-Sleep -Milliseconds 250 }
}
Start-Service $name
Get-Service $name
"copied after $i waits, same file: " + ((Get-FileHash "$app\OpenGlass.dll").Hash -eq (Get-FileHash "$from\OpenGlass.dll").Hash)
