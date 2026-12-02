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
FRAG_A=build/ntfs-write-a.bin
FRAG_B=build/ntfs-write-b.bin
FRAG_C=build/ntfs-write-c.bin
FINTE=build/finte

python3 tools/mkdisk_test.py --out "$IMG" >/dev/null || exit 1
printf 'ntfs write test\n' > "$SRC"
python3 - "$BIG" "$FRAG_A" "$FRAG_B" "$FRAG_C" <<'PY'
import sys

data = bytes(range(256)) * 400
open(sys.argv[1], "wb").write(data)
open(sys.argv[2], "wb").write(data[:49152])
open(sys.argv[3], "wb").write(data[:49152])
open(sys.argv[4], "wb").write(data[:98304])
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

"$FINTE" disk "$IMG" mkdir hd0p3 ntfs-dir >/dev/null ||
    fail "directory create failed"
"$FINTE" disk "$IMG" put hd0p3 "$SRC" ntfs-dir/child.txt >/dev/null ||
    fail "file create inside directory failed"
"$FINTE" disk "$IMG" cat hd0p3 ntfs-dir/child.txt |
    grep -q 'ntfs write test' || fail "directory child data mismatch"
"$FINTE" disk "$IMG" mkdir hd0p3 ntfs-dir/sub >/dev/null ||
    fail "nested directory create failed"
"$FINTE" disk "$IMG" put hd0p3 "$BIG" ntfs-dir/sub/deep.bin >/dev/null ||
    fail "nested file create failed"
got=$("$FINTE" disk "$IMG" cat hd0p3 ntfs-dir/sub/deep.bin |
      sha256sum | cut -d' ' -f1)
[ "$want" = "$got" ] || fail "nested file data mismatch"

"$FINTE" disk "$IMG" mkdir hd0p3 growdir >/dev/null ||
    fail "grow directory create failed"
for i in 1 2 3 4 5 6 7 8; do
    "$FINTE" disk "$IMG" put hd0p3 "$SRC" "growdir/g$i.txt" >/dev/null ||
        fail "grow directory file $i failed"
done
"$FINTE" disk "$IMG" mv hd0p3 growdir growdir2 >/dev/null ||
    fail "directory rename failed"
"$FINTE" disk "$IMG" cat hd0p3 growdir2/g8.txt |
    grep -q 'ntfs write test' || fail "renamed directory child mismatch"
if "$FINTE" disk "$IMG" rm hd0p3 growdir2 >/dev/null 2>&1; then
    fail "non-empty directory unlink unexpectedly succeeded"
fi
"$FINTE" disk "$IMG" mkdir hd0p3 emptydir >/dev/null ||
    fail "empty directory create failed"
"$FINTE" disk "$IMG" mv hd0p3 emptydir emptyrenamed >/dev/null ||
    fail "empty directory rename failed"
"$FINTE" disk "$IMG" rm hd0p3 emptyrenamed >/dev/null ||
    fail "empty directory unlink failed"

"$FINTE" disk "$IMG" put hd0p3 "$FRAG_A" frag-a.bin >/dev/null ||
    fail "fragment fixture A failed"
"$FINTE" disk "$IMG" put hd0p3 "$FRAG_B" frag-b.bin >/dev/null ||
    fail "fragment fixture B failed"
"$FINTE" disk "$IMG" rm hd0p3 frag-a.bin >/dev/null ||
    fail "fragment fixture A unlink failed"
"$FINTE" disk "$IMG" put hd0p3 "$FRAG_C" frag-c.bin >/dev/null ||
    fail "fragmented allocation failed"
want_frag=$(sha256sum "$FRAG_C" | cut -d' ' -f1)
got=$("$FINTE" disk "$IMG" cat hd0p3 frag-c.bin | sha256sum |
      cut -d' ' -f1)
[ "$want_frag" = "$got" ] || fail "fragmented file data mismatch"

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
ntfsls -p /ntfs-dir "$P3" | grep -q 'child.txt' ||
    fail "directory child missing after fsck"
