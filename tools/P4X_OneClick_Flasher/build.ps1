[CmdletBinding()]
param(
    # 独立版 esptool.exe，客户电脑不需要安装 Python。默认放在 third_party（不入库），
    # 从 https://github.com/espressif/esptool/releases 下载 windows-amd64 包解压得到
    [string]$EsptoolPath = '',
    [ValidatePattern('^[A-Za-z0-9_-]+$')]
    [string]$OutputName = 'P4X_AIBox_OneClick_Flasher'
)
# PowerShell 5.1 在参数默认值里拿不到 $PSScriptRoot，只能在脚本体内补默认路径
if (-not $EsptoolPath) { $EsptoolPath = Join-Path $PSScriptRoot 'third_party\esptool\esptool.exe' }

# ESP32-P4 v3.2（ECO7）ROM 再次进入下载模式时会重复执行 Flash 上电流程导致写入断流，
# esptool v5.3.0 起才在连接阶段规避（v5.1.0 实测必现 Serial data stream stopped）。
$minimumEsptoolVersion = [version]'5.3.0'

$ErrorActionPreference = 'Stop'
[Console]::OutputEncoding = [System.Text.Encoding]::UTF8
$OutputEncoding = [System.Text.Encoding]::UTF8

$projectRoot = $PSScriptRoot
$repoRoot = (Resolve-Path (Join-Path $projectRoot '..\..')).Path
$buildRoot = Join-Path $repoRoot 'build'
$distRoot = Join-Path $projectRoot 'dist'
$packageName = $OutputName
$packageRoot = Join-Path $distRoot $packageName
$payloadRoot = Join-Path $packageRoot 'payload'
$exeName = 'P4X_AIBox_OneClick_Flasher.exe'
$zipPath = Join-Path $distRoot ($packageName + '.zip')
$publishRoot = Join-Path $projectRoot ('.publish_' + $packageName)
$utf8WithoutBom = New-Object System.Text.UTF8Encoding($false)

# ---------- 1. 检查固件构建产物 ----------
$flasherArgsPath = Join-Path $buildRoot 'flasher_args.json'
if (-not (Test-Path -LiteralPath $flasherArgsPath)) {
    throw "缺少 $flasherArgsPath，请先在工程根目录执行 idf.py build"
}
$flasherArgs = Get-Content -Raw -Encoding UTF8 -LiteralPath $flasherArgsPath | ConvertFrom-Json
$settings = $flasherArgs.flash_settings
$chip = $flasherArgs.extra_esptool_args.chip

if (-not (Test-Path -LiteralPath $EsptoolPath)) {
    throw "找不到 esptool.exe：$EsptoolPath。用 -EsptoolPath 指定支持 ESP32-P4 的独立版 esptool"
}
& $EsptoolPath --chip $chip version *> $null
if ($LASTEXITCODE -ne 0) {
    throw "esptool.exe 不支持 $chip：$EsptoolPath"
}
$esptoolVersion = ((& $EsptoolPath version 2>&1 | Select-Object -Last 1) | Out-String).Trim()
if (-not ($esptoolVersion -match '^(\d+\.\d+\.\d+)') -or [version]$Matches[1] -lt $minimumEsptoolVersion) {
    throw "esptool $esptoolVersion 过旧，ESP32-P4 v3.2 需要 v$minimumEsptoolVersion 及以上：$EsptoolPath"
}

# ---------- 2. 清理旧输出 ----------
if (-not $distRoot.StartsWith($projectRoot, [System.StringComparison]::OrdinalIgnoreCase)) {
    throw '拒绝清理项目目录之外的输出路径。'
}
foreach ($path in @($packageRoot, $zipPath, $publishRoot)) {
    if (Test-Path -LiteralPath $path) { Remove-Item -LiteralPath $path -Recurse -Force }
}
New-Item -ItemType Directory -Path $payloadRoot -Force | Out-Null

# ---------- 3. 复制固件分段 ----------
$segments = New-Object System.Collections.Generic.List[object]
foreach ($property in $flasherArgs.flash_files.PSObject.Properties) {
    $offset = [Convert]::ToUInt32($property.Name, 16)
    $source = Join-Path $buildRoot $property.Value
    if (-not (Test-Path -LiteralPath $source)) { throw "缺少烧录文件：$source" }
    $fileName = Split-Path $property.Value -Leaf
    Copy-Item -LiteralPath $source -Destination (Join-Path $payloadRoot $fileName) -Force
    $segments.Add([pscustomobject]@{ Offset = $offset; File = $fileName })
}

# NVS 与 PHY 校准区写成全 0xFF，效果等同擦除：清掉旧板上的 WiFi 配置和 C5 已烧录标记，
# 保证返修板和新板第一次上电行为一致（P4 会经 SDIO 重新校验并烧录 C5 固件）。
$partitionBytes = [System.IO.File]::ReadAllBytes((Join-Path $buildRoot 'partition_table\partition-table.bin'))
for ($i = 0; $i + 32 -le $partitionBytes.Length; $i += 32) {
    if ($partitionBytes[$i] -ne 0xAA -or $partitionBytes[$i + 1] -ne 0x50) { break }
    $type = $partitionBytes[$i + 2]
    $subType = $partitionBytes[$i + 3]
    $offset = [BitConverter]::ToUInt32($partitionBytes, $i + 4)
    $size = [BitConverter]::ToUInt32($partitionBytes, $i + 8)
    $label = [System.Text.Encoding]::ASCII.GetString($partitionBytes, $i + 12, 16).TrimEnd([char]0)
    if ($type -eq 1 -and ($subType -eq 1 -or $subType -eq 2)) {
        $fileName = "blank_$label.bin"
        $blank = New-Object byte[] $size
        for ($k = 0; $k -lt $size; $k++) { $blank[$k] = 0xFF }
        [System.IO.File]::WriteAllBytes((Join-Path $payloadRoot $fileName), $blank)
        $segments.Add([pscustomobject]@{ Offset = $offset; File = $fileName })
    }
}
$segments = $segments | Sort-Object Offset

