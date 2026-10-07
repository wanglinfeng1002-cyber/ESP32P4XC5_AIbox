[CmdletBinding()]
param(
    [Parameter(Mandatory = $true)]
    [ValidatePattern('^[A-Za-z0-9_-]+$')]
    [string]$LatestName
)

[Console]::OutputEncoding = [System.Text.Encoding]::UTF8
$OutputEncoding = [System.Text.Encoding]::UTF8
$ErrorActionPreference = 'Stop'
$distPath = [System.IO.Path]::GetFullPath((Join-Path $PSScriptRoot 'dist')).TrimEnd('\')
$latestPath = Join-Path $distPath $LatestName
$exeName = 'P4X_AIBox_OneClick_Flasher.exe'
$latestExe = Join-Path $latestPath $exeName
$latestZip = $latestPath + '.zip'
if (-not (Test-Path -LiteralPath $latestExe) -or -not (Test-Path -LiteralPath $latestZip)) {
    throw '新版程序和交付压缩包必须同时存在，拒绝清理旧版。'
}
$latestVersion = [version](Get-Item -LiteralPath $latestExe).VersionInfo.FileVersion
if ((Get-Item -LiteralPath $latestZip).Length -le 0) { throw '新版压缩包为空，拒绝清理旧版。' }
$prefix = 'P4X_AIBox_OneClick_Flasher'
$targets = New-Object System.Collections.Generic.List[string]
foreach ($directory in Get-ChildItem -LiteralPath $distPath -Directory) {
    if ($directory.Name -eq $LatestName -or -not $directory.Name.StartsWith($prefix, [StringComparison]::OrdinalIgnoreCase)) { continue }
    $oldExe = Join-Path $directory.FullName $exeName
    if (-not (Test-Path -LiteralPath $oldExe)) { continue }
    $oldVersion = $null
    if (-not [version]::TryParse((Get-Item -LiteralPath $oldExe).VersionInfo.FileVersion, [ref]$oldVersion)) { continue }
    if ($oldVersion -ge $latestVersion) { continue }
    $targets.Add($directory.FullName)
    if (Test-Path -LiteralPath ($directory.FullName + '.zip')) { $targets.Add($directory.FullName + '.zip') }
}
foreach ($archive in Get-ChildItem -LiteralPath $distPath -File -Filter ($prefix + '*.zip')) {
    if ($archive.FullName -eq $latestZip -or $targets.Contains($archive.FullName)) { continue }
    if ($archive.BaseName -match '(\d+)[_.](\d+)[_.](\d+)$') {
        $archiveVersion = [version]($Matches[1] + '.' + $Matches[2] + '.' + $Matches[3])
        if ($archiveVersion -lt $latestVersion) { $targets.Add($archive.FullName) }
    }
}

# 所有删除目标必须是 dist 的直接子项；不清理链接，也不删除仍在运行的旧版。
foreach ($target in $targets) {
    $resolved = [System.IO.Path]::GetFullPath((Resolve-Path -LiteralPath $target).Path)
    if ([System.IO.Path]::GetDirectoryName($resolved) -ne $distPath -or $resolved -eq $latestPath -or $resolved -eq $latestZip) {
        throw ('删除目标超出旧版交付目录：' + $resolved)
    }
    $item = Get-Item -LiteralPath $resolved
    if (($item.Attributes -band [System.IO.FileAttributes]::ReparsePoint) -ne 0) { throw ('拒绝清理链接：' + $resolved) }
    if ($item.PSIsContainer) {
        $running = Get-Process -ErrorAction SilentlyContinue | Where-Object {
            $_.Path -and $_.Path.StartsWith($resolved + '\', [StringComparison]::OrdinalIgnoreCase)
        }
        if ($running) { throw ('旧版仍在运行，请先关闭：' + $resolved) }
    }
}
foreach ($target in $targets) {
    Remove-Item -LiteralPath $target -Recurse -Force
    Write-Host ('已删除旧版：' + [System.IO.Path]::GetFileName($target))
}
Write-Host ('保留新版：' + $LatestName + '（' + $latestVersion + '）')
