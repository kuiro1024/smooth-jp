# Smoothの通知を試すスクリプト（Windows PowerShell 5.1用）
param(
    [string]$Title = 'テスト通知',
    [string]$Text = 'ガラスの見た目の確認',
    [int]$Count = 1,        # 出す回数
    [int]$Every = 7,        # 何秒おきに出すか
    [switch]$NoButtons      # ボタンなしにする
)
[void][Windows.UI.Notifications.ToastNotificationManager, Windows.UI.Notifications, ContentType = WindowsRuntime]
[void][Windows.Data.Xml.Dom.XmlDocument, Windows.Data.Xml.Dom, ContentType = WindowsRuntime]
$app = '{1AC14E77-02E7-4E5D-B744-2EB1AE5198B7}\WindowsPowerShell\v1.0\powershell.exe'
$esc = { param($s) [Security.SecurityElement]::Escape($s) }
$buttons = if ($NoButtons) { '' } else {
    '<actions><action content="Googleを開く" activationType="protocol" arguments="https://www.google.com"/><action content="閉じる" activationType="system" arguments="dismiss"/></actions>'
}
for ($i = 1; $i -le $Count; $i++) {
    $xml = New-Object Windows.Data.Xml.Dom.XmlDocument
    $xml.LoadXml("<toast><visual><binding template=`"ToastGeneric`"><text>$(& $esc $Title)</text><text>$(& $esc $Text)</text></binding></visual>$buttons<audio silent=`"true`"/></toast>")
    $toast = New-Object Windows.UI.Notifications.ToastNotification $xml
    $toast.ExpirationTime = [DateTimeOffset]::Now.AddMinutes(1)   # 1分で一覧から消える
    [Windows.UI.Notifications.ToastNotificationManager]::CreateToastNotifier($app).Show($toast)
    if ($i -lt $Count) { Start-Sleep -Seconds $Every }
}
