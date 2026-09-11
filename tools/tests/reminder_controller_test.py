"""以模拟网络和音频执行实际提醒控制函数，验证播报与会话收场的时序。"""
from pathlib import Path
import re
import subprocess

root=Path(__file__).resolve().parents[2]
out=root/'.cache/reminder-controller-test'
out.mkdir(parents=True,exist_ok=True)
source=(root/'main/services/reminder/reminder_controller.cc').read_text(encoding='utf-8')

def method(name):
    match=re.search(r'(?:void|bool|int) ReminderController::'+name+r'\(',source)
    start=match.start(); end=source.index('{',start)+1; depth=1
    while depth:
        depth+=(source[end]=='{')-(source[end]=='}'); end+=1
    return source[start:end]

code=r'''
#undef NDEBUG
#include <cassert>
#include <cstdio>
#include <cstring>
#include <string_view>
#include <memory>
#include <vector>
#include "reminder_controller.h"
#include "reminder_silence.h"
#define XZ_REM_TEXT_MAX 48
#define ESP_LOGI(...) ((void)0)
#define ESP_LOGW(...) ((void)0)
static int64_t now=1000000;
int64_t esp_timer_get_time() { return now; }
enum DeviceState { kDeviceStateIdle,kDeviceStateListening,kDeviceStateSpeaking,kDeviceStateConnecting };
enum ListeningMode { kListeningModeAutoStop };
enum class PowerSaveLevel { PERFORMANCE };
struct AudioStreamPacket { int sample_rate,frame_duration; std::vector<unsigned char> payload; };
struct Board {
    static Board& GetInstance() { static Board b; return b; }
    void SetPowerSaveLevel(PowerSaveLevel) {}
};
struct Protocol {
    bool open=false,fail=false;
    int opens=0,closes=0,detects=0,audio_packets=0;
    std::string text;
    void SendWakeWordDetected(const char *s) { ++detects; text=s; }
    void SendStartListening(ListeningMode) {}
    void SendStopListening() {}
    bool SendAudio(std::unique_ptr<AudioStreamPacket> p) {
        assert(p->sample_rate==16000 && p->frame_duration==60);
        assert(p->payload==std::vector<unsigned char>(std::begin(kReminderSilenceOpus),std::end(kReminderSilenceOpus)));
        ++audio_packets; return true;
    }
    bool IsAudioChannelOpened() { return open; }
    bool OpenAudioChannel() { ++opens; open=!fail; return open; }
    void CloseAudioChannel() { ++closes; open=false; }
};
struct Audio {
    struct PlaybackCounters { uint32_t received=0,decoded=0,played=0,nonzero=0; };
    PlaybackCounters GetPlaybackCounters() { return {}; }
    bool idle=true,wake=true,voice=true;
    int resets=0;
    void EnableVoiceProcessing(bool v) { voice=v; }
    void EnableWakeWordDetection(bool v) { wake=v; }
    bool IsPlaybackIdle() { return idle; }
    void ResetDecoder() { ++resets; idle=true; }
};
struct Application {
    Protocol proto;
    Protocol *protocol_=&proto;
    Audio audio_service_;
    DeviceState state=kDeviceStateIdle;
    int beeps=0;
    static Application& GetInstance() { static Application a; return a; }
    DeviceState GetDeviceState() { return state; }
    void SetDeviceState(DeviceState s) { state=s; }
    void SetListeningMode(ListeningMode) { state=kDeviceStateListening; }
    void PlaySound(std::string_view) { ++beeps; }
};
static int alerts;
void xz_reminder_show_alert(const char*) { ++alerts; }
static const char tone[2]={};
#define reminder_ogg_start tone
#define reminder_ogg_end (tone+2)
static const char* kTemplates[]={"计时已到，请查到期提醒并播报","查询并播报到期提醒","到点播报"};
'''
for name in ['Enqueue','OnSet','GetDue','OnTtsStart','OnTtsStop','SuppressStt','SendDetect',
             'Begin','OnAlert','OnDisconnected','Finish','OfflineAlarm','StopAlarm','OnUserInterrupt','Tick']:
    code+=method(name)+'\n'
code+=r'''
int main() {
    auto& app=Application::GetInstance();
    ReminderController c;
    c.SetOnline(true); c.Enqueue("喝水"); c.Tick();
    assert(c.Announcing() && c.BlockListening() && app.proto.detects==1);
    assert(app.proto.audio_packets==3);
    assert(!app.audio_service_.voice && !app.audio_service_.wake);
    char text[48]; assert(c.GetDue(text,48) && !strcmp(text,"喝水"));
    assert(c.SuppressStt() && !c.SuppressStt());
    assert(c.OnAlert("Detect is only for wake words, do not send long texts."));
    assert(app.proto.detects==2 && app.proto.text=="查询并播报到期提醒");
    app.state=kDeviceStateSpeaking; c.OnTtsStart();
    app.audio_service_.idle=false; assert(c.OnTtsStop());
    now+=100000; c.Tick(); assert(c.Announcing());
    app.audio_service_.idle=true; c.Tick();
    assert(!c.Announcing() && app.state==kDeviceStateIdle && app.proto.closes==1);
    c.OnDisconnected();
    app.proto.open=true; app.state=kDeviceStateSpeaking;
    c.OnSet(); assert(c.BlockListening()); c.OnTtsStart(); assert(c.OnTtsStop());
    now+=1400000; c.Tick(); assert(app.state==kDeviceStateSpeaking);
    c.OnTtsStart(); now+=2000000; c.Tick(); assert(c.BlockListening());
    c.OnTtsStop(); now+=1500001; c.Tick(); assert(!c.BlockListening() && app.state==kDeviceStateIdle);
    c.OnDisconnected();
    c.Enqueue("开会"); c.Tick(); app.proto.open=false;
    int detects=app.proto.detects;
    c.OnDisconnected(); app.state=kDeviceStateIdle;
    now+=1900000; c.Tick(); assert(app.proto.detects==detects);
    now+=100001; c.Tick(); assert(c.Announcing() && app.proto.detects==detects+1);
    c.OnUserInterrupt(); assert(!c.Announcing() && !c.BlockListening());
    app.state=kDeviceStateIdle; c.SetOnline(false); c.Enqueue("休息"); c.Tick();
    assert(alerts==1 && c.BlockListening()); c.Tick(); assert(app.beeps==1);
    now+=1000000; c.Tick(); assert(app.beeps==2);
    now+=30000000; c.Tick(); assert(!c.BlockListening() && app.audio_service_.wake);
    ReminderController q;
    for(int i=0;i<16;++i) assert(q.Enqueue("测试")==0);
    assert(q.Enqueue("满队列")==-1);
    puts("提醒播报时序回归通过：主动播报、文本降级、音频排空、确认等待、挂断重试、触摸打断、离线铃声和队列上限");
}
'''
(out/'test.cc').write_text(code,encoding='utf-8')
exe=out/'test.exe'
subprocess.run([str(root/'.cache/xl-ui-host/ziglang/zig.exe'),'c++','-target','x86_64-windows-gnu',
                '-std=c++17','-I'+str(root/'main/services/reminder'),str(out/'test.cc'),'-o',str(exe)],check=True)
subprocess.run([str(exe)],check=True)
