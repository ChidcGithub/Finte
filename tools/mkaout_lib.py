#!/usr/bin/env python3
"""Generate a small ZMAGIC a.out shared library with unaligned text length.

The loader convention places the data segment on the next 1024-byte boundary
after text, so this fixture puts a magic value in data at 0x63000400 even
though a_text is only 0x123 bytes.
"""
import argparse
import os
import struct


def main():
    ap = argparse.ArgumentParser(description=__doc__)
    ap.add_argument("out")
    args = ap.parse_args()
    text_len = 0x123
    data = struct.pack("<I", 0x11223344)
    info = 0x0064010B  # ZMAGIC | M_386 << 16
    header = struct.pack("<8I", info, text_len, len(data), 0, 0,
                         0x63000000, 0, 0)
    image = header + bytes(1024 - len(header)) + bytes(text_len) + data
    out = os.path.abspath(args.out)
    os.makedirs(os.path.dirname(out), exist_ok=True)
    with open(out, "wb") as f:
        f.write(image)
    print(f"a.out library: {args.out} ({len(image)} bytes, ZMAGIC)")


if __name__ == "__main__":
    main()
