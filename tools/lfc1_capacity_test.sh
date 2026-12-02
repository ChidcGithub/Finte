#!/bin/bash
# Build a 32 MiB lfc1 image with 10 MiB of file data. The old 8 MiB total
# data cap would reject this at mount; the current cap accepts it.
set -u
cd "$(dirname "$0")/.." || exit 1
mkdir -p build

SRC=build/lfc1-capacity-src
IMG=build/lfc1-capacity.img
FINTE=./build/finte

rm -rf "$SRC"
mkdir -p "$SRC"
python3 - "$SRC" <<'PY'
import sys
from pathlib import Path
root = Path(sys.argv[1])
for name in ("big1.bin", "big2.bin"):
    (root / name).write_bytes(bytes(range(256)) * 20480)  # 5 MiB
(root / "small.txt").write_text("capacity\n", encoding="ascii")
PY
python3 tools/mklfc1.py --source "$SRC" --out "$IMG" --label CAP \
    --size $((32 * 1024 * 1024)) >/dev/null || exit 1
python3 tools/lfc1ck.py "$IMG" >/dev/null || exit 1

want=$(sha256sum "$SRC/big1.bin" | cut -d' ' -f1)
got=$("$FINTE" disk "$IMG" cat hd0 big1.bin | sha256sum | cut -d' ' -f1)
if [ "$want" != "$got" ]; then
    echo "capacity image big-file read-back mismatch"
    exit 1
fi
"$FINTE" disk "$IMG" info hd0 | grep -q "fstype=lfc1" || exit 1

echo "lfc1 capacity test: OK"
