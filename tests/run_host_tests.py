"""直接编译固件中的组帧、JPEG 校验和 HID 实现，在 Windows 注入边界场景。"""
import argparse
import ctypes as c
import json
from pathlib import Path
import random
import struct
import subprocess

ROOT = Path(__file__).resolve().parents[1]
parser = argparse.ArgumentParser()
parser.add_argument("--clang", required=True, type=Path)
parser.add_argument("--lld", required=True, type=Path)
args = parser.parse_args()
out = ROOT / "build" / "host_tests"
out.mkdir(parents=True, exist_ok=True)
sources = ["main/usb_screen/frame_stream.c", "main/usb_screen/jpeg_frame.c",
           "main/usb_screen/app_hid.c", "tests/host/memory.c", "tests/host/test_hid.c",
           "tests/host/test_framebuffer.c", "main/usb_screen/app_assets.c", "tests/host/test_assets.c"]
objects = []
for source in sources:
    obj = out / (Path(source).stem + ".obj")
    subprocess.run([str(args.clang), "--target=x86_64-pc-windows-msvc", "-ffreestanding",
                    "-fno-builtin", "-fno-stack-protector", "-Wall", "-Wextra", "-Werror",
                    "-I" + str(ROOT / "tests/host"), "-I" + str(ROOT / "main/usb_screen"),
                    "-I" + str(ROOT / "main"),
                    "-I" + str(ROOT / "main/usb_screen/tusb"),
                    "-c", str(ROOT / source), "-o", str(obj)], check=True)
    objects.append(str(obj))
exports = ["frame_stream_init", "frame_stream_feed", "frame_stream_reset", "frame_stream_pending",
           "jpeg_frame_info", "run_hid_tests", "run_framebuffer_tests", "run_assets_tests"]
dll = out / "usb_screen_tests.dll"
subprocess.run([str(args.lld), "-flavor", "link", "/dll", "/noentry",
                "/out:" + str(dll), *["/export:" + name for name in exports], *objects], check=True)
lib = c.CDLL(str(dll))

class Header(c.Structure):
    _fields_ = [("width", c.c_uint16), ("height", c.c_uint16), ("total", c.c_uint32), ("type", c.c_uint8)]

Begin = c.CFUNCTYPE(None, c.c_void_p, c.POINTER(Header))
Data = c.CFUNCTYPE(None, c.c_void_p, c.c_void_p, c.c_size_t)
End = c.CFUNCTYPE(None, c.c_void_p)

class Callbacks(c.Structure):
    _fields_ = [("begin", Begin), ("data", Data), ("end", End)]

class Stream(c.Structure):
    _fields_ = [("header", c.c_uint8 * 16), ("header_used", c.c_size_t),
                ("remaining", c.c_uint32), ("rejected", c.c_uint32),
                ("width", c.c_uint16), ("height", c.c_uint16), ("limit", c.c_uint32),
                ("callbacks", Callbacks), ("ctx", c.c_void_p)]

class JpegInfo(c.Structure):
    _fields_ = [("width", c.c_uint16), ("height", c.c_uint16), ("stride", c.c_uint32), ("rows", c.c_uint32)]

lib.frame_stream_init.argtypes = [c.POINTER(Stream), c.c_uint16, c.c_uint16, c.c_uint32, Callbacks, c.c_void_p]
lib.frame_stream_feed.argtypes = [c.POINTER(Stream), c.c_void_p, c.c_size_t]
lib.frame_stream_pending.argtypes = [c.POINTER(Stream)]
lib.frame_stream_pending.restype = c.c_bool
lib.frame_stream_reset.argtypes = [c.POINTER(Stream)]
lib.jpeg_frame_info.argtypes = [c.c_void_p, c.c_size_t, c.POINTER(JpegInfo)]
lib.jpeg_frame_info.restype = c.c_bool

def packet(payload, kind=3):
    return struct.pack("<HBBHHHHI", 0, kind, 0, 0, 0, 1280, 452, len(payload) << 10) + payload

results, current = [], bytearray()
metadata = []
def begin(_ctx, header):
    current.clear()
    metadata.append((header.contents.type, header.contents.total))
def data(_ctx, ptr, length):
    current.extend(c.string_at(ptr, length))
def end(_ctx):
    results.append(bytes(current))
