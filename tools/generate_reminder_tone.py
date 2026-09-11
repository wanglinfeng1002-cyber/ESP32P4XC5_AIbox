"""按 XL 原版整数查表生成离线双铃音，再封装为当前音频服务支持的 Opus。"""
from pathlib import Path
import struct
import subprocess
import wave

root = Path(__file__).resolve().parents[1]
out = root / '.cache/reminder-tone'
out.mkdir(parents=True, exist_ok=True)
table = [0,6393,12539,18204,23170,27245,30273,32137,32767,32137,30273,27245,23170,
         18204,12539,6393,0,-6393,-12539,-18204,-23170,-27245,-30273,-32137,-32767,
         -32137,-30273,-27245,-23170,-18204,-12539,-6393]
phase = 0
pcm = []
for i in range(6400):
    seg = i if i < 2400 else i - 4000 if i >= 4000 else -1
    if seg < 0:
        pcm.append(0)
        continue
    env = 9000
    if seg < 200: env = env * seg // 200
    elif seg > 2200: env = env * (2400-seg) // 200
    pcm.append(int(table[(phase >> 8) & 31] * env / 32767))
    phase += 880 * 32 * 256 // 16000
wav = out / 'reminder.wav'
with wave.open(str(wav), 'wb') as f:
    f.setnchannels(1)
    f.setsampwidth(2)
    f.setframerate(16000)
    f.writeframes(struct.pack('<6400h', *pcm))
subprocess.run(['ffmpeg', '-v', 'error', '-y', '-i', str(wav), '-c:a', 'libopus',
                '-b:a', '32k', '-frame_duration', '60', '-application', 'audio',
                str(root / 'main/assets/common/reminder.ogg')], check=True)
