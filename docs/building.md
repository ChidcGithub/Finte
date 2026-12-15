# Building Finte

## Requirements

### Host simulator

- Linux or WSL: GCC (or Clang), GNU make, libc, `ucontext`.
- Windows: LLVM `clang-cl` and Visual Studio Build Tools with the C++ workload.
- No third-party libraries. The core uses compiler-provided headers and the
  host HAL uses the C runtime.

### Bootable image / kernel

- Linux/WSL x86_64 with GCC, GNU binutils (`ld`, `objcopy`), GNU make.
- `gcc -m32` support for the 32-bit bootloader assembly. No 32-bit libc is
  linked.
- Python 3 for the image/FAT32/initrd builders.
- QEMU `qemu-system-x86_64` for BIOS (`SeaBIOS`) and UEFI (`OVMF`) tests.
- LLVM `clang` + `lld-link` for the PE32+ UEFI loader.
- Optional `musl-tools` to regenerate the static-pie Linux test fixtures
  with `make linux-fixtures`; `make linux-test` uses the bundled copies.
- Optional arm64: `clang`, `aarch64-linux-gnu-ld` and
  `qemu-system-aarch64`.
- OVMF firmware files for `make qemu-uefi`:
  `/usr/share/OVMF/OVMF_CODE_4M.fd`, `OVMF_VARS_4M.fd`.

Ubuntu/WSL:

```bash
sudo apt install build-essential qemu-system ovmf clang lld \
  binutils-aarch64-linux-gnu qemu-system-arm
```

Build the arm64 QEMU `virt` image and run the core suite:

```bash
make arm64-test
```

The modern UEFI test also needs `lld-link` (from LLVM), `python3`, and `cp`.

## Targets

```bash
make all            # host simulator + build/finte.img
make host           # build/finte
make kernel         # build/kernel64.bin (flat kernel)
make kernel-elf     # optional Multiboot fallback (build/finte.elf)
make bootloader     # build/boot.bin + build/stage2.bin
make uefi           # build/uefi/BOOTX64.EFI + BOOTAA64.EFI
make user           # build native ring-3 apps/services incl. init/shell (packed)
make sdk            # assemble build/finte-sdk (ABI v1.0 headers/libs/linker/examples)
make sdk-test       # build SDK example for x86_64+aarch64 and run x86_64 QEMU probe
make initrd         # build/initrd.bin
make image          # build/finte.img (BIOS + UEFI USB image)
make images         # x86_64 + arm64 ISO and IMG release media
make iso            # both ISO images only
make test           # 32 extended self-tests (host)
make selfcheck      # startup POST/self-check suite (host)
make demo           # host-side native pipeline
make compat         # host-side Linux persona
make bench          # host microbenchmarks
make qemu           # BIOS boot, serial console (SMP=4 by default)
make qemu-uefi      # OVMF UEFI boot, serial console
make qemu-test      # BIOS CLI boot test
make qemu-uefi-test # UEFI CLI boot test
make abi-test       # x86_64 1-CPU fd/mmap/filemmap/cow-fork/waitpid/exec/signal/sigset/job/pgroup/alarm/cputime/fdtab/vm/cap/churn suite
make init-test      # dedicated image: boot directly into native init/service supervisor (no kernel shell)
make driver-test    # Q35+Intel VT-d+QEMU edu user-space driver host containment test
make nvme-test      # x86_64 UEFI polled NVMe read/write + lfc1 mount
make nvme-iommu-test # same NVMe read/write with the queues behind VT-d
make journal-test   # lfc1 journal replay, data redo, incremental reuse
make ext4-write-test # ext4 writes followed by e2fsck -fn
make ntfs-write-test # host NTFS writes followed by ntfsfix -n
make qemu-ntfs-write-test # booted-shell NTFS writes followed by ntfsfix -n
make fat-test       # FAT32 writes followed by fsck.fat -n
make net-test       # DHCP lease plus userland TCP/UDP over a PCI NIC
make net-iommu-test # same TCP exchange with the PCnet rings behind VT-d
make account-test   # named users, login, home dirs and isolation checks
make recovery-test  # UEFI loader falls back to KERNEL.BAK under OVMF
make update-test    # RSA-signed A/B slots; corrupt A rolls back to B
make iommu-test     # VT-d second-level mapping; blocked DMA to kernel memory
make install-test   # installer dry-run, write and boot-area backup
make capacity-test  # 2000 files, 12 MiB file, big directory, fragmentation
make linux-test     # hello/execve/pthread/fork+signal + getaddrinfo/UDP
make usersh-test    # boot native sh.elf, pipe ucat|wc > counts.txt, verify reboot
make aout-test      # original 1994 SLS 1.05 a.out echo/cal/hexdump binaries
make linux-fixtures # rebuild those fixtures with musl-gcc (optional)
make xhci-test      # x86_64 UEFI xHCI USB keyboard + USB storage
make xhci-iommu-test # same USB HID/storage test with xHCI behind VT-d
make arm64-test     # arm64 4-CPU MMU/GIC/timer/SMP + EL0 user/procs/ABI
make arm64-uefi-test # same arm64 checks under AAVMF
make arm64-smmu-test # arm64 DTB SMMUv3 discovery/probe + full suite
make arm64-driver-test # arm64 DTB SMMUv3 + PCIe edu DMA/fault/restart + wired event/GERROR IRQ geometry
make arm64-multi-smmu-test # two live dynamic SMMUv3 instances: dual probe + separate IRQ lines + edu DMA/fault/restart
make arm64-uefi-smmu-test # arm64 AAVMF ACPI GICv3 + IORT SMMUv3 probe
make arm64-uefi-driver-test # arm64 AAVMF ACPI MCFG/DSDT/IORT + SMMUv3/PCIe edu enforcement
make arm64-disk-test # arm64 virtio-mmio lfc1/ext4/NTFS (legacy + modern)
make arm64-uefi-disk-test # arm64 UEFI virtio disk boot
make clean
```

