# -*- coding: utf-8 -*-
"""完整烧录存储桥、USB 上传并校验、恢复播放器、采集实机日志。"""
import argparse
import hashlib
import json
import math
import re
import subprocess
import sys
import time
from pathlib import Path
import serial
from esptool.reset import HardReset
from esptool.bin_image import LoadFirmwareImage

ROOT=Path(__file__).resolve().parents[1]

def file_sha256(path):
    with path.open('rb') as source:
        return hashlib.file_digest(source, 'sha256').hexdigest()


def load_flash_plan(build):
    build = build.resolve()
    args=json.loads((build/'flasher_args.json').read_text(encoding='utf-8'))
    options = args.get('write_flash_args')
    if not isinstance(options, list) or not all(isinstance(item, str) for item in options):
        raise ValueError('烧录选项格式无效：'+str(build))
    if args.get('extra_esptool_args', {}).get('chip') != 'esp32p4':
        raise ValueError('构建目标不是 ESP32-P4：'+str(build))
    files = args.get('flash_files')
    if not isinstance(files, dict) or not files:
        raise ValueError('烧录文件清单为空：'+str(build))
    for offset, name in files.items():
        if int(offset, 0) < 0:
            raise ValueError('烧录地址无效：'+offset)
        path = build/name
        if not path.is_file() or not path.stat().st_size:
            raise ValueError('烧录文件不存在或为空：'+str(path))
    lower, upper = 0, 65535
    for kind in ('bootloader', 'app'):
        item = args[kind]
        if files.get(item['offset']) != item['file']:
            raise ValueError('烧录清单与固件入口不一致：'+str(build))
        image = LoadFirmwareImage('esp32p4', str(build/item['file']))
        lower = max(lower, image.min_rev_full)
        upper = min(upper, image.max_rev_full or 65535)
    if lower > upper:
        raise ValueError('Bootloader 与应用支持的芯片版本不兼容：'+str(build))
    return args, (lower, upper)


def validate_builds(player, bridge):
    player_plan, player_rev = load_flash_plan(player)
    bridge_plan, bridge_rev = load_flash_plan(bridge)
    if max(player_rev[0], bridge_rev[0]) > min(player_rev[1], bridge_rev[1]):
        raise ValueError(f'播放器与存储桥芯片版本不兼容：{player_rev} / {bridge_rev}')
    if player_plan['flash_settings']['flash_size'] != bridge_plan['flash_settings']['flash_size']:
        raise ValueError('播放器与存储桥 Flash 容量配置不一致')
    return player_plan, bridge_plan


def flash(build,port,log,plan=None):
    args = plan if plan is not None else load_flash_plan(build)[0]
    command=[sys.executable,'-m','esptool','--chip','esp32p4','-p',port,'-b','460800',
             '--before','default-reset','--after','hard-reset','write-flash',*args['write_flash_args']]
    for offset,name in args['flash_files'].items(): command += [offset,str(build/name)]
    result=subprocess.run(command,capture_output=True,text=True,encoding='utf-8',errors='replace')
    log.write(result.stdout+result.stderr); log.flush()
    if result.returncode or 'Hash of data verified' not in result.stdout: raise RuntimeError('烧录或校验失败，请查看部署日志')
    print('完整烧录与校验通过：'+str(build),flush=True)

def open_port(port):
    p=serial.Serial(None,115200,timeout=0.5,write_timeout=10)
    p.port=port;p.dtr=False;p.rts=False;p.open()
    return p

def wait_line(p,prefix,seconds,log):
    end=time.monotonic()+seconds
    while time.monotonic()<end:
        line=p.readline().decode('utf-8',errors='replace').strip()
        if not line: continue
        log.write(line+'\n');log.flush()
        if line.startswith('ERROR'): raise RuntimeError(line)
        if line.startswith(prefix): return line
    raise TimeoutError('等待设备应答超时：'+prefix)

def upload(p,path,log):
    digest=file_sha256(path)
    p.write(('PUT '+path.name+' '+str(path.stat().st_size)+' '+digest+'\n').encode('ascii'))
    p.flush();wait_line(p,'READY',15,log)
    total=0;last=time.monotonic()
    with path.open('rb') as source:
        while data:=source.read(4096):
            if p.write(data)!=len(data): raise RuntimeError('USB 数据块写入不完整')
            p.flush();wait_line(p,'ACK',15,log);total+=len(data)
            if time.monotonic()-last>10:
                print(f'USB 上传：{path.name} {total/path.stat().st_size:.0%}',flush=True);last=time.monotonic()
    response=wait_line(p,'DONE ',60,log)
    if response!='DONE '+digest: raise RuntimeError('设备 SHA256 与电脑不一致')
    print('设备 SD 卡 SHA256 校验通过：'+path.name,flush=True)


