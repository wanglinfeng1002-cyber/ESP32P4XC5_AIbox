[Console]::OutputEncoding = [System.Text.Encoding]::UTF8
$OutputEncoding = [System.Text.Encoding]::UTF8
$ErrorActionPreference = "SilentlyContinue"

# 显式加上 npm 全局 bin, hidden 窗口的 PATH 不一定继承
$env:PATH = "$env:APPDATA\npm;" + $env:PATH

$LogPath = "$env:USERPROFILE\.codex_pet_host\logs\monitor.log"
$HostLogPath = "$env:USERPROFILE\.codex_pet_host\logs\host.log"
$SessionsRoot = "$env:USERPROFILE\.codex\sessions"
$Pm2Cmd = "$env:APPDATA\npm\pm2.cmd"

"# 后台监测启动: $(Get-Date -Format 'yyyy-MM-dd HH:mm:ss')" | Out-File -FilePath $LogPath -Encoding UTF8 -Append

while ($true) {
    $ts = Get-Date -Format "HH:mm:ss"
    $line = "[$ts] "

    # 1. exe 进程资源
    $exe = Get-Process -Name CodexPetHost -ErrorAction SilentlyContinue | Select-Object -First 1
    if ($exe) {
        $wsMB = [math]::Round($exe.WorkingSet64 / 1MB, 1)
        $cpuS = [math]::Round($exe.TotalProcessorTime.TotalSeconds, 1)
        $line += "exe pid=$($exe.Id) ws=${wsMB}MB cpu_total=${cpuS}s threads=$($exe.Threads.Count) handles=$($exe.HandleCount) "
    } else {
        $line += "exe=GONE "
    }

    # 2. PM2 状态(简短查询)
    $pm2json = & $Pm2Cmd jlist 2>$null
    if ($pm2json) {
        try {
            $pm2 = $pm2json | ConvertFrom-Json | Where-Object { $_.name -eq "CodexPetHost" }
            if ($pm2) {
                $rs = $pm2.pm2_env.restart_time
                $st = $pm2.pm2_env.status
                $line += "pm2=$st restarts=$rs "
            } else {
                $line += "pm2=NOAPP "
            }
        } catch {
            $line += "pm2=PARSE_ERR "
        }
    } else {
        $line += "pm2=CMD_FAIL "
    }

    # 3. codex session 最新文件 mtime + 大小(看 codex 是否有写入)
    $latest = Get-ChildItem -Path $SessionsRoot -Filter "rollout-*.jsonl" -Recurse -ErrorAction SilentlyContinue |
        Sort-Object LastWriteTime -Descending | Select-Object -First 1
    if ($latest) {
        $age = [math]::Round(((Get-Date) - $latest.LastWriteTime).TotalSeconds, 0)
        $sizeKB = [math]::Round($latest.Length / 1KB, 0)
        $line += "session=${sizeKB}KB age=${age}s "
    } else {
        $line += "session=NONE "
    }

    # 4. host.log 行数
    if (Test-Path $HostLogPath) {
        $lines = (Get-Content $HostLogPath -Encoding UTF8 -ErrorAction SilentlyContinue | Measure-Object -Line).Lines
        $line += "host_log_lines=$lines"
    }

    $line | Out-File -FilePath $LogPath -Encoding UTF8 -Append
    Start-Sleep -Seconds 15
}
