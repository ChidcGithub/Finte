# Interrupt and exception model

> **Status:** Partial — x86_64 has an IDT, exceptions, PIT/LAPIC timers and
> IPIs. arm64 has exception vectors, GICv2/GICv3 (bases, version and timer
> hwirq discovered from DTB/ACPI), generic timer IRQs, SGI IPIs and a minimal
> wired SPI registration path used by the SMMUv3 event queue (edge-triggered,
> Group 1 NS, routed to the boot CPU). User-mode hardware IRQ delivery, a
> general driver SPI framework and an MSI/MSI-X/ITS framework are still
> missing.
>
> **Normative for:** exception entry, interrupt dispatch, timer and IPI
> mechanisms, and the boundary between the core and platform interrupt
> controllers.
>
> **Related:** [Scheduler](scheduler.md), [x86_64](../architecture/x86_64.md),
> [arm64](../architecture/arm64.md), [Driver model](../drivers/driver-model.md).

## 1. Current x86_64 model

### Exceptions

- The IDT is installed by the x86 fault/IRQ setup.
- Exception entry saves the interrupted context and calls the C fault handler.
- User faults are recognized by CS/DPL and routed to `finte_user_fault()`,
  which kills the user process and records a watchdog strike.
- Kernel faults panic.
- The 3-strike watchdog panics and powers off after repeated abnormal events.

### Interrupts

- The 8259 PIC is remapped and IRQ0 is routed to the timer vector.
- The PIT runs at 100 Hz on the BSP.
- APs use calibrated LAPIC timers at the same vector, with TSC-deadline mode
  when available and a periodic fallback.
- The timer IRQ increments per-CPU ticks, services sleepers and may preempt
  the running Flow.
- `hal_fw_begin()` / `hal_fw_end()` can temporarily switch to the firmware IDT
  for a producer that keeps `fw_services`. Current UEFI loaders call
  `ExitBootServices`, so this path is inactive at runtime.

### IPIs

- `hal_cpu_wake()` sends a wake IPI to a parked CPU.
- IPIs are used when a scheduler batch is active and a CPU has queued work.
- A wake targeting a running CPU waits for its next yield or timer tick.

### Interrupt state

- Flows run with interrupts enabled.
- Scheduler contexts run with interrupts disabled.
- `hal_irq_save()` / `hal_irq_restore()` preserve the caller's state around
  critical sections.
- The global core lock and per-CPU run-queue locks disable interrupts while
  held.

## 2. Current arm64 model

- `src/arch/arm64/entry.S` installs a 16-entry exception vector table in
  `VBAR_EL1`; IRQ and sync entries save a 288-byte frame (including `SP_EL0`)
  and return through `eret`.
- Lower-EL AArch64 slots take SVC from EL0. `EC=0x15` dispatches the native
  syscall table (`x8` number, `x0`–`x2` arguments) and returns in `x0` without
  advancing ELR, because SVC's preferred return address is already the next
  instruction.
- EL0 data/instruction aborts, alignment faults and BRK call
  `finte_user_fault()`, which kills the process; EL1 sync faults report
  ESR/FAR/ELR/SPSR and panic.
- Before PSCI `CPU_ON`, the BSP cleans page tables, MMU state and AP stacks to
  the point of coherency; APs invalidate their I-cache after enabling the MMU.
- `hal_irq_disable()` / `hal_irq_enable()` manipulate `DAIF`.
- Platform discovery (`src/platform/fdt.c`, `src/platform/acpi.c`) fills the
  GIC version/bases (GICD/GICC for GICv2; GICD/GICR + redistributor stride for
  GICv3), timer PPI hwirq (DTB timer node or default PPI 30) and PSCI method
  into `fplatform_info_t`; `src/platform/arm64/gic.c` consumes that snapshot.
- GICv2: distributor/CPU interface init, priority `0xA0`, discovered SGI for
  reschedule IPIs (default SGI 0), discovered PPI for the EL1 physical timer
  (default PPI 30).
- GICv3: distributor ARE_NS/EnableGrp1NS (preserving firmware DS), per-CPU
  redistributor `GICR_WAKER` wake, SGI-frame Group 1 NS routing/priorities/
  enables, system-register CPU interface (`ICC_SRE_EL1`, `ICC_PMR_EL1`,
  `ICC_CTLR_EL1`, `ICC_BPR1_EL1`, `ICC_IGRPEN1_EL1`, `ICC_IAR1_EL1`/
  `ICC_EOIR1_EL1`, `ICC_SGI1R_EL1`).
- The generic timer runs at 100 Hz; the handler rearms `CNTP_TVAL_EL0`, EOIs,
  increments per-CPU ticks, calls `finte_sched_tick()` and may preempt.
- `src/platform/arm64/gic.c` registers up to eight kernel wired SPI handlers
  via `gic_irq_register(intid, fn, arg)`: SPI Group 1 NS, edge-triggered
  config, priority `0xA0`, GICv3 `IROUTER` affinity for the boot CPU and
  distributor enable (GICv2 target/priority/enable path also present). The
  SMMUv3 driver registers its event-queue interrupt from the DTB event SPI or
  ACPI IORT event GSIV and acknowledges/drains before EOI; kernel drivers that
  do not register an interrupt fall back to polling.