ntfsls -p /ntfs-dir/sub "$P3" | grep -q 'deep.bin' ||
    fail "nested directory file missing after fsck"
ntfscat "$P3" ntfs-dir/child.txt | grep -q 'ntfs write test' ||
    fail "directory child content mismatch"
got=$(ntfscat "$P3" ntfs-dir/sub/deep.bin | sha256sum | cut -d' ' -f1)
[ "$want" = "$got" ] || fail "nested file content mismatch after fsck"
ntfsls -p /growdir2 "$P3" | grep -q 'g8.txt' ||
    fail "grown directory missing after fsck"
ntfscat "$P3" growdir2/g8.txt | grep -q 'ntfs write test' ||
    fail "grown directory child mismatch after fsck"
if ntfsls "$P3" | grep -q 'emptyrenamed'; then
    fail "unlinked empty directory still present"
fi
got=$(ntfscat "$P3" frag-c.bin | sha256sum | cut -d' ' -f1)
[ "$want_frag" = "$got" ] || fail "fragmented file content mismatch"
if command -v ntfscluster >/dev/null 2>&1; then
    runs=$(ntfscluster -F frag-c.bin "$P3" |
           grep -cE '^ +[0-9]+ +[0-9]+ +[0-9]+$')
    [ "$runs" -ge 2 ] || fail "fragmented file did not use multiple runs"
fi

if command -v ntfs-3g >/dev/null 2>&1 && [ -e /dev/fuse ]; then
    MNT=build/ntfs-write-mnt
    mkdir -p "$MNT"
    if ntfs-3g "$P3" "$MNT" 2>/dev/null; then
        got=$(sha256sum "$MNT/big-renamed.bin" | cut -d' ' -f1)
        [ "$want" = "$got" ] || fail "ntfs-3g data mismatch"
        grep -q 'ntfs write test' "$MNT/ntfs-renamed.txt" ||
            fail "ntfs-3g resident data mismatch"
        grep -q 'ntfs write test' "$MNT/ntfs-dir/child.txt" ||
            fail "ntfs-3g directory child mismatch"
        got=$(sha256sum "$MNT/ntfs-dir/sub/deep.bin" | cut -d' ' -f1)
        [ "$want" = "$got" ] || fail "ntfs-3g nested data mismatch"
        got=$(sha256sum "$MNT/frag-c.bin" | cut -d' ' -f1)
        [ "$want_frag" = "$got" ] || fail "ntfs-3g fragmented data mismatch"
        grep -q 'ntfs write test' "$MNT/growdir2/g1.txt" ||
            fail "ntfs-3g grown directory mismatch"
        umount "$MNT" || fail "ntfs-3g unmount failed"
    fi
fi

for i in 1 2 3 4 5 6 7 8; do
    "$FINTE" disk "$IMG" rm hd0p3 "growdir2/g$i.txt" >/dev/null ||
        fail "grown directory child unlink failed"
done
"$FINTE" disk "$IMG" rm hd0p3 growdir2 >/dev/null ||
    fail "grown directory unlink failed"
python3 - "$IMG" "$P3" <<'PY'
import struct
import sys

data = open(sys.argv[1], "rb").read()
entry = 446 + 16 * 2
start = struct.unpack_from("<I", data, entry + 8)[0]
count = struct.unpack_from("<I", data, entry + 12)[0]
open(sys.argv[2], "wb").write(data[start * 512:(start + count) * 512])
PY
if ! ntfsfix -n "$P3" >build/ntfs-write-fsck2.log 2>&1 ||
   ! grep -q 'processed successfully' build/ntfs-write-fsck2.log; then
    echo "NTFS write test: ntfsfix failed after directory unlink"
    cat build/ntfs-write-fsck2.log
    exit 1
fi
if ntfsls "$P3" | grep -q 'growdir2'; then
    fail "unlinked grown directory still present"
fi

echo "NTFS write test: OK"
grep -E 'processed successfully' build/ntfs-write-fsck.log | head -1
