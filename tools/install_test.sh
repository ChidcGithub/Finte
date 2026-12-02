#!/bin/bash
# Exercise the installer against a regular file, including dry-run and backup.
set -u
cd "$(dirname "$0")/.." || exit 1
mkdir -p build
IMG=build/finte-x86_64.img
TARGET=build/install-target.img
BACKUP=build/install-backup.img

python3 - "$TARGET" <<'PY'
import sys
with open(sys.argv[1], "wb") as f:
    f.truncate(128 * 1024 * 1024)
PY

python3 tools/install_usb.py --image "$IMG" --device "$TARGET" \
    --force-file --dry-run >/dev/null || exit 1
python3 tools/install_usb.py --image "$IMG" --device "$TARGET" \
    --force-file --yes --backup "$BACKUP" >/dev/null || exit 1

python3 - "$IMG" "$TARGET" "$BACKUP" <<'PY'
import sys
img = open(sys.argv[1], "rb").read()
tar = open(sys.argv[2], "rb").read(len(img))
bak = open(sys.argv[3], "rb").read()
if tar != img:
    print("installer did not write the image")
    raise SystemExit(1)
if len(bak) != len(img) or any(bak):
    print("installer backup is not the original zeroed boot area")
    raise SystemExit(1)
PY

echo "installer test: OK"
