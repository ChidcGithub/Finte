#!/usr/bin/env bash
# Build and launch Fresco Grand Prix in QEMU (UEFI GOP, WSLg/Linux desktop).
set -euo pipefail
here="$(cd "$(dirname "$0")" && pwd)"
root="$(cd "$here/../.." && pwd)"

make -C "$root" race-image

qemu="${QEMU:-qemu-system-x86_64}"
accel="tcg"
if [ -w /dev/kvm ]; then
    accel="kvm"
fi
display="${RACE_DISPLAY:-gtk}"

fw_code="${FINTE_OVMF_CODE:-}"
fw_vars="${FINTE_OVMF_VARS:-}"
if [ -n "$fw_code" ] || [ -n "$fw_vars" ]; then
    if [ -z "$fw_code" ] || [ -z "$fw_vars" ]; then
        echo "Set both FINTE_OVMF_CODE and FINTE_OVMF_VARS." >&2
        exit 1
    fi
else
    for pair in \
        "/usr/share/OVMF/OVMF_CODE_4M.fd /usr/share/OVMF/OVMF_VARS_4M.fd" \
        "/usr/share/OVMF/OVMF_CODE.fd /usr/share/OVMF/OVMF_VARS.fd" \
        "/usr/share/edk2/x64/OVMF_CODE.4m.fd /usr/share/edk2/x64/OVMF_VARS.4m.fd" \
        "/usr/share/edk2/x64/OVMF_CODE.fd /usr/share/edk2/x64/OVMF_VARS.fd" \
        "/usr/share/edk2-ovmf/x64/OVMF_CODE.fd /usr/share/edk2-ovmf/x64/OVMF_VARS.fd" \
        "/usr/share/ovmf/OVMF_CODE.fd /usr/share/ovmf/OVMF_VARS.fd"
    do
        set -- $pair
        if [ -f "$1" ] && [ -f "$2" ]; then
            fw_code="$1"
            fw_vars="$2"
            break
        fi
    done
fi
if [ -z "$fw_code" ] || [ -z "$fw_vars" ] || \
   [ ! -f "$fw_code" ] || [ ! -f "$fw_vars" ]; then
    echo "UEFI firmware (OVMF/edk2) not found." >&2
    echo "Install OVMF or set FINTE_OVMF_CODE and FINTE_OVMF_VARS." >&2
    exit 1
fi

stage_dir="$(mktemp -d "${TMPDIR:-/tmp}/finte-race.XXXXXX")"
trap 'rm -rf "$stage_dir"' EXIT
cp "$fw_vars" "$stage_dir/OVMF_VARS.fd"

echo "Fresco Grand Prix (Finte UEFI GOP, full colour): ENTER start, W/UP gas, S/DOWN brake,"
echo "A/D or arrows steer, SPACE handbrake, P auto demo, R restart, Q quit."
echo "Click inside the QEMU window first so it receives keyboard input."
args=(
    -accel "$accel" -m 256M -smp 2 -machine q35
    -name "Fresco Grand Prix" -display "$display"
    -serial none -monitor none -no-reboot -nic none
    -drive "if=pflash,format=raw,readonly=on,unit=0,file=$fw_code"
    -drive "if=pflash,format=raw,unit=1,file=$stage_dir/OVMF_VARS.fd"
    -drive "format=raw,file=$root/build/finte-race.img,if=ide,index=0,media=disk"
    -boot c -device isa-debug-exit,iobase=0xf4,iosize=0x04
)
if [ "$accel" = "kvm" ]; then
    args+=(-cpu host)
fi
set +e
"$qemu" "${args[@]}"
rc=$?
# isa-debug-exit reports kernel hal_exit() as exit status 33.
if [ "$rc" -eq 33 ]; then
    exit 0
fi
exit "$rc"
