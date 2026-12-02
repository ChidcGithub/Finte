#!/bin/bash
# Host-side NTFS write test: create, rewrite, truncate, rename and unlink
# resident and non-resident files, then validate with ntfsfix and ntfs-3g.
set -u
cd "$(dirname "$0")/.." || exit 1
mkdir -p build

IMG=build/ntfs-write.img
P3=build/ntfs-write-p3.img
SRC=build/ntfs-write-src.txt
BIG=build/ntfs-write-big.bin
FINTE=build/finte

python3 tools/mkdisk_test.py --out "$IMG" >/dev/null || exit 1
printf 'ntfs write test\n' > "$SRC"
python3 - "$BIG" <<'PY'
import sys

with open(sys.argv[1], "wb") as f:
    f.write(bytes(range(256)) * 400)
PY

fail() {
    echo "NTFS write test: $1"
    exit 1
}

"$FINTE" disk "$IMG" put hd0p3 "$SRC" ntfs-new.txt >/dev/null ||
    fail "create failed"
"$FINTE" disk "$IMG" cat hd0p3 ntfs-new.txt | grep -q 'ntfs write test' ||
    fail "created data mismatch"
"$FINTE" disk "$IMG" mv hd0p3 ntfs-new.txt ntfs-renamed.txt >/dev/null ||
    fail "rename failed"
"$FINTE" disk "$IMG" cat hd0p3 ntfs-renamed.txt | grep -q 'ntfs write test' ||
    fail "renamed data mismatch"
"$FINTE" disk "$IMG" write hd0p3 hello.txt short >/dev/null ||
    fail "rewrite failed"
"$FINTE" disk "$IMG" cat hd0p3 hello.txt | grep -q '^short$' ||
    fail "rewritten data mismatch"
"$FINTE" disk "$IMG" truncate hd0p3 hello.txt 0 >/dev/null ||
    fail "truncate failed"
"$FINTE" disk "$IMG" stat hd0p3 hello.txt | grep -q '0 bytes' ||
    fail "truncated size is not zero"
"$FINTE" disk "$IMG" put hd0p3 "$SRC" ntfs-delete.txt >/dev/null ||
    fail "delete fixture create failed"
"$FINTE" disk "$IMG" rm hd0p3 ntfs-delete.txt >/dev/null ||
    fail "unlink failed"
if "$FINTE" disk "$IMG" cat hd0p3 ntfs-delete.txt >/dev/null 2>&1; then
    fail "unlinked file is still readable"
fi

"$FINTE" disk "$IMG" put hd0p3 "$BIG" big-new.bin >/dev/null ||
    fail "non-resident create failed"
want=$(sha256sum "$BIG" | cut -d' ' -f1)
got=$("$FINTE" disk "$IMG" cat hd0p3 big-new.bin | sha256sum | cut -d' ' -f1)
[ "$want" = "$got" ] || fail "non-resident data mismatch"
"$FINTE" disk "$IMG" mv hd0p3 big-new.bin big-renamed.bin >/dev/null ||
    fail "non-resident rename failed"
got=$("$FINTE" disk "$IMG" cat hd0p3 big-renamed.bin | sha256sum | cut -d' ' -f1)
[ "$want" = "$got" ] || fail "renamed non-resident data mismatch"
"$FINTE" disk "$IMG" put hd0p3 "$BIG" big-trunc.bin >/dev/null ||
    fail "truncate fixture create failed"
"$FINTE" disk "$IMG" truncate hd0p3 big-trunc.bin 0 >/dev/null ||
    fail "non-resident truncate failed"
"$FINTE" disk "$IMG" stat hd0p3 big-trunc.bin | grep -q '0 bytes' ||
    fail "truncated non-resident size is not zero"
"$FINTE" disk "$IMG" rm hd0p3 big.bin >/dev/null ||
    fail "non-resident unlink failed"

python3 - "$IMG" "$P3" <<'PY'
import struct
import sys

data = open(sys.argv[1], "rb").read()
entry = 446 + 16 * 2
start = struct.unpack_from("<I", data, entry + 8)[0]
count = struct.unpack_from("<I", data, entry + 12)[0]
open(sys.argv[2], "wb").write(data[start * 512:(start + count) * 512])
PY

if ! ntfsfix -n "$P3" >build/ntfs-write-fsck.log 2>&1; then
    echo "NTFS write test: ntfsfix failed"
    cat build/ntfs-write-fsck.log
    exit 1
fi
if ! grep -q 'processed successfully' build/ntfs-write-fsck.log; then
    echo "NTFS write test: ntfsfix did not report success"
    cat build/ntfs-write-fsck.log
    exit 1
fi
ntfsls "$P3" | grep -q 'ntfs-renamed.txt' ||
    fail "renamed file missing from directory"
ntfscat "$P3" ntfs-renamed.txt | grep -q 'ntfs write test' ||
    fail "renamed file content mismatch after fsck"
ntfsls "$P3" | grep -q 'big-renamed.bin' ||
    fail "non-resident file missing after fsck"
got=$(ntfscat "$P3" big-renamed.bin | sha256sum | cut -d' ' -f1)
[ "$want" = "$got" ] || fail "non-resident data mismatch after fsck"
if ntfsls "$P3" | grep -q 'ntfs-delete.txt'; then
    fail "unlinked file still in directory"
fi
if ntfsls "$P3" | grep -q 'big.bin'; then
    fail "unlinked non-resident file still in directory"
fi

if command -v ntfs-3g >/dev/null 2>&1 && [ -e /dev/fuse ]; then
    MNT=build/ntfs-write-mnt
    mkdir -p "$MNT"
    if ntfs-3g "$P3" "$MNT" 2>/dev/null; then
        got=$(sha256sum "$MNT/big-renamed.bin" | cut -d' ' -f1)
        [ "$want" = "$got" ] || fail "ntfs-3g data mismatch"
        grep -q 'ntfs write test' "$MNT/ntfs-renamed.txt" ||
            fail "ntfs-3g resident data mismatch"
        umount "$MNT" || fail "ntfs-3g unmount failed"
    fi
fi

echo "NTFS write test: OK"
grep -E 'processed successfully' build/ntfs-write-fsck.log | head -1
