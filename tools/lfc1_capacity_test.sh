#!/bin/bash
# Build a 64 MiB lfc1 image past the old 512-node/8 MiB/64 KiB limits:
# 2000 files (directory blob > 64 KiB), a 12 MiB file (old per-file cap),
# then repeatedly rewrite the large file and require online reuse/GC.
set -u
cd "$(dirname "$0")/.." || exit 1
mkdir -p build

SRC=build/lfc1-capacity-src
IMG=build/lfc1-capacity.img
LOCAL=build/lfc1-capacity-local.bin
FINTE=./build/finte
SIZE=$((64 * 1024 * 1024))

rm -rf "$SRC"
mkdir -p "$SRC"
python3 - "$SRC" <<'PY'
import sys
from pathlib import Path
root = Path(sys.argv[1])
for i in range(2000):
    (root / f"f{i:04d}.txt").write_text(f"file-{i}\n", encoding="ascii")
(root / "big.bin").write_bytes(bytes(range(256)) * (12 * 4096))
PY

python3 tools/mklfc1.py --source "$SRC" --out "$IMG" --label CAP \
    --size "$SIZE" >/dev/null || exit 1
python3 tools/lfc1ck.py "$IMG" >/dev/null || exit 1

want=$(sha256sum "$SRC/big.bin" | cut -d' ' -f1)
got=$("$FINTE" disk "$IMG" cat hd0 big.bin | sha256sum | cut -d' ' -f1)
if [ "$want" != "$got" ]; then
    echo "capacity image big-file read-back mismatch"
    exit 1
fi
"$FINTE" disk "$IMG" cat hd0 f1999.txt | grep -q 'file-1999' ||
    { echo "capacity image last small file mismatch"; exit 1; }
"$FINTE" disk "$IMG" info hd0 | grep -q "fstype=lfc1" || exit 1

entries=$("$FINTE" disk "$IMG" ls hd0 | wc -l)
if [ "$entries" -lt 2001 ]; then
    echo "capacity image lost entries: $entries"
    exit 1
fi

# Read free sectors and the big file's extent from a whole-disk image.
big_stat() {
    python3 - "$1" <<'PY'
import struct, sys
img = open(sys.argv[1], "rb").read()
sb = img[:512]
free = struct.unpack_from("<I", sb, 92)[0]
root, size = struct.unpack_from("<II", sb, 16)
blob = img[root * 512:root * 512 + size]
count = struct.unpack_from("<I", blob, 4)[0]
names = struct.unpack_from("<I", blob, 8)[0]
start = 0
for i in range(count):
    e = 16 + i * 32
    off = struct.unpack_from("<I", blob, e)[0]
    nlen = blob[e + 13]
    if blob[names + off:names + off + nlen] == b"big.bin":
        start = struct.unpack_from("<I", blob, e + 4)[0]
print(free, start)
PY
}

# The builder puts the root blob before data_start; the first runtime write
# relocates it into the data area. Warm up once, then require stable reuse.
"$FINTE" disk "$IMG" put hd0 "$SRC/big.bin" big.bin >/dev/null ||
    { echo "capacity warm-up rewrite failed"; exit 1; }
read -r free0 big0 <<<"$(big_stat "$IMG")"
if [ "$free0" -le 0 ]; then
    echo "capacity image has no free sectors"
    exit 1
fi

for i in 1 2 3; do
    python3 - "$LOCAL" "$i" <<'PY'
import sys
path, seed = sys.argv[1], int(sys.argv[2])
data = bytes((seed * 31 + i) & 0xFF for i in range(256)) * (12 * 4096)
with open(path, "wb") as f:
    f.write(data)
PY
    "$FINTE" disk "$IMG" put hd0 "$LOCAL" big.bin >/dev/null ||
        { echo "capacity rewrite $i failed"; exit 1; }
    got=$("$FINTE" disk "$IMG" cat hd0 big.bin | sha256sum | cut -d' ' -f1)
    want=$(sha256sum "$LOCAL" | cut -d' ' -f1)
    [ "$want" = "$got" ] || { echo "capacity rewrite $i mismatch"; exit 1; }
    read -r free big <<<"$(big_stat "$IMG")"
    if [ "$free" -lt $((free0 - 64)) ] || [ "$free" -gt $((free0 + 64)) ]; then
        echo "capacity rewrite $i changed free space: $free0 -> $free"
        exit 1
    fi
done

python3 tools/lfc1ck.py "$IMG" >/dev/null || exit 1

# Fragmentation: 40 one-MiB files, delete every other one, then write a
# 12 MiB file. No single gap is large enough, so sync must repack the tree.
FRAG=build/lfc1-frag.img
FSRC=build/lfc1-frag-src
rm -rf "$FSRC"
mkdir -p "$FSRC"
python3 - "$FSRC" <<'PY'
import sys
from pathlib import Path
root = Path(sys.argv[1])
for i in range(40):
    (root / f"chunk{i:02d}.bin").write_bytes(bytes([i]) * (1024 * 1024))
PY
python3 tools/mklfc1.py --source "$FSRC" --out "$FRAG" --label FRAG \
    --size "$SIZE" >/dev/null || exit 1
for i in $(seq 0 2 38); do
    "$FINTE" disk "$FRAG" rm hd0 "chunk$(printf '%02d' "$i").bin" \
        >/dev/null || { echo "fragmentation delete $i failed"; exit 1; }
done
python3 - "$LOCAL" <<'PY'
import sys
with open(sys.argv[1], "wb") as f:
    f.write(bytes(range(256)) * (12 * 4096))
PY
"$FINTE" disk "$FRAG" put hd0 "$LOCAL" large.bin >/dev/null ||
    { echo "fragmented large write failed"; exit 1; }
want=$(sha256sum "$LOCAL" | cut -d' ' -f1)
got=$("$FINTE" disk "$FRAG" cat hd0 large.bin | sha256sum | cut -d' ' -f1)
[ "$want" = "$got" ] || { echo "fragmented large write mismatch"; exit 1; }
python3 tools/lfc1ck.py "$FRAG" >/dev/null || exit 1
echo "fragmented compaction: OK"

echo "lfc1 capacity test: OK"
echo "entries=$entries free=$free0 big_extent=$big0"
