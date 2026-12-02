#!/bin/bash
# Host-side NTFS write test: create, rewrite, truncate, rename and unlink
# through the Finte block layer, then validate the partition with ntfsfix.
set -u
cd "$(dirname "$0")/.." || exit 1
mkdir -p build

IMG=build/ntfs-write.img
P3=build/ntfs-write-p3.img
SRC=build/ntfs-write-src.txt
FINTE=build/finte

python3 tools/mkdisk_test.py --out "$IMG" >/dev/null || exit 1
printf 'ntfs write test\n' > "$SRC"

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
if ntfsls "$P3" | grep -q 'ntfs-delete.txt'; then
    fail "unlinked file still in directory"
fi
if ntfsls "$P3" | grep -q 'ntfs-new.txt'; then
    fail "old name still in directory"
fi

echo "NTFS write test: OK"
grep -E 'processed successfully|big.bin|hello.txt|ntfs-renamed' \
    build/ntfs-write-fsck.log 2>/dev/null | head -5
