#!/bin/bash
# lfc1 v3 tests: redo replay of a lost data extent and online compaction.
set -u
cd "$(dirname "$0")/.." || exit 1
mkdir -p build

FINTE=./build/finte
DISK=build/lfc1-data.img
SRC=build/lfc1-data-src
LOCAL=build/lfc1-data-local.bin
PART=hd0p1
SIZE=$((8 * 1024 * 1024))

rm -rf "$SRC"
mkdir -p "$SRC"
printf 'keep me\n' >"$SRC/keep.txt"
python3 tools/mklfc1.py --source "$SRC" --out build/lfc1-data-part.img \
    --label DATA --size "$SIZE" >/dev/null || exit 1
python3 - "$DISK" build/lfc1-data-part.img "$SIZE" <<'PY'
import struct, sys
out, part, size = sys.argv[1], sys.argv[2], int(sys.argv[3])
start = 2048
sectors = size // 512
disk = bytearray((start + sectors) * 512)
off = 446
disk[off + 1] = 0xFE
disk[off + 2] = 0xFF
disk[off + 3] = 0xFF
disk[off + 4] = 0x4C
disk[off + 5] = 0xFE
disk[off + 6] = 0xFF
disk[off + 7] = 0xFF
struct.pack_into("<I", disk, off + 8, start)
struct.pack_into("<I", disk, off + 12, sectors)
disk[510] = 0x55
disk[511] = 0xAA
with open(part, "rb") as f:
    data = f.read()
disk[start * 512:start * 512 + len(data)] = data
with open(out, "wb") as f:
    f.write(disk)
PY

# 1 MiB of deterministic data, rewritten repeatedly. The volume is 8 MiB and
# each generation appends a copy, so the loop only finishes if compaction
# reclaims the dead generations.
python3 - "$LOCAL" <<'PY'
import sys
with open(sys.argv[1], "wb") as f:
    f.write(bytes(range(256)) * 4096)
PY

"$FINTE" disk "$DISK" put "$PART" "$LOCAL" big.bin >/dev/null || exit 1
want=$(sha256sum "$LOCAL" | cut -d' ' -f1)
got=$("$FINTE" disk "$DISK" cat "$PART" big.bin | sha256sum | cut -d' ' -f1)
if [ "$want" != "$got" ]; then
    echo "initial 1 MiB write did not read back"
    exit 1
fi

# Corrupt the checkpointed extent while keeping the committed superblock and
# the redo record. Mount must restore the extent from the journal.
cp "$DISK" build/lfc1-data-crash.img
python3 - build/lfc1-data-crash.img "$SIZE" <<'PY'
import struct, sys
path, size = sys.argv[1], int(sys.argv[2])
img = bytearray(open(path, "rb").read())
p = 2048 * 512
sb = img[p:p + 512]
jstart = struct.unpack_from("<I", sb, 96)[0]
rec = img[p + (jstart + 4) * 512:p + (jstart + 5) * 512]
magic, seq, target, count = struct.unpack_from("<IIII", rec, 0)
if magic != 0x314A444C or count != 1024 * 1024:
    print(f"unexpected data record magic={magic:#x} bytes={count}")
    raise SystemExit(1)
# A lost write: the superblock still points at this extent.
img[p + target * 512:p + target * 512 + count] = b"\0" * count
open(path, "wb").write(img)
PY
got=$("$FINTE" disk build/lfc1-data-crash.img cat "$PART" big.bin 2>&1 |
      sha256sum | cut -d' ' -f1)
if [ "$want" != "$got" ]; then
    echo "data journal did not replay a lost extent"
    exit 1
fi
python3 - build/lfc1-data-crash.img "$SIZE" <<'PY'
import struct, sys
img = open(sys.argv[1], "rb").read()
p = 2048 * 512
sb = img[p:p + 512]
jstart = struct.unpack_from("<I", sb, 96)[0]
rec = img[p + (jstart + 4) * 512:p + (jstart + 5) * 512]
if struct.unpack_from("<I", rec, 0)[0] != 0:
    print("replayed journal record was not retired")
    raise SystemExit(1)
