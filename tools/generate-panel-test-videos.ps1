[CmdletBinding()]
param(
    [string]$FFmpegPath='D:\Embedded\tools\mjpeg转换工具3.0\ffmpeg.exe',
    [string]$FFprobePath='D:\Embedded\tools\mjpeg转换工具3.0\ffprobe.exe',
    [string]$OutputDirectory='',
    [string]$SdDrive=''
)
[Console]::OutputEncoding=[System.Text.Encoding]::UTF8
$OutputEncoding=[System.Text.Encoding]::UTF8
$ErrorActionPreference='Stop'
if (!$OutputDirectory) { $OutputDirectory=Join-Path $PSScriptRoot '..\.cache\mjpeg-videos' }
$OutputDirectory=[IO.Path]::GetFullPath($OutputDirectory)
New-Item -ItemType Directory -Path $OutputDirectory -Force | Out-Null
$panels=@(
    @{Model='st7701_2_1in';Size='480x480'}, @{Model='gx610_12in_notouch';Size='140x1920'},
    @{Model='jd9365_10_1in';Size='800x1280'}, @{Model='st7703_4in_round';Size='720x720'},
    @{Model='jd9365_5in';Size='720x1280'}, @{Model='fl7707n_9_2in';Size='462x1920'},
    @{Model='jd9365tn_9_3in';Size='600x1600'}, @{Model='jd9366tc_10_25in';Size='720x1920'},
    @{Model='st7701s_4_58in';Size='320x960'}, @{Model='fl7707_6_9in';Size='280x1424'}
)
if (!(Test-Path -LiteralPath $FFmpegPath) -or !(Test-Path -LiteralPath $FFprobePath)) { throw '找不到 FFmpeg/FFprobe。' }
if ($SdDrive) {
    $SdDrive=$SdDrive.TrimEnd('\')
    $disk=Get-CimInstance Win32_LogicalDisk | Where-Object {$_.DeviceID -eq $SdDrive -and $_.DriveType -eq 2 -and $_.FileSystem}
    if (!$disk) { throw '目标必须是已挂载且有文件系统的可移动 SD 卡。' }
    New-Item -ItemType Directory -Path ($SdDrive+'\videos') -Force | Out-Null
}
$results=@()
foreach($panel in $panels) {
    $name="testsrc2_$($panel.Size)_30fps_10s.avi"
    $path=Join-Path $OutputDirectory $name
    # MJPEG 使用完整 JPEG 帧与 YUV420 采样，保留 testsrc2 原生图案、时间和帧号。
    & $FFmpegPath -hide_banner -loglevel error -y -f lavfi -i "testsrc2=size=$($panel.Size):rate=30:duration=10" -frames:v 300 -an -c:v mjpeg -threads 1 -q:v 3 -pix_fmt yuvj420p -f avi $path
    if ($LASTEXITCODE -ne 0) { throw "生成失败：$path" }
    $json=(& $FFprobePath -v error -count_frames -show_streams -show_format -of json $path) -join "`n"
    if ($LASTEXITCODE -ne 0) { throw "解码核对失败：$path" }
    $info=$json|ConvertFrom-Json
    $video=@($info.streams|Where-Object codec_type -eq 'video')
    $audio=@($info.streams|Where-Object codec_type -eq 'audio')
    if ($video.Count -ne 1 -or $audio.Count -ne 0 -or "$($video[0].width)x$($video[0].height)" -ne $panel.Size -or
        $video[0].codec_name -ne 'mjpeg' -or $video[0].pix_fmt -ne 'yuvj420p' -or $video[0].r_frame_rate -ne '30/1' -or
        $video[0].avg_frame_rate -ne '30/1' -or $video[0].nb_read_frames -ne '300' -or
        [Math]::Abs([double]::Parse($info.format.duration,[Globalization.CultureInfo]::InvariantCulture)-10) -gt 0.001) { throw "视频参数不满足要求：$path" }
    $hash=(Get-FileHash -LiteralPath $path -Algorithm SHA256).Hash
    $destination=''
    if ($SdDrive) {
        $destination=Join-Path ($SdDrive+'\videos') $name
        Copy-Item -LiteralPath $path -Destination $destination -Force
        if ((Get-FileHash -LiteralPath $destination -Algorithm SHA256).Hash -ne $hash) { throw "SD 卡复制校验失败：$destination" }
    }
    $results += [pscustomobject]@{型号=$panel.Model;分辨率=$panel.Size;帧率='30 FPS';时长='10 秒';帧数=300;编码='MJPEG';像素格式='YUVJ420P';音轨=0;SHA256=$hash;视频=$path;SD卡=$destination}
    Write-Host "已核对 MJPEG：$($panel.Size)，30 FPS / 10 秒 / 300 帧，SD 卡=$destination"
}
[IO.File]::WriteAllText((Join-Path $OutputDirectory '视频核对报告.json'),($results|ConvertTo-Json -Depth 4),[Text.UTF8Encoding]::new($false))
if ($SdDrive) { Copy-Item -LiteralPath (Join-Path $OutputDirectory '视频核对报告.json') -Destination ($SdDrive+'\videos\视频核对报告.json') -Force }
