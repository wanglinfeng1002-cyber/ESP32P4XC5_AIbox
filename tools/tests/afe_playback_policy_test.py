"""使用实际 AFE 控制函数验证待机、播放、尾音和连续录音的回声消除策略。"""
from pathlib import Path
import subprocess

root = Path(__file__).resolve().parents[2]
out = root / '.cache/afe-policy-test'
out.mkdir(parents=True, exist_ok=True)
source = (root / 'main/audio/engines/afe_audio_engine.cc').read_text(encoding='utf-8')


def method(name):
    start = source.index('void AfeAudioEngine::' + name)
    end = source.index('{', start) + 1
    depth = 1
    while depth:
        depth += (source[end] == '{') - (source[end] == '}')
        end += 1
    return source[start:end]


harness = r'''
#undef NDEBUG
#include <atomic>
#include <cassert>
#include <cstdint>
#include <cstdio>
using EventBits_t = unsigned;
static int64_t now;
int64_t esp_timer_get_time() { return now; }
unsigned xEventGroupGetBits(unsigned *p) { return *p; }
#define ESP_LOGI(...) ((void)0)
#define ESP_LOGD(...) ((void)0)
#define ESP_LOGE(...) ((void)0)
#define TAG "test"
struct Codec { bool reference = true; bool input_reference() { return reference; } };
struct FakeAfe {
    int wake_on=0, wake_off=0, aec_on=0, aec_off=0;
    bool fail=false;
    int enable_wakenet(void*) { ++wake_on; return fail ? -1 : 1; }
    int disable_wakenet(void*) { ++wake_off; return fail ? -1 : 0; }
    int enable_aec(void*) { ++aec_on; return fail ? -1 : 1; }
    int disable_aec(void*) { ++aec_off; return fail ? -1 : 0; }
};
struct AfeAudioEngine {
    enum class WakeDetector { kNone, kWakeNet, kMultiNet };
    static constexpr unsigned kWakeWordEnabled=1, kVoiceProcessingEnabled=2;
    unsigned bits=0;
    unsigned *event_group_=&bits;
    Codec codec;
    Codec *codec_=&codec;
    FakeAfe fake;
    FakeAfe *afe_iface_=&fake;
    void *afe_data_=this;
    WakeDetector wake_detector_=WakeDetector::kWakeNet;
    std::atomic<bool> device_aec_enabled_{true}, playback_reference_active_{false};
    std::atomic<bool> afe_control_dirty_{false};
    int64_t playback_tail_until_us_=0;
    bool applied_wakenet_=false, applied_aec_=false;
    void ApplyAfeControls();
    void SetPlaybackActive(bool active);
    void UpdateAecState();
};
''' + '\n'.join(method(n) for n in ('ApplyAfeControls', 'SetPlaybackActive', 'UpdateAecState')) + r'''
int main() {
    AfeAudioEngine e;
    e.bits=1; e.ApplyAfeControls();
    assert(e.applied_wakenet_ && !e.applied_aec_);
    now=1000000; e.SetPlaybackActive(true); e.ApplyAfeControls();
    assert(e.applied_aec_ && e.fake.wake_on==1);
    now=1299999; e.SetPlaybackActive(false); e.ApplyAfeControls();
    assert(e.applied_aec_ && e.fake.aec_on==1);
    now=1300000; e.SetPlaybackActive(false); e.ApplyAfeControls();
    assert(!e.applied_aec_ && e.fake.aec_off==1 && e.fake.wake_on==1);
    e.bits=2; e.ApplyAfeControls();
    assert(!e.applied_wakenet_ && !e.applied_aec_);
    e.SetPlaybackActive(true); e.ApplyAfeControls(); assert(e.applied_aec_);
    e.device_aec_enabled_=false; e.ApplyAfeControls(); assert(!e.applied_aec_);
    e.bits=1; e.ApplyAfeControls(); assert(e.applied_wakenet_ && e.applied_aec_);
    e.bits=0; e.ApplyAfeControls(); assert(!e.applied_aec_ && !e.applied_wakenet_);
    e.bits=1; e.fake.fail=true; e.afe_control_dirty_=false; e.ApplyAfeControls();
    assert(e.afe_control_dirty_ && !e.applied_wakenet_ && !e.applied_aec_);
    AfeAudioEngine mono; mono.codec.reference=false; mono.bits=1;
    mono.SetPlaybackActive(true); mono.ApplyAfeControls();
    assert(mono.applied_wakenet_ && mono.fake.aec_on==0);
    puts("AFE 回归通过：待机、播放、尾音、录音、单麦与控制失败重试");
}
'''
cpp = out / 'policy.cpp'
cpp.write_text(harness, encoding='utf-8')
exe = out / 'policy.exe'
zig = root / '.cache/xl-ui-host/ziglang/zig.exe'
subprocess.run([str(zig), 'c++', '-target', 'x86_64-windows-gnu', '-std=c++17', '-O0',
                str(cpp), '-o', str(exe)], check=True)
subprocess.run([str(exe)], check=True)
