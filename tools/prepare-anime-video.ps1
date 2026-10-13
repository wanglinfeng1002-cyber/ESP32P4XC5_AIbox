[CmdletBinding()]
param(
    [string]$FFmpegPath='D:\Embedded\tools\mjpeg转换工具3.0\ffmpeg.exe',
    [string]$FFprobePath='D:\Embedded\tools\mjpeg转换工具3.0\ffprobe.exe',
    [string]$OutputDirectory=''
)
[Console]::OutputEncoding=[System.Text.Encoding]::UTF8
$OutputEncoding=[System.Text.Encoding]::UTF8
$ErrorActionPreference='Stop'
if(!$OutputDirectory){$OutputDirectory=Join-Path $PSScriptRoot '..\.cache\anime'}
$OutputDirectory=[IO.Path]::GetFullPath($OutputDirectory)
New-Item -ItemType Directory -Path $OutputDirectory -Force | Out-Null
$url='https://dn600307.us.archive.org/0/items/TheBeautifulQueenMaryaMorevnaDemo/demo-20121110-final-1920x1080.avi'
$source=Join-Path $OutputDirectory 'Morevna_HD_clip.mp4'
$target=Join-Path $OutputDirectory 'anime_320x960_30fps.avi'
# 按 HTTP 范围请求只提取 73～93 秒高清片段，避免下载整部 319 MB 原片。
if(!(Test-Path -LiteralPath $source)){
    & $FFmpegPath -nostdin -hide_banner -y -rw_timeout 30000000 -ss 73 -i $url -t 20 -an -c:v copy $source
    if($LASTEXITCODE -ne 0){throw '高清片段下载失败。'}
}
# 原片为横向 1920×1080，随镜头人物位置移动裁切，保持比例并适配纵向长条屏。
& $FFmpegPath -nostdin -hide_banner -loglevel error -y -i $source -t 20 -vf "setpts=PTS-STARTPTS,crop=ih/3:ih:x='iw*(0.25+0.28125*clip((t-5)/3,0,1)-0.25*clip((t-15)/2,0,1))':y=0,scale=320:960:flags=lanczos:out_color_matrix=bt601,fps=30,tpad=stop_mode=clone:stop_duration=1" -frames:v 600 -an -c:v mjpeg -threads 1 -q:v 3 -pix_fmt yuvj420p -f avi $target
if($LASTEXITCODE -ne 0){throw 'MJPEG 转换失败。'}
$probe=(& $FFprobePath -v error -count_frames -show_streams -show_format -of json $target)-join "`n"
if($LASTEXITCODE -ne 0){throw '素材解码核对失败。'}
$info=$probe|ConvertFrom-Json
$v=@($info.streams|Where-Object codec_type -eq 'video')
if($v.Count -ne 1 -or @($info.streams|Where-Object codec_type -eq 'audio').Count -ne 0 -or
    $v[0].width -ne 320 -or $v[0].height -ne 960 -or $v[0].codec_name -ne 'mjpeg' -or
    $v[0].pix_fmt -ne 'yuvj420p' -or $v[0].nb_read_frames -ne '600' -or $v[0].r_frame_rate -ne '30/1' -or
    [Math]::Abs([double]::Parse($info.format.duration,[Globalization.CultureInfo]::InvariantCulture)-20) -gt 0.001){throw '生成素材参数不符合要求。'}
$info|Add-Member -NotePropertyName SHA256 -NotePropertyValue (Get-FileHash -LiteralPath $target -Algorithm SHA256).Hash
[IO.File]::WriteAllText((Join-Path $OutputDirectory '视频核对报告.json'),($info|ConvertTo-Json -Depth 8),[Text.UTF8Encoding]::new($false))
$credits=@'
二次元视频素材来源说明
作品：Morevna Demo（2012）
作者与制作：Morevna Project；导演 Konstantin Dmitriev
官方页面：https://morevnaproject.org/anime/demo/
官方高清下载：https://archive.org/download/TheBeautifulQueenMaryaMorevnaDemo/demo-20121110-final-1920x1080.avi
视觉素材许可：Creative Commons Attribution 3.0
许可链接：https://creativecommons.org/licenses/by/3.0/
改编：选取原片 73～93 秒，随镜头移动等比裁切，转换为 320×960、30 FPS、20 秒、600 帧 MJPEG AVI。移除音乐和所有音轨。
'@
[IO.File]::WriteAllText((Join-Path $OutputDirectory 'anime_source.txt'),$credits,[Text.UTF8Encoding]::new($false))
Write-Host "二次元素材已核对：$target，320×960 / 30 FPS / 20 秒 / 600 帧"
