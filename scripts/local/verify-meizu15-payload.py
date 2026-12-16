#!/usr/bin/env python3
"""Check that the final boot image embeds the intended ESP."""

import argparse
import lzma
from pathlib import Path
import struct
import uuid
import zlib


LZMA_GUID = uuid.UUID("ee4e5898-3914-4259-9d6e-dc7bd79403cf").bytes_le
ESP_GUID = uuid.UUID("3f1a9c22-5b41-4a0e-9c77-2d618b4fe01a").bytes_le


def compact_fv(boot):
    if not boot.startswith(b"ANDROID!") or len(boot) < 4096:
        raise ValueError("expected Android boot image")
    kernel_len = struct.unpack_from("<I", boot, 8)[0]
    page_size = struct.unpack_from("<I", boot, 36)[0]
    if page_size != 4096 or page_size + kernel_len > len(boot):
        raise ValueError("invalid Android boot image bounds")
    return zlib.decompress(boot[page_size:page_size + kernel_len], wbits=31)


def extract_main_fv(compact):
    offset = 0
    while (pos := compact.find(LZMA_GUID, offset)) != -1:
        offset = pos + 16
        start = pos - 4
        if start < 0 or compact[start + 3] != 0x02:
            continue
        length = int.from_bytes(compact[start:start + 3], "little")
        data_offset = int.from_bytes(compact[pos + 16:pos + 18], "little")
        if not 24 <= data_offset < length or start + length > len(compact):
            continue
        decoder = lzma.LZMADecompressor(format=lzma.FORMAT_ALONE)
        try:
            main = decoder.decompress(compact[start + data_offset:start + length])
        except lzma.LZMAError:
            continue
        if ESP_GUID in main:
            return main
    raise ValueError("could not extract the LZMA firmware volume containing the ESP")


def verify(boot, esp):
    main = extract_main_fv(compact_fv(boot))
    offsets = []
    pos = 0
    while (pos := main.find(ESP_GUID, pos)) != -1:
        # The payload DXE also embeds this GUID as a constant.
        if pos % 8 == 0 and main[pos + 18:pos + 19] == b"\x02":
            offsets.append(pos)
        pos += len(ESP_GUID)
    if len(offsets) != 1:
        raise ValueError("expected one ESP firmware file")
    pos = offsets[0]
    file_len = int.from_bytes(main[pos + 20:pos + 23], "little")
    section = pos + 24
    section_len = int.from_bytes(main[section:section + 3], "little")
    if (
        main[section + 3] != 0x19
        or section_len != 4 + len(esp)
        or section_len > file_len - 24
        or main[section + 4:section + section_len] != esp
    ):
        raise ValueError("firmware ESP differs from the newly generated ESP")


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("boot", type=Path)
    parser.add_argument("esp", type=Path)
    args = parser.parse_args()
    try:
        verify(args.boot.read_bytes(), args.esp.read_bytes())
    except (ValueError, OSError, zlib.error) as exc:
        parser.exit(1, f"payload verification failed: {exc}\n")
    print("Verified firmware ESP against build input")


if __name__ == "__main__":
    main()