Copy-Item -LiteralPath $EsptoolPath -Destination (Join-Path $payloadRoot 'esptool.exe') -Force

# ---------- 4. 生成烧录布局 ----------
# v5.4.0 的 stub 在 P4 v3.2 上实测正常，默认压缩传输。经 USB-Serial-JTAG 烧录时
# 波特率是虚拟参数，实际速度受 USB 全速通道限制；2M 只对外接 USB 转串口芯片生效。
$layoutLines = @(
    '# 由 build.ps1 根据 build/flasher_args.json 和分区表自动生成',
    "Chip=$chip",
    "FlashMode=$($settings.flash_mode)",
    "FlashFreq=$($settings.flash_freq)",
    "FlashSize=$($settings.flash_size)",
    'Baud=2000000',
    'GlobalArgs=',
    'WriteArgs='
)
foreach ($segment in $segments) {
    $layoutLines += ('Segment=0x{0:X},{1}' -f $segment.Offset, $segment.File)
}
[System.IO.File]::WriteAllLines((Join-Path $payloadRoot 'flash_layout.ini'), $layoutLines, $utf8WithoutBom)

$hashLines = foreach ($file in (Get-ChildItem -LiteralPath $payloadRoot -File | Sort-Object Name)) {
    "$((Get-FileHash -Algorithm SHA256 -LiteralPath $file.FullName).Hash) *$($file.Name)"
}
[System.IO.File]::WriteAllLines((Join-Path $payloadRoot 'payload.sha256'), $hashLines, $utf8WithoutBom)

# ---------- 5. 编译烧录器 ----------
& dotnet publish (Join-Path $projectRoot 'src\P4X.OneClickFlasher.csproj') `
    --configuration Release `
    --runtime win-x64 `
    --self-contained true `
    --output $publishRoot `
    /p:PublishSingleFile=true `
    /p:IncludeNativeLibrariesForSelfExtract=true `
    /p:EnableCompressionInSingleFile=true `
    /p:PublishTrimmed=false
if ($LASTEXITCODE -ne 0) {
    throw "Windows 烧录器编译失败，退出码：$LASTEXITCODE"
}
Copy-Item -LiteralPath (Join-Path $publishRoot $exeName) -Destination (Join-Path $packageRoot $exeName) -Force

# ---------- 6. 固件信息与说明 ----------
$projectDescription = Get-Content -Raw -Encoding UTF8 -LiteralPath (Join-Path $buildRoot 'project_description.json') | ConvertFrom-Json
$idfVersion = '未知'
$sdkconfigHead = Get-Content -LiteralPath (Join-Path $repoRoot 'sdkconfig') -TotalCount 5 | Out-String
if ($sdkconfigHead -match 'ESP-IDF\)\s+(\S+)\s+Project Configuration') { $idfVersion = $Matches[1] }
$infoLines = @(
    "Target=ESP32-P4X AIBox ($($projectDescription.project_name))",
    "Version=$($projectDescription.project_version)",
    "IdfVersion=$idfVersion",
    "BuildTime=$(Get-Date -Format 'yyyy-MM-dd HH:mm')",
    "Esptool=$esptoolVersion"
)
[System.IO.File]::WriteAllLines((Join-Path $packageRoot 'firmware-info.ini'), $infoLines, $utf8WithoutBom)
Copy-Item -LiteralPath (Join-Path $projectRoot 'UserGuide.txt') -Destination (Join-Path $packageRoot 'UserGuide.txt') -Force

# ---------- 7. 压缩交付包 ----------
$zipCreated = $false
foreach ($attempt in 1..3) {
    try {
        Compress-Archive -LiteralPath $packageRoot -DestinationPath $zipPath -CompressionLevel Optimal -ErrorAction Stop
        $zipCreated = $true
        break
    }
    catch {
        if (Test-Path -LiteralPath $zipPath) { Remove-Item -LiteralPath $zipPath -Force }
        if ($attempt -eq 3) { throw }
        Start-Sleep -Seconds 1
    }
}
if (-not $zipCreated -or (Get-Item -LiteralPath $zipPath).Length -le 0) {
    throw '交付 ZIP 未正确生成。'
}
Remove-Item -LiteralPath $publishRoot -Recurse -Force

& (Join-Path $projectRoot 'cleanup-old-packages.ps1') -LatestName $packageName

Write-Host "烧录器目录：$packageRoot"
Write-Host "交付压缩包：$zipPath"
Write-Host "固件版本：$($projectDescription.project_version)  ESP-IDF $idfVersion  esptool $esptoolVersion"
Write-Host '烧录分段：'
foreach ($segment in $segments) { Write-Host ('  0x{0:X6}  {1}' -f $segment.Offset, $segment.File) }
