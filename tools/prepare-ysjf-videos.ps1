[CmdletBinding()]
param(
    [string]$FFmpegPath='D:\Embedded\tools\mjpeg转换工具3.0\ffmpeg.exe',
    [string]$FFprobePath='D:\Embedded\tools\mjpeg转换工具3.0\ffprobe.exe',
    [string]$OutputDirectory=''
)
[Console]::OutputEncoding=[System.Text.Encoding]::UTF8
$OutputEncoding=[System.Text.Encoding]::UTF8
$ErrorActionPreference='Stop'
if (!$OutputDirectory) { $OutputDirectory=Join-Path $PSScriptRoot '..\.cache\ysjf' }
$OutputDirectory=[IO.Path]::GetFullPath($OutputDirectory)
New-Item -ItemType Directory -Path $OutputDirectory -Force | Out-Null
$sourceUrl='https://public.ysjf.com/mediastorm/banner/5294c11cb3ed6be81d6f855f42b0bfb8.webm'
$source=Join-Path $OutputDirectory 'banner.webm'
if (!(Test-Path -LiteralPath $source)) { Invoke-WebRequest $sourceUrl -UseBasicParsing -OutFile $source -TimeoutSec 120 }
$sourceJson=(& $FFprobePath -v error -count_frames -select_streams v:0 -show_streams -of json $source) -join "`n"
if ($LASTEXITCODE -ne 0) { throw '原视频解码失败' }
$original=($sourceJson|ConvertFrom-Json).streams[0]
$frames=[int]$original.nb_read_frames
if ($original.r_frame_rate -ne '30/1' -or $frames -lt 300) { throw '原视频帧率或帧数不符合预期' }
$duration=$frames/30.0
$panels=@(
    @{Model='st7701_2_1in';Size='480x480'}, @{Model='gx610_12in_notouch';Size='140x1920'},
    @{Model='jd9365_10_1in';Size='800x1280'}, @{Model='st7703_4in_round';Size='720x720'},
    @{Model='jd9365_5in';Size='720x1280'}, @{Model='fl7707n_9_2in';Size='462x1920'},
    @{Model='jd9365tn_9_3in';Size='600x1600'}, @{Model='jd9366tc_10_25in';Size='720x1920'},
    @{Model='st7701s_4_58in';Size='320x960'}, @{Model='fl7707_6_9in';Size='280x1424'}
)
$results=@()
foreach($panel in $panels) {
    $w,$h=$panel.Size.Split('x')
    $path=Join-Path $OutputDirectory "ysjf_$($panel.Size)_30fps.avi"
    # 原视频为横向 2:1 构图；等比放大后居中裁切，不将人物和物体拉伸成竖屏。
    $filter="setpts=PTS-STARTPTS,scale=${w}:${h}:force_original_aspect_ratio=increase:flags=lanczos:out_color_matrix=bt601,crop=${w}:${h},setsar=1,fps=30,tpad=stop_mode=clone:stop_duration=1"
    & $FFmpegPath -hide_banner -loglevel error -y -i $source -map 0:v:0 -vf $filter -frames:v $frames -an -c:v mjpeg -threads 1 -q:v 3 -pix_fmt yuvj420p -f avi $path
    if ($LASTEXITCODE -ne 0) { throw "转换失败：$path" }
    $json=(& $FFprobePath -v error -count_frames -show_streams -show_format -of json $path) -join "`n"
    if ($LASTEXITCODE -ne 0) { throw "视频核对失败：$path" }
    $info=$json|ConvertFrom-Json
    $video=@($info.streams|Where-Object codec_type -eq 'video')
    $audio=@($info.streams|Where-Object codec_type -eq 'audio')
    if ($video.Count -ne 1 -or $audio.Count -ne 0 -or "$($video[0].width)x$($video[0].height)" -ne $panel.Size -or
        $video[0].codec_name -ne 'mjpeg' -or $video[0].pix_fmt -ne 'yuvj420p' -or $video[0].avg_frame_rate -ne '30/1' -or
        [int]$video[0].nb_read_frames -ne $frames -or
        [Math]::Abs([double]::Parse($info.format.duration,[Globalization.CultureInfo]::InvariantCulture)-$duration) -gt 0.001) { throw "视频参数错误：$path" }
    $results += [pscustomobject]@{型号=$panel.Model;分辨率=$panel.Size;帧率=30;时长秒=$duration;帧数=$frames;编码='MJPEG';像素格式='YUVJ420P';音轨=0;文件=[IO.Path]::GetFileName($path);字节=(Get-Item -LiteralPath $path).Length;SHA256=(Get-FileHash -LiteralPath $path -Algorithm SHA256).Hash.ToLowerInvariant()}
    Write-Host "已核对：$($panel.Size)，30 FPS，$frames 帧，$([Math]::Round($duration,3)) 秒"
}
[IO.File]::WriteAllText((Join-Path $OutputDirectory 'ysjf_manifest.json'),($results|ConvertTo-Json -Depth 4),[Text.UTF8Encoding]::new($false))
$credits="素材：影视飓风官网首页自动播放横幅视频`n首页：https://www.ysjf.com/index`n原视频：$sourceUrl`n原始分辨率：$($original.width)×$($original.height)`n转换：保留全部 $frames 帧，30 FPS，等比居中裁切，MJPEG AVI，YUVJ420P，无音轨`n来源及权利归原作者所有。`n"
[IO.File]::WriteAllText((Join-Path $OutputDirectory 'ysjf_source.txt'),$credits,[Text.UTF8Encoding]::new($false))
