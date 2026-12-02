#!/bin/bash
# FAT32 write test: create, append, rename, truncate, mkdir and unlink a raw
# FAT32 image, then validate it with fsck.fat.
set -u
cd "$(dirname "$0")/.." || exit 1
mkdir -p build

FINTE=./build/finte
IMG=build/fat-test.img
PART=hd0

rm -f "$IMG"
mkfs.vfat -C -F 32 -s 4 -n FINTE_FAT "$IMG" 262144 >/dev/null || exit 1
python3 - <<'PY'
with open('/tmp/fat-big.bin', 'wb') as f:
    f.write(bytes(range(256)) * 256)
PY

"$FINTE" disk "$IMG" put "$PART" /tmp/fat-big.bin BIG.BIN >/dev/null || exit 1
want=$(sha256sum /tmp/fat-big.bin | cut -d' ' -f1)
got=$("$FINTE" disk "$IMG" cat "$PART" BIG.BIN | sha256sum | cut -d' ' -f1)
if [ "$want" != "$got" ]; then
    echo "FAT big-file read-back mismatch"
    exit 1
fi

"$FINTE" disk "$IMG" write "$PART" HELLO.TXT hello-fat >/dev/null || exit 1
out=$("$FINTE" disk "$IMG" cat "$PART" HELLO.TXT)
if [ "$out" != "hello-fat" ]; then
    echo "FAT create/read failed: '$out'"
    exit 1
fi

"$FINTE" disk "$IMG" info "$PART" | grep -q "fstype=fat32" || exit 1
"$FINTE" disk "$IMG" mkdir "$PART" DIR1 || exit 1
"$FINTE" disk "$IMG" ls "$PART" | grep -q "DIR1/" || exit 1
"$FINTE" disk "$IMG" ls "$PART" | grep -q "HELLO.TXT" || exit 1
"$FINTE" disk "$IMG" write "$PART" DIR1/NOTE.TXT note >/dev/null || exit 1
out=$("$FINTE" disk "$IMG" cat "$PART" DIR1/NOTE.TXT)
if [ "$out" != "note" ]; then
    echo "FAT subdirectory write failed: '$out'"
    exit 1
fi

"$FINTE" disk "$IMG" mv "$PART" HELLO.TXT REN.TXT || exit 1
out=$("$FINTE" disk "$IMG" cat "$PART" REN.TXT)
if [ "$out" != "hello-fat" ]; then
    echo "FAT rename failed: '$out'"
    exit 1
fi
"$FINTE" disk "$IMG" truncate "$PART" REN.TXT 4 || exit 1
out=$("$FINTE" disk "$IMG" cat "$PART" REN.TXT)
if [ "$out" != "hell" ]; then
    echo "FAT truncate failed: '$out'"
    exit 1
fi

"$FINTE" disk "$IMG" rm "$PART" DIR1/NOTE.TXT || exit 1
"$FINTE" disk "$IMG" rm "$PART" DIR1 || exit 1
"$FINTE" disk "$IMG" rm "$PART" REN.TXT || exit 1
"$FINTE" disk "$IMG" rm "$PART" BIG.BIN || exit 1

if ! fsck.fat -n "$IMG" >build/fat-fsck.log 2>&1; then
    echo "fsck.fat failed:"
    cat build/fat-fsck.log
    exit 1
fi
if grep -q -E "Invalid|Fixing|ERRORS|contains errors|Bad" build/fat-fsck.log; then
    echo "fsck.fat reported problems:"
    cat build/fat-fsck.log
    exit 1
fi

echo "FAT32 write test: OK"
