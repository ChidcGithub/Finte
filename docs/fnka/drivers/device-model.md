# Device model

> **Status:** Partial/implemented core — a generic device registry/manager,
> explicit device capability resource grants and a ring-3 driver host exist;
> allowlisted QEMU `edu` discovery is implemented on x86 PCI and on arm64
> through DTB or ACPI MCFG/DSDT/IORT PCIe resources, with SMMUv3/IOMMU window
> hooks. General bus matching, hotplug, arbitrary device binding and a
> user-space device-manager service remain open.
>
> **Normative for:** device identity, discovery, registry, resource assignment
> and lifecycle.
>
> **Related:** [Driver model](driver-model.md), [DMA model](dma-model.md),
> [Kernel boundary](../kernel/kernel-boundary.md).

## 1. Current implementation

- `finte/hal.h` exposes raw block devices through `hal_blk_count()`,
  `hal_blk_info()`, `hal_blk_read()` and `hal_blk_write()`.
- x86 BIOS uses ATA PIO.
- x86 UEFI uses native AHCI; firmware Block I/O is inactive after
  `ExitBootServices`.
- The disk manager parses MBR/GPT partitions and mounts lfc1, ext4 and NTFS.
- The kernel device manager (`src/core/device.c`) keeps a bounded registry
  (16 `fdevice_t` slots, 24-byte names) represented as `FINTE_NODE_DEVICE`
  objects and exposes a `FINTE_NODE_DEVMGR` capability for enumeration/claim.
- x86 platform discovery (`src/arch/x86_64/device_platform.c`) scans PCI
  functions on buses 0-15 and allowlists only the QEMU `edu` test device
  (`1234:11e8`) as `edu0`, recording BAR address/size, IRQ line and a 4-page
  DMA budget. I/O-port BAR devices are skipped until port grants exist.
- Discovery does not grant authority: a driver must hold the device-manager
  capability and claim a device with an explicit resource-rights subset
  (`MMIO`, `IRQ`, `DMA`, `QUEUE`, `RESET`, `POWER`).
- Device claim is exclusive per device; syscalls 260-270 cover
  count/info/claim, MMIO map, DMA/queue allocation, IRQ bind/ack, fault info,
  release and reset (see `docs/services.md` and `docs/fnka/kernel/syscall-abi.md`).
- Owner exit (kill/fault) quiesces the device (clears PCI bus-master), revokes
  its IOMMU window, unmaps/frees granted DMA/queue pages, clears IRQ/DMA grant
  state and marks the device stopped/faulted so a restarted driver can claim it
  without stale authority. Explicit `DEV_RELEASE` does the same on demand.
- arm64 platform discovery (`src/platform/arm64/device_platform.c`) enumerates
  the allowlisted QEMU PCIe `edu` device through the DTB or ACPI-discovered
  ECAM, assigns its BAR from the discovered PCIe memory window, and routes
  device windows/revocation/faults through the SMMUv3 driver using DTB
  `iommu-map` or ACPI IORT root-complex ID mappings (up to four SMMU instances,
  fail-closed on probe/mapping/range failure).
- General driver matching, hotplug, arbitrary PCIe device binding and a
  user-space device-manager service remain unimplemented.

## 2. Target model

A Device Manager should coordinate:

- device discovery;
- device registry;
- driver matching;
- resource assignment;
- device lifecycle and reverting/restarting an owner after fault;
- hotplug events where supported;
- driver/service health;
- access-control policy.

Discovery and authority assignment are separate steps. Discovering a device
must not automatically grant every service permission to operate it.

## 3. Device object

| Field (`fdevice_t` / `fdevice_info_t`) | Meaning |
| --- | --- |
| `id` | Registry slot; the capability node binds to this stable index |
| `name` | Device name (`edu0` for the QEMU test device) |
| `bus`, `dev`, `fn` | PCI location for platform hooks |
| `vendor`, `device` | PCI vendor/device identifiers |
| `mmio_base`, `mmio_size` | BAR window discovered from PCI config space |
| `irq` | PCI IRQ line (INTx number) |
| `dma_max_pages` | Per-device DMA budget (4 pages for `edu0`) |
| `rights` | Resource rights granted to the current owner |
| `owner_pid` | Exclusive owning process (0 when unowned) |
| `state` | `DISCOVERED`, `CLAIMED`, `RUNNING`, `STOPPED`, `FAULTED` |
| `mmio_mapped`, `dma_pages`, `queue_pages`, `irq_bound` | Live grant state exposed for verification |

The full target fields (`class`, hotplug identity, health history, user-space
device-manager owner) remain future work.

## 4. Resource assignment

Resource assignment produces explicit, revocable grants carried in the device
capability returned by `DEV_CLAIM`:

- `FINTE_R_MMIO` — map the granted BAR/window into the owner address space;
- `FINTE_R_IRQ` — bind/ack the device IRQ line;
- `FINTE_R_DMA` — allocate a pinned DMA buffer with a device-visible address;
- `FINTE_R_QUEUE` — allocate a pinned queue page;
- `FINTE_R_RESET` — reset/quiesce the device;
- `FINTE_R_POWER` — reserved for power management.

Claim requests are first narrowed to `FINTE_R_DEVICE_RES`; unknown/zero rights
are rejected. The kernel validates the required right on every resource
operation, maps only the granted windows into the owner process and records the
owner. The x86 and arm64 platform hooks enable memory decode + bus mastering on
claim and disable bus mastering on release/reset. VT-d/SMMUv3 maps only the
owner DMA + queue pages; claim/release installs/replaces/revokes and tears
down that domain window. On teardown
the manager unmaps and frees granted pages, clears rights/owner, advances the
device node revocation epoch (invalidating stale/duplicated device caps even
across same-process reclaim) and makes the device reclaimable. The initial
user-space driver test exercises denial of DMA/queue/IRQ for an MMIO-only
claim, stale-cap rejection after explicit release/reclaim, and release/reclaim
across kill and restart.

## 5. Lifecycle

```text
DISCOVERED -> CLAIMED -> RUNNING -> STOPPED (explicit release)
                         \-> FAULTED (owner exit/fault)
FAULTED/STOPPED -> CLAIMED (restarted owner; old grants are gone)
```

`MATCHED`/`PROBED`/`REMOVED` remain target states for driver matching and
hotplug; the current registry reserves them for future bus/policy work. The
exact recovery path depends on whether the driver is kernel-resident or a
user-space service.

## 6. Invariants

1. A device has one authoritative owner at a time.
2. Discovery does not grant access.
3. Resource grants are explicit and revocable.
4. A removed device is not accessible through stale capabilities.
5. Hotplug events do not race device teardown.
6. A driver cannot bind to a device it is not authorized to manage.
7. Device identity is stable across a boot where the platform provides one.

## 7. Current limitations

- Registry/manager is kernel-resident; no user-space device-manager service
  and no driver matching framework yet.
- Bus discovery is allowlisted QEMU `edu` only: x86 PCI and arm64 PCIe via
  DTB `pci-host-ecam-generic` or ACPI MCFG + bounded DSDT PCI0 resource scan
  (segment 0). No arbitrary devices, bridges/SR-IOV, PCI I/O-port grants,
  hotplug or non-allowlisted platform devices.
- No hotplug or surprise-removal path.
- Resource revocation happens on explicit release or owner exit; there is no
  preemptive revoke while the owning process remains alive.
- IRQ bind/ack tracks the bound line, but user-space hardware interrupt
  delivery into an event/queue object is not implemented yet (the edu driver
  polls the device completion bit). Kernel-resident arm64 SMMU event faults do
  use a wired SPI handler with polling fallback; MSI/ITS delivery is open.
- Device health is limited to owner-exit fault release and restart; no
  per-device error counters or recovery policy beyond init restart.

## 8. Open questions

- How the kernel device manager delegates to a user-space device-manager
  service without ambient authority.
- How ACPI and Device Tree descriptions are normalized.
- How PCIe functions, bridges and SR-IOV are represented.
- How hotplug and surprise removal are handled, including safe preemptive
  revocation while a driver is still running.
- How IRQ delivery and MSI-X queues reach user-space drivers.
- How firmware-provided devices coexist with native drivers.
- What additional stable device identity userland should see.

## 9. Test evidence

- `make qemu-disk-test`: one ATA disk with three partitions.
- `make qemu-uefi-disk-test`: AHCI disk with three partitions.
- `make qemu-uefi-test`: native AHCI and serial/PS/2 after `ExitBootServices`.
- `make driver-test` (Q35 + Intel VT-d + QEMU edu): `[init] driver edu0 probe OK`,
  `driver edu0 iommu=OK`, `resources granted OK`, `resources released OK`,
  `driver edu0 restart #1 OK`, `[init] PASS`, no shell.
- `make arm64-driver-test` / `make arm64-uefi-driver-test` (QEMU virt + SMMUv3
  + PCIe edu, DTB and AAVMF ACPI): wired event IRQ delivery, mapped DMA,
  unmapped fault `0x3f000000`, release/revoke/domain teardown, restart
  re-attach and full arm64 ABI/procs suite. The UEFI run also proves ACPI
  MCFG/DSDT PCIe ECAM/MMIO discovery and IORT root-complex/SMMU mapping.
- Host/core self-check: device registry register/info/invalid-register checks
  on x86_64 and arm64 (9 sections / 422 checks).
- No hotplug or surprise-removal test yet.