def verify_playback(p, expected_video, seconds, log):
    loops = 0
    entered = False
    selected = expected_video is None
    frame_count = None
    end = time.monotonic()+seconds
    while time.monotonic() < end:
        line = p.readline().decode('utf-8', errors='replace').strip()
        if not line:
            continue
        log.write(line+'\n')
        log.flush()
        if any(marker in line.lower() for marker in ('guru meditation', 'panic', 'brownout')) or '回退 LVGL' in line:
            raise RuntimeError('实机播放失败，请查看部署日志')
        if 'ESP-ROM:' in line or re.search(r'\brst:0x', line) or 'Rebooting...' in line:
            if entered or loops:
                raise RuntimeError('播放验收期间设备重启，不能计为连续三轮')
            selected = expected_video is None
            frame_count = None
        if '找到 MJPEG 视频' in line:
            if entered:
                raise RuntimeError('播放验收期间重新选择视频')
            selected = expected_video is None or ('/videos/'+expected_video+'，') in line
            count = re.search(r'，(\d+) 帧，', line)
            frame_count = int(count[1]) if count else None
        if '进入 MJPEG' in line:
            if entered:
                raise RuntimeError('播放验收期间视频模式重新启动')
            entered = True
        if '找到 MJPEG 视频' in line or '视频模式' in line or '视频循环' in line:
            print(line, flush=True)
        if 'MJPEG 视频循环 #' in line:
            match = re.search(r'MJPEG 视频循环 #(\d+)：显示=(\d+) 帧', line)
            if not entered or not selected or not frame_count or not match:
                raise RuntimeError('循环日志缺少指定视频、进入模式或帧数证据')
            if int(match[1]) != loops+1 or int(match[2]) != frame_count:
                raise RuntimeError('播放轮次不连续或显示帧数不完整')
            loops += 1
            if loops == 3:
                return
    raise TimeoutError('未确认同一次启动中指定视频连续完整播放三轮')

def main():
    parser=argparse.ArgumentParser(description=__doc__)
    parser.add_argument('files',nargs='+',type=Path)
    parser.add_argument('--port',default='COM143')
    parser.add_argument('--bridge-running',action='store_true')
    parser.add_argument('--player-build',type=Path,default=ROOT/'build',help='播放器构建目录')
    parser.add_argument('--bridge-build',type=Path,default=ROOT/'tools/usb_sd_bridge/build',help='存储桥构建目录')
    parser.add_argument('--remove',action='append',default=[],help='全部上传校验成功后删除 videos 根目录的指定旧文件')
    parser.add_argument('--expected-video',help='实机必须选中此文件，并完成三轮播放')
    parser.add_argument('--log-name',default='视频自动部署.log')
    parser.add_argument('--monitor-seconds',type=float,default=150)
    args=parser.parse_args()
    for path in args.files:
        if not path.is_file() or not re.fullmatch(r'[A-Za-z0-9_][A-Za-z0-9_.]{0,94}',path.name): raise ValueError('待上传文件不存在或文件名不兼容')
        if not 0 < path.stat().st_size <= 512*1024*1024:
            raise ValueError('待上传文件必须大于 0 且不超过 512 MiB：'+str(path))
    uploaded={path.name for path in args.files}
    if len(uploaded) != len(args.files):
        raise ValueError('待上传文件存在同名项')
    if not math.isfinite(args.monitor_seconds) or args.monitor_seconds <= 0:
        raise ValueError('验收时长必须为有限正数')
    if args.expected_video and not re.fullmatch(r'[A-Za-z0-9_][A-Za-z0-9_.]{0,94}', args.expected_video):
        raise ValueError('预期视频必须是 videos 根目录中的文件名')
    for name in args.remove:
        if not re.fullmatch(r'[A-Za-z0-9_][A-Za-z0-9_.]{0,94}',name) or name in uploaded: raise ValueError('旧文件名无效或与新文件冲突')
    if Path(args.log_name).name!=args.log_name: raise ValueError('日志名必须是文件名')
    player=args.player_build.resolve();bridge=args.bridge_build.resolve()
    player_plan, bridge_plan = validate_builds(player, bridge)
    log_path=player/args.log_name
    with log_path.open('w',encoding='utf-8') as log:
        bridge_started=args.bridge_running
        deployment_error = None
        try:
            if not args.bridge_running:
                bridge_started=True
                flash(bridge,args.port,log,bridge_plan)
            with open_port(args.port) as p:
                time.sleep(1)
                p.reset_input_buffer()
                for attempt in range(30):
                    p.write(b'PING\n');p.flush()
                    try:
                        wait_line(p,'BRIDGE_READY',1,log)
                        break
                    except TimeoutError:
                        if attempt==29: raise
                for path in args.files: upload(p,path.resolve(),log)
                for name in args.remove:
                    p.write(('DELETE '+name+'\n').encode('ascii'));p.flush()
                    wait_line(p,'DELETED '+name,15,log)
                    print('已清理旧素材：'+name,flush=True)
        except Exception as error:
            deployment_error = error
            raise
        finally:
            # 不把设备遗留在临时存储系统；即使上传失败，也恢复已构建的播放器。
            if bridge_started:
                try:
                    flash(player,args.port,log,player_plan)
                except Exception as restore_error:
                    if deployment_error is not None:
                        raise RuntimeError(f'部署失败：{deployment_error}；播放器恢复也失败：{restore_error}') from restore_error
                    raise
        with open_port(args.port) as p:
            HardReset(p,uses_usb=True).reset()
            verify_playback(p, args.expected_video, args.monitor_seconds, log)
    print('自动部署完成：素材已校验，播放器已恢复，连续三轮循环播放通过。日志：'+str(log_path),flush=True)

if __name__=='__main__': main()
