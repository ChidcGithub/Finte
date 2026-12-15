#!/usr/bin/env python3
"""Wrap a source directory in a single-partition MBR lfc1 disk image."""
import argparse
import os
import struct
import subprocess
import sys
import tempfile

SECTOR = 512
START = 2048


def main():
    ap = argparse.ArgumentParser(description=__doc__)
    ap.add_argument("--source", required=True)
    ap.add_argument("--out", required=True)
    ap.add_argument("--label", default="FINTE_LFC1")
    ap.add_argument("--size-mb", type=int, default=8)
    args = ap.parse_args()

    root = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
    size = args.size_mb * 1024 * 1024
    part_sectors = size // SECTOR - START
    out = args.out if os.path.isabs(args.out) else os.path.join(root, args.out)
    os.makedirs(os.path.dirname(out), exist_ok=True)

    with tempfile.TemporaryDirectory() as td:
        part = os.path.join(td, "part.img")
        subprocess.run([sys.executable, os.path.join(root, "tools", "mklfc1.py"),
                        "--source", args.source, "--out", part,
                        "--label", args.label, "--size", str(part_sectors * SECTOR)],
                       check=True)
        data = open(part, "rb").read()
    if len(data) > part_sectors * SECTOR:
        raise RuntimeError("lfc1 partition larger than disk")

    disk = bytearray(size)
    entry = 446
    disk[entry + 0] = 0x00
    disk[entry + 1] = 0xFE
    disk[entry + 2] = 0xFF
    disk[entry + 3] = 0xFF
    disk[entry + 4] = 0x4C  # lfc1
    disk[entry + 5] = 0xFE
    disk[entry + 6] = 0xFF
    disk[entry + 7] = 0xFF
    struct.pack_into("<I", disk, entry + 8, START)
    struct.pack_into("<I", disk, entry + 12, part_sectors)
    disk[510] = 0x55
    disk[511] = 0xAA
    off = START * SECTOR
    disk[off:off + len(data)] = data
    with open(out, "wb") as f:
        f.write(disk)
    print(f"lfc1 disk: {out} ({size} bytes)")


if __name__ == "__main__":
    try:
        main()
    except (RuntimeError, subprocess.CalledProcessError) as e:
        print(f"mk_lfc1_disk: {e}", file=sys.stderr)
        sys.exit(1)
