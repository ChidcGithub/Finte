# Finte release engineering

- **Status:** Baseline procedure
- **Date:** 2026-12-16
- **Related:** [Building](../building.md), [Bootloader](../bootloader.md), [Updates](../UPDATE.md), [Architecture assessment](../architecture/assessment-and-plan.md)

## Versioning and compatibility

- Development builds report `0.0.2-<7-char commit>` through generated
  `build/finte_version.h`; builds without git metadata fall back to `0.0.2`.
- Kernel releases `0.0.x` remain experimental, while the **native user ABI
  baseline v1.0** (`FINTE_ABI_MAJOR/MINOR`, independent of the kernel release)
  is frozen and negotiated via syscall 222 `ABI_INFO`; the packaged SDK is
  built with `make sdk`/`make sdk-test`. Within ABI major 1, changes must be
  additive (new syscall numbers/feature bits, preserved field offsets) and
  update `finte_abi.h`, [docs/abi.md](../abi.md),
  [docs/fnka/kernel/syscall-abi.md](../fnka/kernel/syscall-abi.md) and
  [docs/sdk.md](../sdk.md), with migration notes and compatibility tests.
  Breaking changes require a new ABI major. Any native ABI change must also
  update the host `ABI contract` test and SDK example/build gates.
- Linux personality syscall additions are separate from native ABI changes and
  must stay inside the compatibility boundary; changes to supported syscall
  numbers/semantics require updating [docs/compat.md](../compat.md) and the
  QEMU Linux/a.out fixtures.
- Stable tags (`vX.Y.Z`) are produced with `tools/tag_release.sh`; release
  notes are generated from commits since the previous stable tag.

## Change acceptance checklist

Before merging a change:

1. **Builds:** host (`make all` where applicable), x86_64 BIOS/UEFI kernel,
   arm64 kernel/UEFI where affected, and native user archive/apps where affected
   build without new warnings.
2. **Core tests and docs:** `make test`, `./build/finte selfcheck` and
   `make docs-check` pass (the docs gate checks governance files, ADRs,
   status-matrix rows, host test count, stale claims, platform-layer address
   boundaries and relative Markdown links).
3. **Affected QEMU tests:** run the relevant targets from `README.md`/`Makefile`
   — at minimum `abi-test`, `usersh-test`, `aout-test`, `linux-test`,
   `qemu-test`, `qemu-uefi-test`, `sdk-test`, and `arm64-test` for broad changes; disk,
   network, account, recovery, update, IOMMU, NVMe, xHCI and arm64 UEFI/disk
   tests when their subsystem is touched.
4. **Negative/stress evidence:** bug fixes include a regression test covering
   the failure path; architecture/lifecycle changes include SMP/stress or
   failure-injection evidence as required by the assessment plan.
5. **Contracts/docs:** update `docs/fnka/` status matrix and affected docs/
   ADRs; remove or correct stale claims. Every "Implemented" claim must link
   to an executed test and named platform.
6. **Security:** verify capability checks, user-pointer validation, W^X,
   object ownership/cleanup, and no new ambient authority path.

## CI and artifacts

- Pull requests/pushes to `main` run `.github/workflows/build.yml`; release
  publication is separate from ordinary pushes.
- The build workflow produces x86_64 BIOS/UEFI IMG/ISO, arm64 UEFI IMG/ISO,
  `finte.exe` (Windows host), and signed media when `SB_KEY`/`SB_CERT` secrets
  are configured.
- Ensure CI covers all five test layers required by the architecture plan:
  - **Unit:** `make test` (32 host tests, including PMM churn/fragmentation
    and platform parser tests) and `./build/finte selfcheck` (435 core checks
    in 9 sections on the host).
  - **Kernel/ABI:** `make abi-test`, `make usersh-test`, `make init-test`,
    `make sdk-test` (ABI negotiation/packaged SDK), and the arm64 kernel boot,
    UEFI and GICv3/SMMU3-probe targets (`make arm64-test`,
    `make arm64-uefi-test`, `make arm64-gicv3-test`, `make arm64-smmu-test`,
    `make arm64-driver-test`, `make arm64-multi-smmu-test`,
    `make arm64-uefi-smmu-test`, plus disk tests).
  - **Integration:** `make qemu-test`, `make qemu-uefi-test`, disk/filesystem
    (`ext4-write-test`, `ntfs-write-test`, `qemu-ntfs-write-test`,
    `fat-test`, `journal-test`, `capacity-test`), network, account, recovery,
    update, installer, NVMe, xHCI, IOMMU and driver-host tests.
  - **Compatibility:** `make linux-test` (musl/pthread/futex/network matrix and
    `linux_negative.elf`) and `make aout-test` (Linux 1.0 a.out fixtures and
    bad-entry rejection).
  - **Negative/stress:** malformed ELF/DTB/ACPI rejection, namespace escape/
    write denial, service auth denial, injected shell pipe/fork failures,
    restricted device claims and unmapped-DMA VT-d fault/restart tests, plus
    PMM churn/fragmentation and the deterministic 4-CPU SMP stress/lockdep
    stage (including sustained 64-round fresh-reset stress) in x86 `hwtest`
    and arm64 boot. Long-duration soak/fuzz SMP stress, sanitizer builds and
    parser fuzzing remain target additions; do not claim they exist until
    wired into CI.
  A test that only runs on one CPU/architecture must be labelled accordingly.
- `make docs-check` runs in CI as the documentation/status-matrix gate; it
  validates required governance documents, ADR presence, status rows, current
  host test count, stale-claim removal, platform-address boundaries and
  relative links.

## Signing, updates and recovery

- Local default builds are unsigned; Secure Boot signing requires the
  production key/certificate outside the repository and `make sign-loader` /
  `make signed-images`.
- UEFI loaders verify CRC manifests and fall back to `KERNEL.BAK`/`RAMDISK.BAK`
  on mismatch; signed A/B update slots roll back on signature failure. The
  recovery path must be regression-tested (`make recovery-test`,
  `make update-test`) when boot/loader/update code changes.
- A damaged primary kernel must still reach recovery; document any change to
  slot selection, signature verification, or rollback behavior.
- The installer remains an image-writing tool, not a package channel; package
  management and boot-success health checks remain future work.

## Release notes and status publication

- Describe user-visible behavior, ABI/compatibility changes, fixed defects,
  new tests, known limits, and supported architectures/platforms.
- Do not describe QEMU-only or x86-only results as general hardware/ARM64
  support. State test commands and observed environments explicitly.
- Tagged releases should include the assessment-driven regression gates and
  updated status matrix before publication.
