# -*- coding: utf-8 -*-
"""完整烧录存储桥、USB 上传并校验、恢复播放器、采集实机日志。"""
import argparse
import hashlib
import json
import re
import subprocess
import sys
import time
from pathlib import Path
import serial
from esptool.reset import HardReset

ROOT=Path(__file__).resolve().parents[1]

def flash(build,port,log):
    args=json.loads((build/'flasher_args.json').read_text(encoding='utf-8'))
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
    digest=hashlib.sha256(path.read_bytes()).hexdigest()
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

def main():
    parser=argparse.ArgumentParser(description=__doc__)
    parser.add_argument('files',nargs='+',type=Path)
    parser.add_argument('--port',default='COM143')
    parser.add_argument('--bridge-running',action='store_true')
    parser.add_argument('--remove',action='append',default=[],help='全部上传校验成功后删除 videos 根目录的指定旧文件')
    parser.add_argument('--expected-video',help='实机必须选中此文件，并完成三轮播放')
    parser.add_argument('--log-name',default='视频自动部署.log')
    parser.add_argument('--monitor-seconds',type=float,default=150)
    args=parser.parse_args()
    for path in args.files:
        if not path.is_file() or not re.fullmatch(r'[A-Za-z0-9_][A-Za-z0-9_.]*',path.name): raise ValueError('待上传文件不存在或文件名不兼容')
    uploaded={path.name for path in args.files}
    for name in args.remove:
        if not re.fullmatch(r'[A-Za-z0-9_][A-Za-z0-9_.]{0,94}',name) or name in uploaded: raise ValueError('旧文件名无效或与新文件冲突')
    if Path(args.log_name).name!=args.log_name: raise ValueError('日志名必须是文件名')
    player=ROOT/'build';bridge=ROOT/'tools/usb_sd_bridge/build'
    log_path=player/args.log_name
    with log_path.open('w',encoding='utf-8') as log:
        bridge_started=args.bridge_running
        try:
            if not args.bridge_running:
                bridge_started=True
                flash(bridge,args.port,log)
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
        finally:
            # 不把设备遗留在临时存储系统；即使上传失败，也恢复已构建的播放器。
            if bridge_started: flash(player,args.port,log)
        with open_port(args.port) as p:
            HardReset(p,uses_usb=True).reset()
            loops=0;entered=False;selected=not args.expected_video;end=time.monotonic()+args.monitor_seconds
            while time.monotonic()<end:
                line=p.readline().decode('utf-8',errors='replace').strip()
                if not line: continue
                log.write(line+'\n');log.flush()
                if '找到 MJPEG 视频' in line or '视频模式' in line or '视频循环' in line: print(line,flush=True)
                if '进入 MJPEG' in line: entered=True
                if '找到 MJPEG 视频' in line and args.expected_video:
                    selected=('/videos/'+args.expected_video+'，') in line
                if 'MJPEG 视频循环 #' in line: loops+=1
                if '回退 LVGL' in line or 'Guru Meditation' in line or 'panic' in line: raise RuntimeError('实机播放失败，请查看部署日志')
                if loops>=3: break
            if not entered or not selected or loops<3: raise RuntimeError('未确认指定视频连续三轮播放')
    print('自动部署完成：素材已校验，播放器已恢复，连续三轮循环播放通过。日志：'+str(log_path),flush=True)

if __name__=='__main__': main()
