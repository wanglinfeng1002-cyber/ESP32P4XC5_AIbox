"""生成有效的 16 kHz 单声道 60 ms Opus 静音帧，用于主动播报的音频通道建立。"""
from pathlib import Path
import subprocess
import wave
root=Path(__file__).resolve().parents[1]
out=root/'.cache/reminder-silence'
out.mkdir(parents=True,exist_ok=True)
with wave.open(str(out/'silence.wav'),'wb') as f:
    f.setnchannels(1); f.setsampwidth(2); f.setframerate(16000); f.writeframes(bytes(960*2))
subprocess.run(['ffmpeg','-v','error','-y','-i',str(out/'silence.wav'),'-c:a','libopus',
                '-b:a','16k','-frame_duration','60','-application','voip','-frames:a','1',
                str(out/'silence.ogg')],check=True)
data=(out/'silence.ogg').read_bytes(); offset=0; pending=bytearray(); packets=[]
while offset<len(data):
    assert data[offset:offset+4]==b'OggS'
    count=data[offset+26]; sizes=data[offset+27:offset+27+count]; pos=offset+27+count
    for size in sizes:
        pending.extend(data[pos:pos+size]); pos+=size
        if size<255: packets.append(bytes(pending)); pending.clear()
    offset=pos
audio=[p for p in packets if not p.startswith((b'OpusHead',b'OpusTags'))]
# 编码器可能额外输出用于补偿编码延迟的尾帧，只保留首个完整 60 ms 音频包。
assert audio
header='// 由 tools/generate_reminder_silence.py 从全零 PCM 生成，无麦克风录音。\n#pragma once\n'
header+='static constexpr unsigned char kReminderSilenceOpus[] = {'+','.join(str(v) for v in audio[0])+'};\n'
(root/'main/services/reminder/reminder_silence.h').write_text(header,encoding='utf-8')
print('静音 Opus 帧字节数：',len(audio[0]))