PY
echo "data replay: OK"

# A damaged payload must be ignored instead of restoring garbage.
cp "$DISK" build/lfc1-data-torn.img
python3 - build/lfc1-data-torn.img "$SIZE" <<'PY'
import struct, sys
path, size = sys.argv[1], int(sys.argv[2])
img = bytearray(open(path, "rb").read())
p = 2048 * 512
sb = img[p:p + 512]
jstart = struct.unpack_from("<I", sb, 96)[0]
rec = img[p + (jstart + 4) * 512:p + (jstart + 5) * 512]
magic, seq, target, count = struct.unpack_from("<IIII", rec, 0)
img[p + target * 512:p + target * 512 + count] = b"\0" * count
j = p + (jstart + 5) * 512
img[j + count - 1] ^= 0xFF
open(path, "wb").write(img)
PY
out=$("$FINTE" disk build/lfc1-data-torn.img cat "$PART" big.bin 2>&1 | wc -c)
if [ "$out" -ne 1048576 ]; then
    echo "torn data journal changed the read length: $out"
    exit 1
fi
echo "torn data record: ignored"

# Rewrite the 1 MiB file many times. Sixteen MiB into an 8 MiB volume needs
# compaction to keep going.
cp "$DISK" build/lfc1-gc.img
prev=0
compacted=0
for i in $(seq 1 12); do
    python3 - "$LOCAL" "$i" <<'PY'
import sys
path, seed = sys.argv[1], int(sys.argv[2])
data = bytes(((i + seed * 17) & 0xFF) for i in range(256)) * 4096
data = data[:1024 * 1024]
with open(path, "wb") as f:
    f.write(data)
PY
    if ! "$FINTE" disk build/lfc1-gc.img put "$PART" "$LOCAL" big.bin \
            >build/lfc1-gc.out 2>&1; then
        echo "rewrite $i failed: $(cat build/lfc1-gc.out)"
        exit 1
    fi
    got=$("$FINTE" disk build/lfc1-gc.img cat "$PART" big.bin |
          sha256sum | cut -d' ' -f1)
    want=$(sha256sum "$LOCAL" | cut -d' ' -f1)
    if [ "$want" != "$got" ]; then
        echo "rewrite $i read back different data"
        exit 1
    fi
    read -r nf gen <<<"$(python3 - build/lfc1-gc.img <<'PY'
import struct, sys
img = open(sys.argv[1], "rb").read()
p = 2048 * 512
sb = img[p:p + 512]
print(struct.unpack_from("<I", sb, 84)[0],
      struct.unpack_from("<I", sb, 88)[0])
PY
)"
    if [ "$nf" -lt "$prev" ]; then
        compacted=1
    fi
    prev=$nf
done
if [ "$compacted" -ne 1 ]; then
    echo "compaction never moved the append cursor"
    exit 1
fi
echo "online compaction: OK"

python3 - build/lfc1-gc.img "$SIZE" <<'PY'
import struct, sys
img = open(sys.argv[1], "rb").read()
p = 2048 * 512
sb = img[p:p + 512]
start = struct.unpack_from("<I", sb, 24)[0]
jstart = struct.unpack_from("<I", sb, 96)[0]
next_free = struct.unpack_from("<I", sb, 84)[0]
if next_free < start or next_free >= jstart:
    print(f"append cursor outside the data area: {next_free}")
    raise SystemExit(1)
print(f"append cursor {next_free} < journal start {jstart}")
PY
python3 - build/lfc1-gc.img <<'PY'
import struct, sys
img = open(sys.argv[1], "rb").read()
start = 2048
with open("build/lfc1-gc-part.img", "wb") as f:
    f.write(img[start * 512:(start + 16384) * 512])
PY
python3 tools/lfc1ck.py build/lfc1-gc-part.img >/dev/null || exit 1

echo "lfc1 data journal and gc test: OK"
