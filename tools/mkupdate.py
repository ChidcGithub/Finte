#!/usr/bin/env python3
"""Create one signed A/B update slot payload.

The output directory contains KERNEL.BIN, KERNEL.SIG, RAMDISK.BIN and
RAMDISK.SIG. Copy it into EFI/FINTE/A or EFI/FINTE/B on the ESP. The UEFI
loader verifies both signatures with the RSA public key compiled into the
loader.
"""
import argparse
import shutil
import subprocess
import sys
from pathlib import Path

KEY = "tools/update-test-key.pem"


def sign(key: str, src: Path, out: Path) -> None:
    subprocess.run(["openssl", "dgst", "-sha256", "-sign", key,
                    "-out", str(out), str(src)], check=True)


def main() -> int:
    ap = argparse.ArgumentParser(description=__doc__)
    ap.add_argument("--kernel", required=True)
    ap.add_argument("--ramdisk", required=True)
    ap.add_argument("--key", default=KEY)
    ap.add_argument("--out", required=True)
    args = ap.parse_args()

    kernel = Path(args.kernel)
    ramdisk = Path(args.ramdisk)
    out = Path(args.out)
    out.mkdir(parents=True, exist_ok=True)
    shutil.copyfile(kernel, out / "KERNEL.BIN")
    shutil.copyfile(ramdisk, out / "RAMDISK.BIN")
    sign(args.key, kernel, out / "KERNEL.SIG")
    sign(args.key, ramdisk, out / "RAMDISK.SIG")
    print(f"signed slot: {out} (kernel={kernel.stat().st_size}, "
          f"ramdisk={ramdisk.stat().st_size})")
    return 0


if __name__ == "__main__":
    sys.exit(main())
