#!/bin/bash
# ext4 write test: create, append, overwrite, rename, truncate and unlink,
# then verify the volume with e2fsck.
set -u
cd "$(dirname "$0")/.." || exit 1
mkdir -p build

FINTE=./build/finte
SRC=build/disk-test.img
IMG=build/ext4-write.img
PART=hd0p2

if [ ! -f "$SRC" ]; then
    echo "missing $SRC (run make disk-image)"
    exit 1
fi
cp "$SRC" "$IMG"

python3 - <<'PY'
with open('/tmp/ext4-4k', 'wb') as f:
    f.write(bytes(range(256)) * 16)
with open('/tmp/ext4-50k', 'wb') as f:
    f.write(bytes(range(256)) * 200)
with open('/tmp/ext4-1m', 'wb') as f:
    f.write(bytes(range(256)) * 4096)
PY

check() {
    python3 - "$IMG" <<'PY'
import struct, sys
img = open(sys.argv[1], 'rb').read()
e = img[446 + 16:446 + 32]
start = struct.unpack_from('<I', e, 8)[0]
sectors = struct.unpack_from('<I', e, 12)[0]
open('build/ext4-write-part.img', 'wb').write(
    img[start * 512:(start + sectors) * 512])
PY
    if ! e2fsck -fn build/ext4-write-part.img >build/ext4-write-e2fsck.log 2>&1; then
        echo "e2fsck failed:"
        cat build/ext4-write-e2fsck.log
        exit 1
    fi
    if grep -q -E "WARNING|Fix\?|wrong" build/ext4-write-e2fsck.log; then
        echo "e2fsck reported problems:"
        cat build/ext4-write-e2fsck.log
        exit 1
    fi
}

hash_of() {
    sha256sum "$1" | cut -d' ' -f1
}

echo "== create and append"
"$FINTE" disk "$IMG" put "$PART" /tmp/ext4-4k four.bin >/dev/null || exit 1
"$FINTE" disk "$IMG" put "$PART" /tmp/ext4-50k fifty.bin >/dev/null || exit 1
"$FINTE" disk "$IMG" put "$PART" /tmp/ext4-1m one.bin >/dev/null || exit 1
for pair in "four.bin /tmp/ext4-4k" "fifty.bin /tmp/ext4-50k" \
            "one.bin /tmp/ext4-1m"; do
    set -- $pair
    want=$(hash_of "$2")
    got=$("$FINTE" disk "$IMG" cat "$PART" "$1" | sha256sum | cut -d' ' -f1)
    if [ "$want" != "$got" ]; then
        echo "$1 read-back mismatch"
        exit 1
    fi
done
check
echo "append: OK"

echo "== mkdir, write, rename"
"$FINTE" disk "$IMG" mkdir "$PART" docs2 || exit 1
"$FINTE" disk "$IMG" write "$PART" docs2/note.txt hello-ext4 || exit 1
"$FINTE" disk "$IMG" mv "$PART" docs2/note.txt docs2/moved.txt || exit 1
out=$("$FINTE" disk "$IMG" cat "$PART" docs2/moved.txt)
if [ "$out" != "hello-ext4" ]; then
    echo "renamed file read back as '$out'"
    exit 1
fi
"$FINTE" disk "$IMG" mv "$PART" docs2 renamed || exit 1
out=$("$FINTE" disk "$IMG" cat "$PART" renamed/moved.txt)
if [ "$out" != "hello-ext4" ]; then
    echo "renamed directory read back as '$out'"
    exit 1
fi
check
echo "rename: OK"

echo "== overwrite and truncate"
"$FINTE" disk "$IMG" put "$PART" /tmp/ext4-4k one.bin >/dev/null || exit 1
want=$(hash_of /tmp/ext4-4k)
got=$("$FINTE" disk "$IMG" cat "$PART" one.bin | sha256sum | cut -d' ' -f1)
if [ "$want" != "$got" ]; then
    echo "overwritten file mismatch"
    exit 1
fi
"$FINTE" disk "$IMG" truncate "$PART" one.bin 1000 || exit 1
n=$("$FINTE" disk "$IMG" cat "$PART" one.bin | wc -c)
if [ "$n" -ne 1000 ]; then
    echo "truncate left $n bytes"
    exit 1
fi
check
echo "overwrite/truncate: OK"

echo "== unlink"
"$FINTE" disk "$IMG" rm "$PART" renamed/moved.txt || exit 1
"$FINTE" disk "$IMG" rm "$PART" renamed || exit 1
"$FINTE" disk "$IMG" rm "$PART" fifty.bin || exit 1
check
echo "unlink: OK"

echo "== no metadata_csum volume"
rm -f /tmp/ext4-nocsum.img
mke2fs -F -q -t ext4 -b 4096 -O ^metadata_csum /tmp/ext4-nocsum.img 32M || exit 1
"$FINTE" disk /tmp/ext4-nocsum.img put hd0 /tmp/ext4-50k n.bin >/dev/null || exit 1
if ! e2fsck -fn /tmp/ext4-nocsum.img >build/ext4-nocsum.log 2>&1; then
    cat build/ext4-nocsum.log
    exit 1
fi
echo "no-csum: OK"

echo "== dirty journal refuses writes"
cp "$SRC" build/ext4-dirty.img
python3 - <<'PY'
import struct
img = bytearray(open('build/ext4-dirty.img', 'rb').read())
p = 18432 * 512
gd = img[p + 4096:p + 4096 + 64]
it = struct.unpack_from('<I', gd, 8)[0] | (struct.unpack_from('<I', gd, 40)[0] << 32)
raw = img[p + it * 4096 + 7 * 256:p + it * 4096 + 8 * 256]
ext = raw[0x28:0x28 + 60]
assert struct.unpack_from('<H', ext, 0)[0] == 0xF30A
entry = ext[12:24]
start = struct.unpack_from('<I', entry, 8)[0] | (struct.unpack_from('<H', entry, 6)[0] << 32)
j = p + start * 4096
img[j:j + 4] = struct.pack('>I', 0xC03B3998)
img[j + 28:j + 32] = struct.pack('>I', 1)
open('build/ext4-dirty.img', 'wb').write(img)
PY
if "$FINTE" disk build/ext4-dirty.img write "$PART" nope.txt no \
        >build/ext4-dirty.out 2>&1; then
    echo "write succeeded on a dirty journal"
    exit 1
fi
if ! grep -q "permission denied" build/ext4-dirty.out; then
    echo "unexpected dirty-journal error:"
    cat build/ext4-dirty.out
    exit 1
fi
"$FINTE" disk build/ext4-dirty.img cat "$PART" hello.txt |
    grep -q "hello from ext4" || exit 1
echo "dirty journal: refused"

echo "ext4 write test: OK"
