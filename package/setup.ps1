# Smooth と屈折の部品をまとめて入れる、または消す。
#   -NoRefraction  屈折の部品を入れない（ガラスはアクリル表示になる）
#   -Check         何も変えず、これから行うことだけを表示する
#   -Remove        両方を消す
param([switch]$NoRefraction, [switch]$Check, [switch]$Remove)
$ErrorActionPreference = 'Stop'
$here = $PSScriptRoot
$exe = Join-Path $here 'smooth.exe'
$home_ = Join-Path $env:LOCALAPPDATA 'Programs\Smooth\smooth.exe'
$config = Join-Path $env:LOCALAPPDATA 'Smooth\config.toml'
$helper = Join-Path $here 'refraction\setup.ps1'
$service = 'SmoothRefraction'
$build = [Environment]::OSVersion.Version.Build

function Step($text, $do) {
    if ($Check) { Write-Host "[確認のみ] $text" } else { Write-Host "・$text"; & $do }
}
# -Wait would also wait for Smooth itself, which the installer starts and which stays.
function Start-Program($file, $arg) {
    $p = Start-Process $file $arg -PassThru
    $null = $p.Handle
    $p.WaitForExit()
    return $p
}
function Start-Elevated($more) {
    $a = "-NoProfile -ExecutionPolicy Bypass -File `"$helper`" $more"
    try { return (Start-Process powershell -Verb RunAs -Wait -PassThru -ArgumentList $a).ExitCode -eq 0 }
    catch { return $false }
}

if ($Remove) {
    if (Get-Service $service -ErrorAction SilentlyContinue) {
        Step '屈折の部品を消します（管理者の確認が出ます）' {
            if (-not (Start-Elevated '-Remove')) { throw '屈折の部品を消せませんでした。もう一度実行してください。' }
        }
    }
    if (Test-Path -LiteralPath $home_) {
        Step 'Smooth 本体を消します（確認の画面が出ます）' { Start-Program $home_ '--uninstall' | Out-Null }
    }
    Write-Host '終わりました。'
    return
}

foreach ($f in $exe, $helper, (Join-Path $here 'refraction\bin\OpenGlass.dll'), (Join-Path $here 'refraction\bin\OpenGlassHost.exe')) {
    if (-not (Test-Path -LiteralPath $f)) { Write-Host "ファイルが足りません: $f"; Write-Host 'zipをすべて展開してから実行してください。'; return }
}
if (-not [Environment]::Is64BitOperatingSystem -or $env:PROCESSOR_ARCHITECTURE -eq 'ARM64') { Write-Host '64ビット（x64）のWindows専用です。'; return }
if ($build -lt 22000) { Write-Host "Windows 11 専用です（このPCのビルド: $build）。"; return }
if (Get-Item -LiteralPath $exe -Stream Zone.Identifier -ErrorAction SilentlyContinue) {
    Write-Host 'ダウンロードしたファイルとして保護されています。'
    Write-Host '渡してくれた人を信用できる場合だけ、zipを右クリック → プロパティ → 「許可する」にチェックを入れ、展開し直してください。'
    return
}

# 屈折の部品は Windows の描画 (DWM) の中で動くので、作りの違う版には入れない。
$bend = -not $NoRefraction
if ($bend -and ($build -lt 26100 -or $build -ge 28000)) {
    Write-Host "このPCのビルド ($build) では屈折を使えないため、アクリル表示で入れます。"
    $bend = $false
}
if ($bend -and (Get-Service OpenGlassHost -ErrorAction SilentlyContinue)) {
    Write-Host 'OpenGlass / OpenFluidGlass が入っているため、屈折の部品は入れません。'
    $bend = $false
}

if (Test-Path -LiteralPath $config) { Write-Host '・今の設定をそのまま使います' }
else {
    Step '最初の設定を置きます' {
        New-Item -ItemType Directory -Force (Split-Path $config) | Out-Null
        Copy-Item -LiteralPath (Join-Path $here 'config.toml') $config
    }
}
Step 'Smooth 本体を入れて起動します' {
    $p = Start-Program $exe '--install'
    if ($p.ExitCode -or -not (Test-Path -LiteralPath $home_) -or (Get-FileHash -LiteralPath $home_).Hash -ne (Get-FileHash -LiteralPath $exe).Hash) { throw 'Smooth 本体を入れられませんでした。' }
}
if (Test-Path -LiteralPath (Join-Path ([Environment]::GetFolderPath('Startup')) 'Smooth.lnk')) { Write-Host '・自動起動は登録済みです' }
else {
    Step 'サインイン時に自動で起動するようにします' {
        Set-ItemProperty 'HKCU:\Software\Microsoft\Windows\CurrentVersion\Run' -Name Smooth -Value "`"$home_`""
    }
}
if ($bend) {
    Step '屈折の部品を入れます（管理者の確認が出ます）' {
        if ((Start-Elevated '') -and (Get-Service $service -ErrorAction SilentlyContinue).Status -eq 'Running') { Write-Host '  屈折の部品が動き始めました。' }
        else { Write-Host '  屈折の部品は入りませんでした。ガラスはアクリル表示になります。' }
    }
}
Write-Host '終わりました。'
