#!/usr/bin/env python3
"""Write the hybrid Finte image to a USB device, with a boot-area backup.

This is an image installer, not a partition editor: the target's first
image_size bytes are replaced. The backup file contains those bytes from the
device before the write and can be written back to roll back the boot area.

Safety checks refuse mounted devices and the device backing '/'. Use
--force-file only for a regular test image.
"""
import argparse
import os
import stat
import subprocess
import sys


def device_size(path: str) -> int:
    fd = os.open(path, os.O_RDONLY)
    try:
        return os.lseek(fd, 0, os.SEEK_END)
    finally:
        os.close(fd)


def mounted_sources() -> list[str]:
    sources = []
    with open("/proc/mounts", "r", encoding="utf-8", errors="replace") as f:
        for line in f:
            fields = line.split()
            if len(fields) >= 2:
                sources.append((fields[0], fields[1]))
    return sources


def main() -> int:
    ap = argparse.ArgumentParser(description=__doc__)
    ap.add_argument("--image", default="build/finte-x86_64.img")
    ap.add_argument("--device", required=True)
    ap.add_argument("--backup", default="")
    ap.add_argument("--yes", action="store_true")
    ap.add_argument("--dry-run", action="store_true")
    ap.add_argument("--force-file", action="store_true",
                    help="allow a regular file as the target (tests)")
    args = ap.parse_args()

    try:
        image = open(args.image, "rb").read()
    except OSError as e:
        print(f"install: cannot read image: {e}", file=sys.stderr)
        return 1
    if len(image) < 1024 * 1024:
        print("install: image is too small", file=sys.stderr)
        return 1

    try:
        st = os.stat(args.device)
    except OSError as e:
        print(f"install: cannot stat device: {e}", file=sys.stderr)
        return 1
    is_block = stat.S_ISBLK(st.st_mode)
    is_file = stat.S_ISREG(st.st_mode)
    if not is_block and not (is_file and args.force_file):
        print("install: target must be a block device (or --force-file)",
              file=sys.stderr)
        return 1

    if is_block:
        root = "/"
        try:
            root_src = subprocess.run(
                ["findmnt", "-no", "SOURCE", root], check=False,
                capture_output=True, text=True).stdout.strip()
        except OSError:
            root_src = ""
        for src, target in mounted_sources():
            if src == args.device or src.startswith(args.device + "p") or \
                    src.startswith(args.device + "1"):
                print(f"install: {args.device} is mounted at {target}",
                      file=sys.stderr)
                return 1
        if root_src and (root_src == args.device or
                         root_src.startswith(args.device)):
            print("install: refusing to overwrite the root device",
                  file=sys.stderr)
            return 1

    size = os.path.getsize(args.device) if is_file else device_size(args.device)
    if size < len(image):
        print(f"install: target has {size} bytes, image needs {len(image)}",
              file=sys.stderr)
        return 1

    print(f"install: {args.image} ({len(image)} bytes) -> {args.device}")
    print(f"install: target size {size} bytes; "
          f"{len(image)} bytes will be replaced")
    if args.dry_run:
        print("install: dry run, nothing written")
        return 0
    if not args.yes:
        print("Type INSTALL to continue: ", end="", flush=True)
        if sys.stdin.readline().strip() != "INSTALL":
            print("install: cancelled", file=sys.stderr)
            return 1

    if args.backup:
        with open(args.device, "rb") as f:
            old = f.read(len(image))
        with open(args.backup, "wb") as f:
            f.write(old)
            f.flush()
            os.fsync(f.fileno())
        print(f"install: boot-area backup -> {args.backup} ({len(old)} bytes)")

    fd = os.open(args.device, os.O_WRONLY)
    try:
        off = 0
        while off < len(image):
            n = os.write(fd, image[off:])
            if n <= 0:
                raise OSError("short write")
            off += n
        os.fsync(fd)
    except OSError as e:
        print(f"install: write failed: {e}", file=sys.stderr)
        return 1
    finally:
        os.close(fd)

    print("install: wrote the hybrid BIOS/UEFI image")
    print("install: boot from the USB device; Secure Boot must be disabled "
          "or the loader signed")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
