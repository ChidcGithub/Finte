# arm64 port

> **Status:** Partial — builds and boots under QEMU `virt` (direct ELF and
> AAVMF UEFI), produces boot protocol v1, discovers its platform from Device
> Tree or ACPI (bounded FDT + ACPI MADT/SPCR/MCFG/IORT/DSDT-resource parsers
> in `src/platform/`), supports GICv2 and GICv3 including a minimal wired SPI
> registration path for kernel drivers, generic timer IRQs, PSCI over HVC/SMC,
> per-CPU state, 4-CPU scheduling, EL0 user processes with `svc #0`, and
> legacy/modern virtio-mmio block devices enumerated from platform discovery.
> SMMUv3 discovery/probe (DTB and ACPI IORT), root-complex ID mappings, sparse
> two-level stream tables (8..20-bit SID), stage-2 domains (39-bit IPA,
> dynamic tables, explicit teardown), wired SPI event/PRI/SYNC/GERROR line
> discovery, GERROR and shared-interrupt handling with polling fallback, and
> device-manager DMA-window enforcement are implemented and QEMU-tested on
> both direct DTB (`make arm64-driver-test`, `make arm64-multi-smmu-test`) and
> AAVMF/ACPI (`make arm64-uefi-driver-test`) PCIe `edu` paths. Physical >4 GiB
> device DMA, MSI/ITS (QEMU's SMMUv3 model exposes wired IRQ lines only),
> wider-SID hardware and physical-hardware validation remain open.
>
> **Scope:** AArch64-specific boot, CPU, memory and interrupt mechanisms,
> plus the arm64 platform discovery snapshot in `src/include/finte/platform.h`.
> Shared semantics are in the concept and kernel documents.

## 1. Platform layer and discovery (T5.3)

Platform discovery is separated from the CPU HAL and core:

- `src/include/finte/platform.h` defines the fixed `fplatform_info_t`
  snapshot: source bits (`DEFAULT`/`FDT`/`ACPI`), GIC version and bases
  (GICD/GICC or GICD/GICR + redistributor stride), timer/IPI hwirqs, CPU
  count, UART base/size, RAM base/size, PSCI method/function IDs, up to 32
  discovered `virtio,mmio` transports, up to four SMMUv3 instances (base,
  size, discovery source, event/PRI/SYNC/GERROR IRQs, probed IDR0/IDR1/IDR5),
  up to eight
  PCIe `iommu-map` entries (input/output/length and resolved SMMU index),
  PCIe ECAM/MMIO/bus ranges and model.
- `src/platform/fdt.c` is a bounded FDT walker (header/struct/strings
  bounds, bounded node stack, depth limit) parsing `memory`, `arm,pl011`,
  `arm,gic-v3`, `arm,gic-400`/`arm,cortex-a15-gic`, `arm,smmu-v3`
  (+phandle, up to four wired SPI lines in EVTQ/PRIQ/CMD_SYNC/GERROR order),
  `pci-host-ecam-generic` (reg/ranges and a bounded list of iommu-map
  tuples), `virtio,mmio`, `arm,armv8-timer` interrupts, PSCI
  `method`/`cpu_on`/`system_off`, CPU nodes and root
  `#address-cells`/`#size-cells`. PCIe iommu-map phandles are resolved to
  SMMU indices after the walk; mappings referencing unknown phandles are
  dropped so claims fail closed.
- `src/platform/acpi.c` validates the RSDP checksums/revision and walks
  XSDT/RSDT tables with length/checksum bounds: MADT (GICD/GICC/GICR/CPU
  entries), SPCR (ARM PL011 GAS), MCFG (segment-0 ECAM base/size/bus range),
  IORT (multiple SMMUv3 nodes with base plus event/PRI/GERROR/CMD_SYNC GSIVs
  when present and root-complex ID mappings resolved to SMMU indices), and
  FADT/DSDT with a bounded AML scan
  of `PCI0` `_CRS` resource templates for the PCIe MMIO window and ECAM
  fallback. No general ACPI/AML interpreter is used.
- Both parsers work on a temporary copy and commit only on success, so a
  malformed/truncated table leaves the previous snapshot untouched and falls
  through to the next source.
- `src/platform/platform.c` selects **DTB > ACPI > QEMU virt defaults**.
  The defaults describe QEMU virt (PL011 `0x09000000`, GICv2
  `0x08000000`/`0x08010000`, RAM `0x40000000`, PSCI HVC, 32 virtio-mmio slots
  at `0x0A000000`); they are used when firmware supplies no usable table and
  for ACPI-only QEMU virt boot, where virtio-mmio transports are not in the
  tables parsed. FDT/ACPI replace the fields they describe.
- `src/platform/arm64/gic.c`, `src/arch/arm64/hal_arm64.c`,
  `src/arch/arm64/mmu.c` and `src/drivers/virtio_blk.c` consume the
  snapshot instead of hard-coding QEMU addresses. `src/platform/arm64/smmu.c`
  probes every discovered IDR block and, on first DMA-window assignment for an
  instance, enables the SMMU with command/event queues, a sparse two-level
  stream table (8..20-bit SID), stage-2 translation domains with dynamic
  L2/L3 tables, wired SPI event/GERROR interrupts (shared-line dispatch in
  the GIC and polling fallback), explicit domain teardown, and
  revoke/re-attach on release/restart.
- `src/platform/arm64/device_platform.c` enumerates the allowlisted PCIe
  `edu` device through the discovered ECAM (DTB or ACPI MCFG/DSDT), assigns
  its BAR from the PCIe memory window, and wires device-manager
  claim/release/reset/IOMMU hooks to the SMMUv3 driver using the resolved SMMU
  instance and StreamID. See [arm64 SMMU](../drivers/arm64-smmu.md).

Boot-time discovery is reported on the console:

```text
arm64 platform: source=dtb model=linux,dummy-virt gic=v3 cpus=4 timer_irq=30 \
  uart=0x9000000 gicd=0x8000000 gicc=0x0 gicr=0x80a0000 smmu=probed \
  psci=hvc virtio=32 smmus=1/1 ecam=0x3f000000/0x1000000 \
  mmio=0x10000000/0x2eff0000
```

## 2. Boot paths

### Direct ELF

```bash
make arm64-test
qemu-system-aarch64 -M virt -cpu cortex-a57 -m 256M -smp 4 \
  -nographic -kernel build/finte-arm64.elf
```

- The ELF is linked at `0x40200000`, leaving 2 MiB at the base of QEMU virt
  RAM for the generated DTB (QEMU 10.x places a 1 MiB padded blob at
  `0x40000000` for bare-metal ELF boot; 2 MiB also leaves margin for older
  trees). The linker script defines the address; `src/uefi/loader_arm64.c`
  reserves the same range.
- `_start` preserves the boot arguments, reads `MPIDR_EL1`, parks secondary
  CPUs, installs the vector table, sets the stack, zeroes `.bss` and calls
  `kmain_arm64(boot_arg, magic)`.
- Direct boot recognizes a Linux-protocol DTB pointer in `x0` and otherwise
  checks the start of RAM (`finte_platform_default_ram_base_arm64()`) for an
  FDT magic. A bare-metal ELF boot gets the generated QEMU DTB this way.
- Platform discovery runs before the MMU is enabled and before `hal_init()`;
  the discovered UART/GIC/CPU/timer/PSCI data is then used for the rest of
  boot. The initial MMU identity map uses the discovered RAM/device ranges
  (and maps discovered virtio-mmio/SMMU/PCIe ECAM+MMIO blocks as
  Device-nGnRnE). User device-MMIO grants use `FPROC_PROT_DEVICE` (MAIR
  Attr1 Device-nGnRnE, non-shareable) on arm64.
- An arm64 initrd (`init.elf`, `ipc.elf`, plus the ramdisk files) is embedded
  in the kernel image with `tools/mkbinarray.py`, so both direct and UEFI boots
  have the user demo without a loader ramdisk module.
- Direct `-kernel` boot has no boot memory map and uses the 8 MiB static-heap
  fallback.

### UEFI

`src/uefi/loader_arm64.c`:

1. Opens the ESP with `EFI_SIMPLE_FILE_SYSTEM_PROTOCOL`.
2. Reads `\EFI\FINTE\KERNEL.ELF`.
3. Validates the ELF64/AArch64 header and program headers.
4. Allocates the kernel's physical range at its link address (`0x40200000`).
5. Zeroes the allocation and copies the `PT_LOAD` segments.
6. Cleans the loaded image to the point of coherency (`CTR_EL0` line sizes,
   `dc civac`, `dsb ish`) and invalidates the instruction cache (`ic ivau` or
   `ic iallu` when `CTR_EL0.DIC` is set).
7. Converts the UEFI memory map, captures ACPI/Device Tree pointers from the
   configuration table and GOP framebuffer geometry, and fills `fboot_info`.
8. Calls `ExitBootServices`.
9. Disables interrupts and branches to the ELF entry point with the structure
   in `x0` and `FINTE_BOOT_MAGIC` in `x1`.

The loader uses `EFI_LOADER_CODE` for the kernel allocation, which is required
for executable permissions under AAVMF. AAVMF exposes ACPI (tested with both
GICv2 and GICv3 plus optional SMMUv3 IORT); the protocol carries either ACPI
or a Device Tree table, and the kernel prefers DTB when both are present.

### ISO and IMG

`make images` builds:

- `finte-arm64.img`: an MBR image with a 16 MiB FAT16 ESP containing
  `EFI/BOOT/BOOTAA64.EFI` and `EFI/FINTE/KERNEL.ELF`;
- `finte-arm64.iso`: an El Torito EFI image using the same FAT16 ESP.

Both require UEFI firmware. The local test uses AAVMF:

```bash
cp /usr/share/AAVMF/AAVMF_VARS.fd build/AAVMF_VARS.fd
qemu-system-aarch64 -M virt -cpu cortex-a57 -m 512M -nographic \
  -drive if=pflash,format=raw,unit=0,readonly=on,file=/usr/share/AAVMF/AAVMF_CODE.fd \
  -drive if=pflash,format=raw,unit=1,file=build/AAVMF_VARS.fd \
  -cdrom build/finte-arm64.iso
```

## 3. CPU, exceptions and interrupts

- Runs at EL1; `VBAR_EL1` points to the 2 KiB vector table.
- IRQ/SERROR/FIQ/sync entries save a 288-byte frame (x0–x30, ELR, SPSR, ESR,
  FAR, SP_EL0), call C, and `eret` through the same frame.
- EL0 uses the lower-EL AArch64 vector slots. SVC (`EC=0x15`) dispatches the
  native syscall table with `x8` as the number and `x0`–`x5` as arguments;
  SVC's preferred return address already points past the instruction. Data,
  instruction, alignment and BRK faults from EL0 call `finte_user_fault()`,
  which kills the process (the expected `procs` fault is contained). EL1 sync
  faults print ESR/FAR/ELR/SPSR and panic.
- `SP_EL0` is saved in both the exception frame and the context-switch frame so
  blocking syscalls and timer preemption preserve the user stack pointer.
- **GICv2 and GICv3** are driven from platform-discovered bases:
  - GICv2: distributor/CPU interface, Group 0 control, priority `0xA0`, SGI
    for reschedule IPIs, PPI for the EL1 physical timer.
  - GICv3: GICD ARE_NS/EnableGrp1NS (preserving firmware DS), per-CPU
    redistributor `GICR_WAKER` wake, SGI-frame Group 1 NS routing, priorities
    and enables, system-register CPU interface (`ICC_SRE_EL1`, `ICC_PMR_EL1`,
    `ICC_CTLR_EL1`, `ICC_BPR1_EL1`, `ICC_IGRPEN1_EL1`,
    `ICC_IAR1_EL1`/`ICC_EOIR1_EL1`, `ICC_SGI1R_EL1`).
- Timer hwirq defaults to architectural PPI 30 (EL1 non-secure physical timer,
  PPI 14) and is overridden from the DTB timer node when present; IPI is SGI 0
  (from the platform snapshot).
- The generic timer runs at 100 Hz; the handler rearms `CNTP_TVAL_EL0`, EOIs,
  increments per-CPU ticks, calls `finte_sched_tick()` and may preempt.
- PSCI uses the DTB-discovered method (HVC or SMC) and `cpu_on`/`system_off`
  function IDs (defaults HVC, `0xC4000003`/`0x84000008`). `SYSTEM_OFF` and
  `CPU_ON` are implemented; APs enter `arm64_ap_entry`, load the BSP MMU
  state, run `arm64_ap_main`, initialize their GIC CPU interface and timer,
  and join `finte_sched_ap_run()`.
- Before `CPU_ON`, the BSP cleans the page tables, MMU globals, and AP stacks to
  the point of coherency with `CTR_EL0`-based `dc civac`/`dsb`; APs invalidate
  their I-cache after enabling the MMU.
- TPIDR_EL1 holds the per-CPU `fcpu_t`; scheduler contexts and active contexts
  are per-CPU arrays.

## 4. Memory

- Kernel linked at `0x40200000`; 8 GiB identity map with 2 MiB blocks, so
  high RAM above 4 GiB can back SMMU stage-2 domains when firmware exposes it.
- 48-bit VA (L0 root) or 39-bit VA (L1 root), selected from the firmware TCR.
  RAM is Normal WB; discovered PL011/GIC/SMMU/virtio-mmio/PCIe regions are
  Device-nGnRnE.
- PMM consumes the UEFI boot memory map; direct boot uses the 8 MiB static
  heap fallback. The arm64 UEFI range can manage a 4 GiB window starting at
  the discovered RAM base (including QEMU high RAM above 4 GiB when present).
- 32 KiB Flow stacks, 16 KiB static AP stacks, PMM-backed pages on UEFI.
- User processes live at 4–5 GiB. Each process root copies the supervisor-only
  kernel L1 entries, replaces `L1[4]` with a private L2 table, and allocates L3
  tables on demand for 4 KiB user pages. `TTBR0_EL1` switches per process; the
  kernel stays mapped through the shared low identity map.
- The kernel allocates/tracks process page tables and user pages from the PMM
  (or static heap). The address space is refcounted and Flow-owned; flow death
  queues it for release after switching to the scheduler root, so page tables
  are freed even if `proc_destroy()` is not called.
- An 8-bit ASID allocator reserves 0 for the kernel and tags `TTBR0_EL1` with
  the process ASID. Activation invalidates the incoming ASID; teardown flushes
  the ASID before freeing page tables. ASID rollover broadcasts
  `tlbi vmalle1is`.
- User pages use AP[1]=EL0, PXN, and per-mapping UXN; code is RX, data/stack/
  shared/arena/mmap pages are RW-NX. Read-only code rejects write translation.

## 5. Current capabilities

| Capability | Status |
| --- | --- |
| PL011 console | Implemented (platform-discovered base) |
| Generic counter time | Implemented |
| PSCI shutdown/CPU_ON | Implemented (HVC/SMC + function IDs from DTB) |
| Exception vectors | Implemented (user sync faults, IRQ/SVC return) |
| MMU / page tables | Implemented (platform RAM/device identity map + per-process user roots) |
| ACPI / Device Tree parsing | Implemented (bounded FDT + ACPI MADT/SPCR/MCFG/IORT/DSDT resource templates; multi-SMMU + IORT ID mappings and PCIe discovery; synthetic host tests + live QEMU DTB/AAVMF ACPI) |
| GIC / interrupts | Implemented (GICv2 and GICv3; timer PPI, SGI IPI, minimal wired SPI registration for kernel drivers; platform bases) |
| Timer interrupt | Implemented (100 Hz, platform timer hwirq, default PPI 30) |
| IPI | Implemented (SGI 0) |
| SMP startup | Implemented (PSCI CPU_ON, discovery-bounded CPU count, 4 CPUs) |
| User mode | Implemented (EL0, `svc #0`, shared process ABI) |
| User address space | Implemented (4–5 GiB, per-process TTBR0 + ASID) |
| Process ABI | Partial (dynamic fd table with dup/dup2/fcntl and shared open-file descriptions, mmap, file-backed mmap, COW fork, waitpid, exec, per-Thread TLS/signal masks and capability slot/rights restriction masks with process-wide pending sets/defaults, SIGSTOP/SIGCONT job control, process groups via setpgid/getpgrp and group kill/waitpid, SIGALRM and CPU-time timers, cap transfer, service registry, ET_DYN load) |
| Block devices | Implemented (virtio-mmio legacy + modern enumerated from platform discovery; QEMU virt ACPI fallback list) |
| SMMUv3 | Implemented core for DTB and ACPI paths (DTB/FDT and ACPI MCFG/DSDT/IORT PCIe discovery, IORT root-complex mappings, up to four SMMU instances, sparse 2-level stream tables for 8..20-bit SID, stage-2 domains over 39-bit IPA with dynamic tables and explicit teardown, four wired SPI line discovery, GERROR/shared interrupt handling with polling fallback, fault readback, revoke/re-attach, allowlisted QEMU edu driver host); QEMU tests cover one mapped 16-bit SMMU below 4 GiB and dual-instance discovery/probe; physical >4 GiB DMA, wider-SID, MSI/ITS and concurrent multi-SMMU translation validation open |
| Physical hardware | Not yet validated (checklist in `docs/hardware-validation.md`) |

## 6. Next priorities

1. Validate multi-SMMU, wider SID (17..20-bit) and >4 GiB device DMA on
   hardware or a suitable QEMU topology; add MSI/ITS and GERROR/PRI event
   handling.
2. Virtio IRQ/feature work, broader PCIe enumeration and a reusable DMA/block
   framework; replace the QEMU virt ACPI virtio fallback list with real
   firmware/DSDT or PCIe discovery.
3. Cache-maintenance/coherency and GICR affinity-mapping validation for AP
   startup and SMMU tables on real silicon.
4. Physical arm64 qualification per `docs/hardware-validation.md` (including
   Raspberry Pi 5 planning).

Do not claim cross-architecture parity until the corresponding tests exist.

## 7. Known gaps

- Fork shares pages read-only and copies on the first write (COW). Anonymous
  mappings are capped at 128 pages per mapping (64 mappings and 2048 pages
  per process). Signals cover masks, pending
  sets, SIGUSR1/2/SIGCHLD handlers, default SIGTERM/SIGINT/SIGSEGV
  termination, SIGSTOP/SIGCONT and SIGKILL; SIGALRM, SIGVTALRM and SIGPROF
  timers are supported, with virtual time charged only in user mode.
- `waitpid` reports exited, stopped and continued children via WUNTRACED and
  WCONTINUED, and accepts `-pgid`/0 selectors. `setpgid`/`getpgrp` and group
  signals via `kill(-pgid)` are supported. The fd table grows dynamically,
  descriptors share refcounted open-file descriptions, and demand paging,
  `mincore`, `MADV_PAGEOUT` and raw-block swap are implemented.
- Address-space teardown is Flow-owned; `proc_destroy()` only frees the process
  object. A fork child that is still live when its parent is destroyed is
  aborted and left for flow death rather than synchronously reaped.
- The x86 process ABI suite is pinned to the BSP; arm64 runs the same suite on
  4 CPUs. The deterministic 4-CPU SMP stress/lockdep stage and sustained
  64-round fresh-reset stage exercise blocking channels, arenas, capabilities,
  page allocation/free and AP parking/quiescence; simultaneous
  fork/sleep/migration and long-duration soak/fuzz stress are not stress-tested.
- Virtio-mmio is polled, single-queue and QEMU-focused; there is no generic
  block IRQ/DMA framework. ACPI-only QEMU virt still uses the platform
  default virtio-mmio window because the parser does not interpret DSDT AML.
- QEMU `virt` defaults remain as a board description in `src/platform/` when
  firmware provides no usable table; real boards need their own defaults or
  complete firmware description (e.g., ACPI DSDT/PCIe enumeration for RPi5).
- SMMUv3 enforcement is QEMU-tested on the PCIe `edu` driver path under both
  DTB (`arm64-driver-test`) and AAVMF ACPI (`arm64-uefi-driver-test`): one
  live mapped SMMU with 16-bit SID, 39-bit IPA, 4 KiB granule, <4 GiB
  identity DMA pages, up to four domains, wired SPI event/GERROR interrupt
  lines (`event intid=106`, `evt=106 pri=107 sync=108 gerr=109`) with shared
  line dispatch and polling fallback, explicit domain/table teardown and
  simple non-cacheable `CR1` attributes. `arm64-multi-smmu-test` additionally
  probes two live dynamic SMMUv3 instances (`smmus=2/2`, `evt=148 pri=149
  sync=150 gerr=151`) with the mapped `edu` stream on one instance; concurrent
  translation on both, 8..20-bit wider SID hardware, >4 GiB device DMA,
  MSI/ITS (QEMU SMMUv3 has wired IRQ outputs only), other PCIe devices and
  physical boards remain untested. Virtio-mmio
  block devices on QEMU virt are not behind the PCIe-only machine SMMU and
  still use pass-through DMA.
- No physical-hardware validation yet (Raspberry Pi 5 plan is documented but
  not executed).
- Static-heap fallback remains for direct `-kernel` boot.
- GICR frame selection uses CPU index × redistributor stride; MPIDR affinity
  matching for sparse/non-linear affinity topologies is part of physical
  hardware validation.

## 8. Test evidence

- `make arm64-test`: QEMU `virt`, 4 CPUs, DTB platform discovery
  (`source=dtb gic=v2 ... virtio=32`), MMU identity translations, GICv2 timer
  ticks, SMP flow distribution, `init.elf` at EL0, the full `procs` demo and
  shared process ABI suite, compatibility policy marker
  `arm64 compat: persona=supported linux-elf=unsupported a.out32=unsupported
  guard=OK`, 4-CPU Serial/Parallel/shared-Fuel Flow checks, 435 core checks
  (9 sections), and disk mounts, PASS.
- `make arm64-gicv3-test`: QEMU `virt,gic-version=3`, DTB discovery
  `gic=v3 ... gicr=0x80a0000 ... smmu=absent`, GICv3 timer ticks, SMP, full
  ABI/procs/init/compat suite and disks, PASS.
- `make arm64-multi-smmu-test`: QEMU `virt,gic-version=3` with two dynamic
  `arm-smmuv3,primary-bus=pcie.0,stage=2` devices; verifies `smmus=2/2`,
  per-instance IRQ lines `evt=148 pri=149 sync=150 gerr=151`, active mapped
  stream/event IRQ/fault/restart on the `iommu-map` target SMMU and full
  arm64 suite pass.
- `make arm64-smmu-test`: QEMU `virt,gic-version=3,iommu=smmuv3`, DTB
  discovery `smmu=probed` (SMMUv3 IDR0/IDR1/IDR5 validated), full GICv3/SMP/
  ABI/disk suite, PASS.
- `make arm64-driver-test`: QEMU
  `virt,highmem=off,gic-version=3,iommu=smmuv3 -device edu,dma_mask=0xFFFFFFFF`
  with the dedicated driver-policy arm64 initrd: SMMU active with sparse
  two-level stream table (`arm64 smmu: active sid_bits=16 queue_log2=4
  irq=106`), wired event delivery (`arm64 smmu: event irq intid=106`), ring-3
  `drvhost.elf` completes mapped DMA through the SMMU, unmapped DMA at
  `0x3f000000` raises `arm64 smmu: fault type=0x10 sid=0x10
  addr=0x3f000000` and `driver edu0 iommu=OK`, kill/release revokes/frees the
  domain (`resources released OK`), restart re-attaches a fresh window
  (`restart #1 OK`), and the full self-check/init/procs/ABI suite passes.
- `make arm64-uefi-test`: AAVMF ISO, boot protocol v1, PMM, MMU, ACPI
  discovery (`source=acpi gic=v2 smmu=absent`), GICv2 timer ticks, 4 CPUs,
  `init.elf`, `procs` and full ABI suite, PASS.
- `make arm64-uefi-smmu-test`: AAVMF ISO with
  `virt,gic-version=3,iommu=smmuv3`, ACPI MADT GICv3 discovery and ACPI IORT
  SMMUv3 base discovery (`source=acpi gic=v3 ... smmu=probed`), GICv3 timer
  ticks, full suite, PASS.
- `make arm64-uefi-driver-test`: AAVMF ISO with
  `virt,highmem=off,gic-version=3,iommu=smmuv3 -device edu,dma_mask=0xFFFFFFFF`
  and the driver-policy kernel: ACPI MCFG/DSDT PCIe discovery
  (`ecam=0x3f000000/0x1000000 mmio=0x10000000/0x2eff0000`), IORT SMMUv3 base
  and event GSIV (`smmu=probed`, `irq=106`), wired SPI event delivery
  (`event irq intid=106`), mapped DMA, unmapped fault, release/revoke and
  restart re-attach, plus full self-check/init/procs/ABI suite, PASS.
- `make arm64-disk-test` / `make arm64-uefi-disk-test`: virtio-mmio
  `disk-test.img` legacy+modern transports, mounts `hd0p1` lfc1, `hd0p2` ext4
  and `hd0p3` NTFS and reads their files, PASS.
- Host `make test`: `platform discovery` test builds synthetic FDT (PL011,
  GICv3, two SMMUv3 instances with event interrupts, PCIe
  ECAM/ranges/iommu-map with two SMMU mappings, memory, timer, PSCI SMC,
  virtio-mmio, 4 CPUs) and ACPI (RSDP/XSDT/MADT/SPCR/MCFG/IORT with two
  SMMUv3 nodes + root-complex ID mappings/DSDT PCI0 resource templates)
  tables, checks malformed/truncated rejection without snapshot mutation, and
  verifies DTB > ACPI > defaults selection plus stream-table geometry bounds.
- `make images`: arm64 IMG and ISO built; both boot under AAVMF.

Ring-3 Linux ELF, Linux 1.0 a.out and 32-bit compatibility are explicitly
unsupported on arm64: x86-only sources are excluded, ENOSYS stubs link in their
place, the EL0 SVC handler rejects Linux-persona flows, and
`finte_usermode_linux_run()` returns `FINTE_ERR_NOSYS`.
