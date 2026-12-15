#!/usr/bin/env python3
"""Build a tiny Linux 1.0 QMAGIC i386 a.out from an assembly source."""
import argparse
import os
import struct
import subprocess
import sys
import tempfile

BASE = 0x1020


def main():
    ap = argparse.ArgumentParser(description=__doc__)
    ap.add_argument("source")
    ap.add_argument("out")
    ap.add_argument("--entry", type=lambda s: int(s, 0), default=BASE)
    args = ap.parse_args()
    with tempfile.TemporaryDirectory() as td:
        obj = os.path.join(td, "probe.o")
        raw = os.path.join(td, "probe.bin")
        subprocess.run(["as", "--32", "-o", obj, args.source], check=True)
        subprocess.run(["ld", "-m", "elf_i386", "--oformat=binary",
                        "-Ttext=0x%x" % BASE, "-e", "_start",
                        "-o", raw, obj], check=True)
        code = open(raw, "rb").read()
    # QMAGIC: file offset 0 maps to VA 0x1000. The header occupies the first
    # 32 bytes and text size includes it.
    info = 0x006400CC  # QMAGIC (0314 octal) | M_386 << 16
    header = struct.pack("<8I", info, len(code) + 32, 0, 0, 0,
                         args.entry, 0, 0)
    os.makedirs(os.path.dirname(os.path.abspath(args.out)), exist_ok=True)
    with open(args.out, "wb") as f:
        f.write(header + code)
    print(f"a.out: {args.out} ({len(header) + len(code)} bytes, QMAGIC)")


if __name__ == "__main__":
    main()