`SMP` defaults to 4 for `make qemu` / `make qemu-uefi`; override it with
`make qemu SMP=2`. The test scripts and the Windows GUI launcher also default
to 4 CPUs. `ACCEL` automatically uses KVM when `/dev/kvm` is writable and falls
back to TCG; override it with `make qemu ACCEL="-accel tcg"`.

The x86 kernel and user programs are built with `-march=x86-64 -mtune=generic`.
Keep that pin: some CI clang installations target x86-64-v3 and emit BMI2
instructions such as `shlx`, which the QEMU `qemu64` guest does not implement.

The image targets need Linux/WSL. The host simulator also builds natively on
Windows.

## Windows: WSL driver

`build.ps1` runs make inside WSL and preserves the exit code:

```powershell
.\build.ps1 -Target all
.\build.ps1 -Target image
.\build.ps1 -Target test
.\build.ps1 -Target qemu          # headless serial console
.\build.ps1 -Target gui           # windowed UEFI
.\build.ps1 -Target gui-bios      # windowed BIOS
.\build.ps1 -Target qemu-test
.\build.ps1 -Target qemu-uefi-test
```

`-Distro` defaults to `Ubuntu-26.04`; check `wsl -l -v` if your distribution has
another name.

## Windows: native host simulator

`build-win.bat` locates Visual Studio Build Tools, calls `vcvars64.bat`, and
builds with `clang-cl`:

```powershell
.\build-win.bat
.\build\finte.exe test
.\build\finte.exe selfcheck
.\build\finte.exe demo
.\build\finte.exe compat
.\build\finte.exe bench
```

The Windows host uses **Win32 fibers**; Linux uses **`ucontext`**. The core,
tests and ABI are identical.

## Image layout

`make image` creates a hybrid raw image:

```
LBA 0        own MBR boot sector
LBA 1..32    BIOS stage2 (CHS loader)
LBA 33       BIOS header
LBA 34..     flat kernel (BIOS copy)
...          ramdisk (BIOS copy)
LBA 2048..   EFI System Partition (FAT32)
               EFI/BOOT/BOOTX64.EFI
               EFI/FINTE/KERNEL.BIN
               EFI/FINTE/RAMDISK.BIN
```

- The kernel is linked at **64 MiB**.
- BIOS stage2 reads with CHS INT 13h one sector at a time, copies the kernel to
  64 MiB, builds a 1 GiB identity map with 2 MiB pages, and enters long mode.
