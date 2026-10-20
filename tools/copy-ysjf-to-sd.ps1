[CmdletBinding()]
param([string]$SdDrive='G:',[string]$SourceDirectory='')
[Console]::OutputEncoding=[System.Text.Encoding]::UTF8
$OutputEncoding=[System.Text.Encoding]::UTF8
$ErrorActionPreference='Stop'
if (!$SourceDirectory) { $SourceDirectory=Join-Path $PSScriptRoot '..\.cache\ysjf' }
$SourceDirectory=[IO.Path]::GetFullPath($SourceDirectory)
$SdDrive=$SdDrive.TrimEnd('\')
$disk=Get-CimInstance Win32_LogicalDisk | Where-Object {$_.DeviceID -eq $SdDrive -and $_.DriveType -eq 2 -and $_.FileSystem}
if (!$disk) { throw '目标必须是已挂载且有文件系统的可移动 SD 卡' }
$target=[IO.Path]::GetFullPath($SdDrive+'\videos')
New-Item -ItemType Directory -Path $target -Force | Out-Null
$manifest=Get-Content -Encoding UTF8 (Join-Path $SourceDirectory 'ysjf_manifest.json')|ConvertFrom-Json
$panels=(Import-PowerShellDataFile -LiteralPath (Join-Path $PSScriptRoot 'panel-videos.psd1')).Panels
$expectedNames=@($panels | ForEach-Object { "ysjf_$($_.Size)_30fps.avi" })
$actualNames=@($manifest | ForEach-Object { $_.文件 })
if ($actualNames.Count -ne $expectedNames.Count -or
    @(Compare-Object $expectedNames $actualNames).Count -ne 0) {
    throw "核对报告必须完整覆盖清单中的 $($panels.Count) 种分辨率，请重新生成素材"
}
$needed=($manifest|Measure-Object -Property 字节 -Sum).Sum
if ($disk.FreeSpace -lt $needed+1MB) { throw 'SD 卡剩余空间不足' }
$names=@()
foreach($entry in $manifest) {
    if ($entry.文件 -notmatch '^ysjf_[0-9]+x[0-9]+_30fps\.avi$') { throw '报告中的视频文件名无效' }
    $path=Join-Path $SourceDirectory $entry.文件
    if ((Get-FileHash -LiteralPath $path -Algorithm SHA256).Hash -ne $entry.SHA256) { throw "源视频摘要不一致：$path" }
    $names+=$entry.文件
}
$names+=@('ysjf_source.txt','ysjf_manifest.json')
foreach($name in $names) {
    $source=Join-Path $SourceDirectory $name
    $destination=Join-Path $target $name
    $temporary=$destination+'.part'
    Copy-Item -LiteralPath $source -Destination $temporary -Force
    if ((Get-FileHash -LiteralPath $temporary -Algorithm SHA256).Hash -ne (Get-FileHash -LiteralPath $source -Algorithm SHA256).Hash) { throw "SD 卡读回校验失败：$name" }
    Move-Item -LiteralPath $temporary -Destination $destination -Force
    Write-Host "SD 卡 SHA256 校验通过：$name"
}
# 全部新文件读回通过后，仅删除本工程缓存能够确认内容一致的旧素材。
$old=@()
foreach($entry in $manifest) {
    $old+=Join-Path $PSScriptRoot "..\.cache\mjpeg-videos\testsrc2_$($entry.分辨率)_30fps_10s.avi"
}
$old+=@((Join-Path $PSScriptRoot '..\.cache\anime\anime_320x960_30fps.avi'),(Join-Path $PSScriptRoot '..\.cache\anime\anime_source.txt'),(Join-Path $PSScriptRoot '..\.cache\mjpeg-videos\视频核对报告.json'))
foreach($source in $old) {
    $destination=Join-Path $target ([IO.Path]::GetFileName($source))
    if ((Test-Path -LiteralPath $source) -and (Test-Path -LiteralPath $destination)) {
        if ((Get-FileHash -LiteralPath $source -Algorithm SHA256).Hash -eq (Get-FileHash -LiteralPath $destination -Algorithm SHA256).Hash) {
            Remove-Item -LiteralPath $destination
            Write-Host "已清理旧素材：$([IO.Path]::GetFileName($source))"
        } else { Write-Host "旧文件内容已变更，保留：$destination" }
    }
}
Write-Host "完成：$($panels.Count) 个视频及来源、核对报告已写入 $target 根目录"