callbacks = Callbacks(Begin(begin), Data(data), End(end))
stream = Stream()
def reset():
    results.clear(); metadata.clear(); current.clear()
    lib.frame_stream_init(c.byref(stream), 1280, 720, 2000000, callbacks, None)
def feed(payload):
    lib.frame_stream_feed(c.byref(stream), payload, len(payload))

cases = 0
payloads = [b"\xff\xd8" + bytes(range(256)) * 3 + b"\xff\xd9", b"\xff\xd8hello\xff\xd9"]
wire = b"".join(packet(p) for p in payloads)
for split in range(len(wire) + 1):
    reset(); feed(wire[:split]); feed(wire[split:])
    assert results == payloads and not lib.frame_stream_pending(c.byref(stream)), split
    cases += 1
for seed in range(200):
    rng = random.Random(seed)
    reset(); offset = 0
    while offset < len(wire):
        count = rng.randrange(1, 600)
        feed(wire[offset:offset + count]); offset += count
    assert results == payloads, seed
    cases += 1
for split in [1, 15, 16, 31, len(packet(payloads[0])) - 1]:
    reset(); feed(wire[:split]); lib.frame_stream_reset(c.byref(stream)); feed(packet(payloads[1]))
    assert results == [payloads[1]], split
    cases += 1
reset(); feed(b"\xfe" * 37 + wire)
assert results == payloads and stream.rejected == 37
cases += 1
reset(); feed(packet(payloads[0], 1) + packet(payloads[1]))
assert results == payloads and metadata[0][0] == 1
cases += 1
reset(); feed(struct.pack("<HBBHHHHI", 0, 0xff, 0, 0, 0, 0, 0, 0) + wire)
assert results == payloads
cases += 1

def jpeg(width, height, sampling):
    sof = bytes([8]) + struct.pack(">HH", height, width) + bytes([3, 1, sampling, 0, 2, 17, 1, 3, 17, 1])
    sos = bytes([3, 1, 0, 2, 17, 3, 17, 0, 63, 0])
    return b"\xff\xd8\xff\xc0" + struct.pack(">H", len(sof) + 2) + sof + b"\xff\xda\x00\x0c" + sos + b"\x01\xff\xd9"

jpeg_cases = 0
for width, height in [(1280, 452), (720, 720), (1000, 452)]:
    for sampling in [0x11, 0x21, 0x22]:
        raw = jpeg(width, height, sampling)
        info = JpegInfo()
        assert lib.jpeg_frame_info(raw, len(raw), c.byref(info))
        mx, my = (sampling >> 4) * 8, (sampling & 15) * 8
        assert (info.width, info.height, info.stride, info.rows) == (
            width, height, (width + mx - 1) // mx * mx, (height + my - 1) // my * my)
        jpeg_cases += 1
        for length in range(len(raw)):
            assert not lib.jpeg_frame_info(raw[:length], length, c.byref(info)), length
            jpeg_cases += 1
for raw in [jpeg(0, 720, 0x22), jpeg(721, 721, 0x22), jpeg(720, 720, 0x00),
            jpeg(720, 720, 0x22).replace(b"\xff\xc0", b"\xff\xc2"), b"\xff\xd8\xff\xe0\xff\xff"]:
    assert not lib.jpeg_frame_info(raw, len(raw), c.byref(JpegInfo()))
    jpeg_cases += 1
hid_result = lib.run_hid_tests()
assert hid_result == 0, f"HID 测试失败：tests/host/test_hid.c:{hid_result}"
fb_result = lib.run_framebuffer_tests()
assert fb_result == 0, f"换帧测试失败：tests/host/test_framebuffer.c:{fb_result}"
assets_result = lib.run_assets_tests()
assert assets_result == 0, f"MSC 测试失败：tests/host/test_assets.c:{assets_result}"
report = {"组帧用例": cases, "JPEG边界用例": jpeg_cases,
          "换帧交错步骤": 1000000,
          "MSC场景": "初始化失败重试、整扇区写、跨扇区写、不变内容、越界及失败解锁全部通过",
          "HID场景": "离线、发送拒绝、队列满、超时重试、挂起恢复、重连状态同步全部通过"}
(out / "results.json").write_text(json.dumps(report, ensure_ascii=False, indent=2), encoding="utf-8")
print(json.dumps(report, ensure_ascii=False, indent=2))