- UEFI loader is a PE32+ application built with `clang` and `lld-link`. It reads
  the FAT32 ESP with `EFI_SIMPLE_FILE_SYSTEM_PROTOCOL`, allocates a 36 MiB
  kernel region at 64 MiB, reads the ramdisk, and fills `fboot_info` v1 with the
  UEFI memory map, ACPI pointer, ramdisk module and GOP framebuffer. It calls
  `ExitBootServices` and clears the firmware pointers.
- The x86 UEFI kernel uses native AHCI for SATA and PS/2/serial input after
  handoff. Firmware Block I/O and ConIn are no longer used by the current
  loader.
- The arm64 UEFI loader produces the same structure, passes it in `x0` with
  `FINTE_BOOT_MAGIC` in `x1`, and calls `ExitBootServices`.
- The ramdisk contains `init.elf` and `ipc.elf` (the isolated ring-3 processes)
in addition to the text
  files packed from `src/ramdisk/`.

## ISO and arm64 layout

`make images` adds:

```
build/finte-x86_64.img   copy of the hybrid finte.img
build/finte-x86_64.iso   El Torito BIOS image + EFI FAT16 ESP
build/finte-arm64.img    MBR + FAT16 ESP with BOOTAA64.EFI + KERNEL.ELF
build/finte-arm64.iso    El Torito EFI FAT16 ESP
```

- The x86_64 BIOS ISO entry is a 288 KiB hard-disk-emulation image with an MBR
  CHS geometry below the EBDA. The EFI entry is a 16 MiB FAT16 ESP; El Torito's
  16-bit sector count cannot hold the 64 MiB FAT32 USB image.
- The arm64 loader allocates the kernel's linked range at `0x40200000`, copies
  the ELF `PT_LOAD` segments, exits boot services and jumps to the entry point.
  It requires UEFI firmware (QEMU `virt` + AAVMF). The kernel derives platform
  addresses from ACPI/DTB (`src/platform/`) with QEMU virt defaults as fallback.
- The kernel uses its own VGA text console on BIOS and the GOP framebuffer on
  UEFI; serial is mirrored on COM1. Storage uses native ATA/AHCI and input uses
  PS/2/serial; the firmware-service path is inactive for current loaders.

## GUI

Use the Windows QEMU launcher:

```powershell
.\run-gui.ps1 -Mode uefi
.\run-gui.ps1 -Mode uefi -CPUs 4
.\run-gui.ps1 -Mode uefi -Accel whpx
.\run-gui.ps1 -Mode bios
.\run-gui.ps1 -Mode uefi -TestDisk
.\run-gui.ps1 -Mode uefi -FullScreen
```

`-Accel auto` (the default) probes WHPX and falls back to TCG. `-Accel tcg`
forces software emulation; `-Accel whpx` requires WHPX to be available.

`-TestDisk` builds `build/disk-test.img` if needed and attaches it as the
second disk (`hd1`).

The launcher rebuilds `build/finte.img`, stages it and OVMF under
`%LOCALAPPDATA%\FinteGUI` because QEMU for Windows cannot reliably open the
project path (it contains spaces and Chinese characters), and opens a QEMU
window. Click once inside the window to capture keyboard focus; the shell
accepts PS/2, serial and (on UEFI) xHCI boot-keyboard input. Firmware ConIn is
disabled by the current UEFI loader. `PageUp`/`PageDown`,
`Shift+Up/Down`, `Home`/`End` and the mouse wheel scroll the last 512 console
lines; typing returns to the prompt. `shutdown` exits QEMU.
WHPX is used automatically when available; install/enable **Windows Hypervisor
Platform** for hardware acceleration, otherwise the launcher falls back to TCG.
WHPX launches use the **SDL** frontend (GTK can stall before guest start on some
WHPX setups); TCG uses GTK. The launcher switches the SDL window to the US
keyboard layout so the Windows IME cannot consume letter keys. Direct PS/2 is
the default for low typing latency. The `-UsbKeyboard` switch is retained for
future native HID support but cannot reach the current post-`ExitBootServices`
kernel; use PS/2 or serial. QEMU diagnostics go to
`%LOCALAPPDATA%\FinteGUI\qemu.log`, so benign firmware and WHPX warnings do not
clutter the console.

## Write to USB

Use Rufus and choose **DD Image mode** for `build/finte.img`. See
[bootloader.md](bootloader.md) for Secure Boot/CSM details.

On Linux, the installer refuses mounted/root devices and saves the boot area:

