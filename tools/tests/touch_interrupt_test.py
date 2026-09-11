"""用实际触摸回调和会话处理函数验证回答打断及状态边界。"""
from pathlib import Path
import subprocess

root = Path(__file__).resolve().parents[2]
out = root / '.cache/touch-interrupt-test'
out.mkdir(parents=True, exist_ok=True)


def extract(path, signature):
    source = (root / path).read_text(encoding='utf-8')
    start = source.index(signature)
    end = source.index('{', start) + 1
    depth = 1
    while depth:
        depth += (source[end] == '{') - (source[end] == '}')
        end += 1
    return source[start:end]


harness = r'''
#undef NDEBUG
#include <cassert>
#include <functional>
#include <cstdio>
#define ESP_LOGI(...) ((void)0)
#define ESP_LOGE(...) ((void)0)
enum DeviceState { kDeviceStateIdle, kDeviceStateSpeaking, kDeviceStateListening,
    kDeviceStateConnecting, kDeviceStateActivating, kDeviceStateWifiConfiguring,
    kDeviceStateAudioTesting };
enum ListeningMode { kListeningModeAutoStop };
enum AbortReason { kAbortReasonNone };
struct Protocol {
    bool open = true;
    int closed = 0;
    bool IsAudioChannelOpened() { return open; }
    void CloseAudioChannel() { ++closed; }
};
struct Audio {
    int queued = 12;
    void EnableAudioTesting(bool) {}
    void ResetDecoder() { queued = 0; }
};
struct Application {
    DeviceState state = kDeviceStateIdle;
    Protocol proto;
    Protocol* protocol_ = &proto;
    Audio audio_service_;
    int aborts = 0;
    DeviceState GetDeviceState() { return state; }
    void SetDeviceState(DeviceState s) { state = s; }
    ListeningMode GetDefaultListeningMode() { return kListeningModeAutoStop; }
    void SetListeningMode(ListeningMode) { state = kDeviceStateListening; }
    void AbortSpeaking(AbortReason) { ++aborts; }
    void ContinueOpenAudioChannel(ListeningMode) {}
    void Schedule(std::function<void()>) {}
    void HandleToggleChatEvent();
};
enum { XZ_SHELL_IDLE, XZ_SHELL_ERROR, XZ_SHELL_SPEAKING,
    XZ_SHELL_LISTENING, XZ_SHELL_CONNECTING };
using lv_event_t = void;
static bool s_home;
static int s_state;
static Application app;
static void on_touch() { app.HandleToggleChatEvent(); }
static void (*s_wake_cb)() = on_touch;
'''
harness += extract('main/application.cc', 'void Application::HandleToggleChatEvent()')
harness += extract('main/ui/shell/xz_shell.c', 'static void touch_cb(')
harness += r'''
int main() {
    s_home = false;
    s_state = XZ_SHELL_SPEAKING;
    app.state = kDeviceStateSpeaking;
    touch_cb(nullptr);
    assert(app.aborts == 1);
    assert(app.audio_service_.queued == 0);
    assert(app.state == kDeviceStateListening);
    s_state = XZ_SHELL_LISTENING;
    touch_cb(nullptr);
    assert(app.proto.closed == 0 && app.aborts == 1);
    s_state = XZ_SHELL_CONNECTING;
    touch_cb(nullptr);
    assert(app.proto.closed == 0 && app.aborts == 1);
    s_home = true;
    s_state = XZ_SHELL_SPEAKING;
    touch_cb(nullptr);
    assert(app.aborts == 1);
    s_home = false;
    s_state = XZ_SHELL_IDLE;
    app.state = kDeviceStateIdle;
    touch_cb(nullptr);
    assert(app.state == kDeviceStateListening);
    puts("触摸打断回归通过：清除播报、转入聆听及首页/聆听/连接边界");
}
'''
source = out / 'touch_interrupt_test.cc'
source.write_text(harness, encoding='utf-8')
exe = out / 'touch_interrupt_test.exe'
zig = root / '.cache/xl-ui-host/ziglang/zig.exe'
subprocess.run([str(zig), 'c++', '-std=c++17', '-DCONFIG_TOUCH_ONLY_INTERRUPTION=1',
                str(source), '-o', str(exe)], check=True)
subprocess.run([str(exe)], check=True)
