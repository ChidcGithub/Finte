#!/bin/bash
# Compile an SDK example using only the packaged SDK headers/archive/linker
# script (no in-tree include paths), for both x86_64 and aarch64.
set -eu
cd "$(dirname "$0")/.." || exit 1
SDK=${SDK:-build/finte-sdk}
SRC=${SRC:-sdk/examples/abi_probe.c}
OUT_X86=${OUT_X86:-build/sdk_probe.elf}
OUT_ARM64=${OUT_ARM64:-build/sdk_probe_arm64.elf}

if [ ! -f "$SDK/manifest.json" ] || [ ! -f "$SDK/lib/libfinte-x86_64.a" ] ||
   [ ! -f "$SDK/lib/libfinte-aarch64.a" ]; then
    echo "SDK tree missing or incomplete: $SDK" >&2
    exit 1
fi

cc -m64 -march=x86-64 -mtune=generic -std=c11 -O2 -ffreestanding \
    -fno-builtin -fno-pic -fno-asynchronous-unwind-tables \
    -fno-unwind-tables -fno-pie -fno-stack-protector \
    -ffunction-sections -fdata-sections -mno-red-zone -mno-sse -mno-sse2 \
    -mcmodel=large -Wall -Wextra -Werror -I"$SDK/include" \
    -c "$SRC" -o build/sdk_probe_x86.o
ld -m elf_x86_64 -s --gc-sections -z max-page-size=0x10 \
    -T "$SDK/linker/user.ld" -o "$OUT_X86" build/sdk_probe_x86.o \
    "$SDK/lib/libfinte-x86_64.a"

clang --target=aarch64-none-elf -std=c11 -O2 -ffreestanding \
    -fno-builtin -fno-pic -fno-pie -fno-stack-protector \
    -fno-unwind-tables -fno-asynchronous-unwind-tables \
    -mno-outline-atomics -mgeneral-regs-only -mstrict-align \
    -ffunction-sections -fdata-sections -Wall -Wextra -Werror \
    -I"$SDK/include" -c "$SRC" -o build/sdk_probe_arm64.o
aarch64-linux-gnu-ld -s -T "$SDK/linker/user_arm64.ld" \
    -o "$OUT_ARM64" build/sdk_probe_arm64.o "$SDK/lib/libfinte-aarch64.a"

echo "SDK app: built $OUT_X86 and $OUT_ARM64"
