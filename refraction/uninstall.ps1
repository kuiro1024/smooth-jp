#Requires -RunAsAdministrator
# Stops the refraction helper and removes everything install.ps1 put in place. Smooth goes back to blurred glass.
$name = 'SmoothRefraction'
if (Get-Service $name -ErrorAction SilentlyContinue) {
    Stop-Service $name -ErrorAction SilentlyContinue
    & sc.exe delete $name | Out-Null
}
foreach ($d in "$env:ProgramFiles\Smooth Refraction", "$env:ProgramData\SmoothRefraction") {
    for ($i = 0; $i -lt 20 -and (Test-Path -LiteralPath $d); $i++) {
        Remove-Item -LiteralPath $d -Recurse -Force -ErrorAction SilentlyContinue
        if (Test-Path -LiteralPath $d) { Start-Sleep -Milliseconds 250 }
    }
    if (Test-Path -LiteralPath $d) { "Still in use, delete it after a restart: $d" }
}
Remove-Item -LiteralPath 'HKLM:\SOFTWARE\SmoothRefraction' -Recurse -Force -ErrorAction SilentlyContinue
Remove-ItemProperty 'HKLM:\SOFTWARE\Microsoft\Windows\DWM' -Name SmoothMacButtons -ErrorAction SilentlyContinue
'Removed.'