```bash
python3 tools/install_usb.py --image build/finte-x86_64.img \
    --device /dev/sdX --backup finte-boot-backup.img
```

The UEFI loader checks `KERNEL.CRC` and falls back to `KERNEL.BAK` +
`RAMDISK.BAK` when the primary pair is missing or corrupt (`make
recovery-test`). The FNV manifest is an integrity check. Signed A/B update
slots use RSA-2048/SHA-256 signatures and are exercised by `make update-test`;
the loader itself is still unsigned.

**Target the USB device only.** Finte does not install itself. Mounted lfc1,
ext4, FAT32 and NTFS partitions are writable with the limits in
[disk.md](disk.md); NTFS grows files through multiple allocated non-resident
runs and creates directories with a resident index root.

## QEMU

BIOS:

```bash
make qemu
# or
qemu-system-x86_64 -m 256M \
  -drive format=raw,file=build/finte.img,if=ide,index=0,media=disk \
  -boot c -display none -serial stdio -monitor none -no-reboot
```

UEFI:

```bash
make qemu-uefi
```

The UEFI target copies `OVMF_VARS_4M.fd` to `build/OVMF_VARS.fd` and uses the
read-only OVMF code image. It boots the same `finte.img` through the FAT32 ESP.

## Disk tests

`make disk-test` builds a 64 MiB MBR test disk with lfc1, ext4 and NTFS
partitions, then reads all three through the host simulator. It needs
`mkfs.ext4` and the `ntfs-3g` tools (`mkntfs`, `ntfscp`).

```bash
make disk-test
make qemu-disk-test       # BIOS / ATA PIO
make qemu-uefi-disk-test  # UEFI / AHCI
make qemu-uefi-disk-iommu-test # UEFI / AHCI through VT-d
```

The QEMU targets attach `build/disk-test.img` as the second IDE/SATA disk and
mount `hd1p1` (lfc1), `hd1p2` (ext4) and `hd1p3` (NTFS) in turn. The lfc1
partition is writable; `write`, `mkdir`, `cp` and `sync` are exercised there.

Writable lfc1 is covered by AHCI and NVMe tests. The x86 UEFI loader exits boot
services, so firmware Block I/O is unavailable after handoff; storage uses the
native AHCI and polled NVMe drivers. Use `make nvme-test` for the dedicated
NVMe mount/read/write check.

## Startup checks

Before the shell starts, the kernel runs:

- boot protocol (`custom BIOS loader` / `custom UEFI loader` / Multiboot fallback)
- boot info magic and ramdisk bounds
- long mode: PE/PG, PAE, LME/LMA
- GDT/CS validity
- IDT with 32 exception gates, timer and reschedule gates, and an `int 0x80` gate
- 64 MiB kernel mapping
- monotonic TSC
- page-aligned, writable heap
- shared core self-check: 9 sections, 435 checks

Any failure prints the failing check/section and halts. The shell is only
started after `startup: PASS`.

## Troubleshooting

**UEFI boot fails at `kernel allocation at 64 MiB`**  
The firmware does not have a free 36 MiB contiguous region at 64 MiB. QEMU/OVMF
works. Some firmware reserves that area; the kernel is linked at 64 MiB, so the
loader must allocate exactly there.

**UEFI boot works in QEMU but the laptop screen stays blank**  
Check the serial log for `UEFI: gop mode` and `fb`. If GOP is absent or has an
unsupported format, the kernel falls back to serial. The loader prints its
status through ConOut before handoff.

**Keyboard does not respond**  
Click once inside the QEMU window to capture keyboard focus. If it still does
not respond, rebuild the image (`run-gui.ps1` does this automatically); an older
image could starve the PS/2 path when no serial backend exists. Both UEFI
loaders exit boot services, so firmware ConIn is unavailable. The runtime uses
direct i8042/PS/2 polling and serial; BIOS builds also use PS/2 and serial.

**`qemu: Failed to get "write" lock`**  
Another QEMU instance still has `build/finte.img` open. Close it; do not run the
BIOS and UEFI tests concurrently.

**Disk test fails building the image**  
Install `ntfs-3g` (for `mkntfs`/`ntfscp`) and `e2fsprogs` (for `mkfs.ext4`).
The host disk test skips no steps: all three filesystems must build.

