"""从真实固件 ELF 检查 USB 描述符，防止软件缓冲大小误写为端点最大包长。"""
import argparse
import json
from pathlib import Path
from elftools.elf.elffile import ELFFile

parser = argparse.ArgumentParser()
parser.add_argument("elf", type=Path)
args = parser.parse_args()
with args.elf.open("rb") as stream:
    elf = ELFFile(stream)
    symbols = elf.get_section_by_name(".symtab")
    def data(name):
        symbol = symbols.get_symbol_by_name(name)[0]
        section = elf.get_section(symbol["st_shndx"])
        offset = symbol["st_value"] - section["sh_addr"]
        return section.data()[offset:offset + symbol["st_size"]]
    results = {}
    for name, packet, interval in [("desc_fs_configuration", 64, 4), ("desc_hs_configuration", 512, 6)]:
        raw = data(name)
        assert int.from_bytes(raw[2:4], "little") == len(raw)
        offset = 0
        endpoints = []
        while offset < len(raw):
            size, kind = raw[offset:offset + 2]
            assert size >= 2 and offset + size <= len(raw)
            if kind == 5:
                address, attr = raw[offset + 2:offset + 4]
                mps = int.from_bytes(raw[offset + 4:offset + 6], "little")
                polling = raw[offset + 6]
                if attr & 3 == 2: assert mps == packet
                if attr & 3 == 3: assert mps == 64 and polling == interval
                endpoints.append([address, attr, mps, polling])
            offset += size
        assert len(endpoints) in (4, 5)
        results[name] = endpoints
    device = data("desc_device")
    assert int.from_bytes(device[10:12], "little") == 0x2986
print(json.dumps(results, ensure_ascii=False, indent=2))