- PSCI uses the DTB-discovered method (HVC or SMC) and `SYSTEM_OFF`/`CPU_ON`
  function IDs; APs initialize their GIC CPU interface and timer, then join the
  per-CPU scheduler.
- The arm64 virtio-mmio block path is polled; general device SPI delivery and
  block IRQ completion remain future work.
- The UEFI loader calls `ExitBootServices` and disables interrupts before
  jumping; the kernel reinitializes GIC/timer state.

`make arm64-test` covers GICv2; `make arm64-gicv3-test` covers direct-boot DTB
GICv3; `make arm64-uefi-test`/`make arm64-uefi-smmu-test` cover ACPI GICv2 and
GICv3 respectively; `make arm64-driver-test`/`make arm64-uefi-driver-test`
prove wired SPI SMMU event delivery (`event irq intid=106`). SMMUv3 details are
in [arm64-smmu.md](../drivers/arm64-smmu.md).

## 3. Target model

The target interrupt core should provide:

- architecture-independent IRQ registration and dispatch;
- per-CPU interrupt state;
- timer and IPI mechanisms;
- interrupt affinity and masking;
- a way to grant an IRQ capability to a user-space driver;
- acknowledgement/EOI ownership rules;
- MSI/MSI-X support where the platform provides it;
- safe teardown when a driver or device is removed.

The HAL should expose CPU-local interrupt mechanisms. The platform layer should
own controller discovery and configuration:

- x86_64: IDT, LAPIC, IOAPIC, MSI.
- arm64: exception vectors, GICv2/GICv3, PPI/SPI routing, MSI.

## 4. Invariants

1. An interrupt handler does not run on a CPU that has not initialized its
   local interrupt state.
2. A timer interrupt cannot preempt a context that is not scheduler-safe.
3. An EOI is issued exactly once per acknowledged interrupt.
4. A masked interrupt is not delivered.
5. A user driver cannot receive an IRQ without a capability for it.
6. An interrupt aimed at a destroyed device or driver is quiesced before
   teardown.
7. Exception entry preserves enough state to resume or terminate safely.
8. A kernel fault never returns to the faulting instruction as if successful.

## 5. Current limitations

- arm64 has no MSI/MSI-X framework or ITS driver and only a bounded kernel
  wired SPI registration path (used by SMMUv3 event/GERROR interrupts; shared
  INTID handlers are dispatched to all registered handlers, but there is no
  general device-driver SPI framework or PRI delivery yet). Its user-mode path
  covers SVC and fault termination, not a full signal/exception ABI.
- No user-space hardware IRQ delivery.
- No user-space IRQ-capability event delivery (device IRQ bind/ack exists for
  the QEMU edu test and polls completion).
- No interrupt affinity policy beyond per-CPU timers and routing wired SPI
  handlers to the boot CPU.
- GICR selection uses CPU index × redistributor stride; MPIDR affinity
  matching for sparse topologies awaits physical-hardware validation.
- x86 keeps the firmware IDT switch path because UEFI services remain in use.
- No formal nesting/reentrancy policy beyond interrupt disable windows.
- No interrupt storm accounting or rate limiting.

## 6. Open questions

- The common interrupt-core interface and per-architecture implementation.
- Whether IRQ handlers run on the interrupting CPU only or can be migrated.
- How hardware IRQ delivery/events and MSI-X queues reach user-space drivers
  (the current device capability exposes IRQ bind/ack line ownership only).
- How timer interrupts interact with Thread states and Fuel accounting.
- How to handle shared interrupts and level/edge semantics.
- How to quiesce DMA and interrupts during device removal.
- What MSI support is required before user-space drivers.

## 7. Test evidence

- x86 `make qemu-test` / `make qemu-uefi-test`: timer, preemption and shell.
- `preempt`: timer preemption against a spinning Flow.
- `smp`: AP startup, per-CPU timers and IPIs.
- `make qemu-disk-test`: ATA/AHCI interrupt-driven or polled block I/O paths.
- `make driver-test`: device IRQ bind/ack ownership on QEMU edu (polled
  completion; no hardware user-space IRQ event delivery test yet).
- arm64 `make arm64-test` / `make arm64-uefi-test`: exception vectors, GICv2,
  PPI 30 timer ticks, SGI IPIs, 4-CPU PSCI startup, per-CPU flow hits, EL0
  `svc #0` syscalls, the IPC/time/preemption `procs` demo and the expected
  user-fault kill, in addition to the 435 core checks.
- `make arm64-driver-test` / `make arm64-uefi-driver-test`: GICv3 wired SPI
  event interrupt registration/enable/route/EOI on `intid=106`
  (`arm64 smmu: event irq intid=106`) draining the SMMUv3 event queue and
  delivering the translation fault for `DEV_FAULT_INFO`, under DTB and AAVMF
  ACPI.
- `make arm64-disk-test` / `make arm64-uefi-disk-test`: polled virtio-mmio
  block I/O with lfc1/ext4/NTFS.
