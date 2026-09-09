"""抽取实际音频读取函数，验证同采样率直通与异采样率转换。"""
from pathlib import Path
import subprocess

ROOT = Path(__file__).resolve().parents[2]
OUT = ROOT / '.cache/audio-input-test'
OUT.mkdir(parents=True, exist_ok=True)
source = (ROOT / 'main/features/ai_chat/xiaozhi_audio_engine.cc').read_text(encoding='utf-8')


def method(signature):
    start = source.index(signature)
    brace = source.index('{', start)
    depth = 1
    end = brace + 1
    while depth:
        depth += (source[end] == '{') - (source[end] == '}')
        end += 1
    return source[start:end]


harness = r'''
#undef NDEBUG
#include <algorithm>
#include <cassert>
#include <cstdint>
#include <cstdlib>
#include <cstdio>
#include <vector>
constexpr int kInputSampleRate = INPUT_RATE;
constexpr int kEncodeSampleRate = 16000;
constexpr int kInputChannels = 1, kI2sInputSlots = 2, kI2sMicChannel = 0;
constexpr int ESP_OK = 0, ESP_AE_ERR_OK = 0;
using esp_ae_err_t = int;
using esp_ae_sample_t = void *;
#define ESP_LOGW(...) ((void)0)
static int conversions;
static bool convert_failure;
int esp_ae_rate_cvt_get_max_out_sample_num(void *p, int n, uint32_t *out) {
    assert(p); *out = n * 16000 / INPUT_RATE; return 0;
}
int esp_ae_rate_cvt_process(void *p, void *in, int n, void *out, uint32_t *actual) {
    assert(p); ++conversions;
    if (convert_failure) return -1;
    *actual = n * 16000 / INPUT_RATE;
    for (unsigned i=0; i<*actual; ++i)
        ((int16_t *)out)[i] = ((int16_t *)in)[i * INPUT_RATE / 16000];
    return 0;
}
struct FakeCodec {
    int reads = 0;
    bool fail = false;
    int EnableInput(bool) { return 0; }
    bool Read(std::vector<int16_t> &v) {
        ++reads;
        if (fail) return false;
        for (size_t i=0; i<v.size()/2; ++i) { v[i*2] = int(i%200)*3-300; v[i*2+1] = 30000; }
        return true;
    }
};
struct Input {
    FakeCodec device;
    FakeCodec *codec = &device;
    void *input_resampler = nullptr;
    int encoder_frame_samples = 960;
    int last_capture_channel=0, last_capture_avg=0, last_capture_peak=0;
    int last_wake_channel=0, last_wake_avg=0, last_wake_peak=0;
    std::vector<int16_t> input_raw_buffer, input_source_buffer, input_resample_buffer;
''' + '\n'.join(method(s) for s in (
    'int ExtractBestMicChannel(', 'bool ReadMonoFrame(', 'bool ReadWakeWordFrame(')) + r'''
};
int main() {
    Input input;
    std::vector<int16_t> frame;
    if (INPUT_RATE != 16000) {
        assert(!input.ReadMonoFrame(frame));
        assert(!input.ReadWakeWordFrame(frame, 512, 1));
        input.input_resampler = &input;
    }
    assert(input.ReadMonoFrame(frame));
    assert(frame.size() == 960 && input.device.reads == 1);
    for (int i=0; i<960; ++i) assert(frame[i] == ((i * INPUT_RATE / 16000)%200)*3-300);
    assert(input.ReadWakeWordFrame(frame, 512, 1));
    assert(frame.size() == 512 && input.last_wake_peak == 300);
    assert(input.ReadWakeWordFrame(frame, 512, 2));
    assert(frame.size() == 1024);
    for (int i=0; i<512; ++i) {
        assert(frame[i*2] == ((i * INPUT_RATE / 16000)%200)*3-300);
        assert(frame[i*2+1] == frame[i*2]);
    }
    assert(conversions == (INPUT_RATE == 16000 ? 0 : 3));
    input.device.fail = true;
    assert(!input.ReadMonoFrame(frame));
    assert(!input.ReadWakeWordFrame(frame, 512, 1));
    input.device.fail = false;
    if (INPUT_RATE != 16000) {
        convert_failure = true;
        assert(!input.ReadMonoFrame(frame));
        assert(!input.ReadWakeWordFrame(frame, 512, 1));
    }
    assert(!input.ReadWakeWordFrame(frame, 0, 1));
    puts("音频读取回归通过");
}
'''
test_source = OUT / 'input_test.cpp'
test_source.write_text(harness, encoding='utf-8')
zig = ROOT / '.cache/xl-ui-host/ziglang/zig.exe'
for rate in (16000, 48000):
    executable = OUT / f'input_{rate}.exe'
    subprocess.run([str(zig), 'c++', '-target', 'x86_64-windows-gnu', '-std=c++17',
                    '-O0', f'-DINPUT_RATE={rate}', str(test_source), '-o', str(executable)], check=True)
    print(f'验证输入采样率 {rate}', flush=True)
    subprocess.run([str(executable)], check=True)