**Secure Boot rejects `BOOTX64.EFI`**  
The default build is unsigned. Enroll the production certificate in the
firmware `db` and sign with `make sign-loader` (see
[bootloader.md](bootloader.md#signing-the-uefi-loader)), or disable Secure
Boot.

**`make clean` says `Permission denied` on `/mnt/d/.../build`**  
A Windows process is holding the directory. Close QEMU/editors or remove
`build` from Windows.

## Test matrix

- WSL Ubuntu 26.04 / GCC 15 / QEMU 10.2 SeaBIOS: 32 host tests, BIOS CLI boot
  test, boot protocol v1 with E820 and ramdisk module, kernel POST, USB
  mass-storage boot, VGA screenshot, PS/2 keyboard, timer preemption
  (`preempt=OK`), ring-3 `user`/`procs`, 4-CPU SMP boot.
- 4-CPU scheduler: `selfcheck` 435/435, `demo`, `preempt`, `compat`, `smp`,
  `procs`; AP LAPIC ticks and context switches advance.
- 3-strike watchdog: `watchdog test` ×3 prints a panic and powers off;
  `selfcheck` and the expected `procs` fault leave 0 strikes.
- Host disk manager: lfc1/ext4/NTFS on a three-partition MBR image, nested
  directories, 20 KiB/40 KiB read checksums, GPT listing and reads.
- Writable lfc1: create, write, mkdir, cp, sync, umount, remount and read back;
  `lfc1ck.py` validation and `--compact`; crash journal replay and torn-record
  rejection, data-extent replay, torn redo records and incremental space reuse
  via `make journal-test`.
- BIOS disk manager: ATA PIO, MBR, mount/read/fsinfo/umount for lfc1, ext4 and
  NTFS from `hd1`; writable lfc1.
- WSL Ubuntu 26.04 / OVMF 2025.11: UEFI CLI boot test, boot protocol v1 with
  UEFI memory map/ACPI/ramdisk module, `fw=0` after `ExitBootServices`, GOP
  1280x800 framebuffer, PS/2 and serial input, timer preemption, ring-3
  `user`/`procs`, 4-CPU SMP, screenshot.
- UEFI disk manager: AHCI, MBR, mount/read/fsinfo/umount for lfc1, ext4 and
  NTFS from `hd1`; writable lfc1.
- x86_64 process ABI: 1 CPU, a dynamic fd table with shared open-file
  descriptions, dup/dup2/fcntl(F_DUPFD), demand-paged anonymous and
  file-backed private mmap, mincore, MADV_PAGEOUT and raw-block swap,
  copy-on-write fork with fd inheritance, blocking waitpid with status/reaping,
  exec preserving non-CLOEXEC fds, SIGUSR1 delivery, per-Thread signal
  masks/altstacks with process-wide pending sets/default actions,
  SIGSTOP/SIGCONT job control with waitpid
  WUNTRACED/WCONTINUED, process groups with setpgid/getpgrp and group
  kill/waitpid, SIGALRM and CPU-time interval timers,
  user-to-user cap transfer, service registry, ET_DYN shared-object load,
  churn with PMM stability, blocked-flow abort and RX/RW-NX PTE checks.
- arm64 direct QEMU `virt`: MMU identity translations, GICv2 timer ticks,
  4-CPU PSCI startup, per-CPU flow hits, EL0 `init.elf`, the four-process
  `procs` IPC/preemption/fault demo, the same process ABI suite on 4 CPUs and
  435 core checks.
- arm64 AAVMF: boot protocol v1, memory map/ACPI, PMM, the same MMU/GIC/SMP/EL0
  checks, stable PMM teardown, ISO and IMG boot.
- arm64 virtio disk: legacy v1 and modern v2 virtio-mmio transports, lfc1/ext4/
  NTFS reads from `hd0p1`/`p2`/`p3`, direct and AAVMF.
- Windows 11 QEMU GTK GUI: UEFI boot, 1280x800 window, PS/2/serial shell.
- Windows 11 QEMU + WHPX: 4-CPU boot, UEFI disk write/read, real keyboard
  input, `preempt` ~135 ms (vs ~397 ms TCG).
- Windows 11 / clang-cl 23 / MSVC Build Tools: native host build, 24 tests,
  self-check, demo, compat, benchmark.

Physical laptop validation is still pending; the image is built for both BIOS
and UEFI USB boot.
