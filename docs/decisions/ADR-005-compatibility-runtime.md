# ADR-005: Compatibility runtime boundary and architecture policy

- **Status:** Accepted architecture direction; implementation partial (v0.0.2, T5.2)
- **Date:** 2026-12-16
- **Related:** [Linux compatibility](../compat.md), [Capability contract](../fnka/concepts/capability.md), [Kernel boundary](../fnka/kernel/kernel-boundary.md), [Security model](../fnka/security/security-model.md), [Architecture assessment](../architecture/assessment-and-plan.md)

## Context

Finte implements a native capability-first ABI and also supports a Linux
syscall/persona surface so unmodified x86_64 Linux binaries (static/dynamic
musl ELF and Linux 1.0 i386 a.out) can run in isolated ring-3 address spaces.
That compatibility code is large, historically mixed into core files, and
could widen the native capability model or accidentally compile for arm64
without a tested policy. A Linux compatibility runtime is useful, but it must
not become the kernel's security or architecture model.

## Decision

1. **Compatibility code is a separate runtime module.** All compatibility
   sources live under `src/compat/` with a public capability query header
   (`src/include/finte/compat_runtime.h`): the arch-neutral capability persona
   translator, the x86_64 ring-3 Linux runtime, architecture capability
   policy, guest demo and arm64 fail-closed stubs are separate compilation
   units. Core code calls explicit compatibility entry points, not Linux
   internals.
2. **The capability persona is architecture-neutral; ring-3 Linux runtime is
   explicitly architecture-scoped.** The native syscall gate rejects
   Linux-persona flows, Linux syscall entry requires the Linux persona and
   rejects `abi32` misuse on the 64-bit path, `finte_linux_call` /
   `finte_linux_bootstrap` require the LINUX persona, and Linux ELF/a.out/
   uselib launch paths are x86_64-only at compile and runtime. arm64 builds
   ENOSYS stubs, rejects Linux-persona `svc` with ENOSYS, and asserts the
   explicit unsupported-policy marker in boot tests.
3. **Capability-checked translation, not widened authority.** Compatibility
   file/process/memory operations go through capability-backed adapters
   (namespace-bound path resolution, capability-backed fd/open-file
   descriptions and owned address-space/mapping helpers). Compatibility code
   cannot bypass the native capability table or ambiently access resources.
4. **W^X is preserved with narrow opt-in exceptions.** Native ELF/stack/mmap
   mappings are RX/RW-NX; legacy a.out RWX mappings require an explicit
   private-address-space `allow_rwx` opt-in and uselib additionally requires
   `abi32`. Negative tests verify the opt-in confinement and malformed-input
   rejection.
5. **Tests define the compatibility matrix.** Host tests cover architecture
   capability queries/persona guards/RWX opt-in; `make linux-test` runs the musl
   fixture matrix plus `linux_negative.elf` (ENOSYS, EFAULT, path escape,
   `ARCH_SET_GS`, native-gate rejection); `make aout-test` runs the 1.0
   binaries and bad-entry rejection; arm64 boot tests assert unsupported
   Linux ring-3 policy. Linux compatibility additions must update the module,
   fixtures and [docs/compat.md](../compat.md).

## Consequences

- Native ABI/capability invariants are not weakened for Linux compatibility,
  and arm64 cannot silently claim untested Linux ring-3 support.
- Some Linux semantics remain intentionally incomplete (full POSIX coverage,
  arm64 Linux ELF/a.out, writable service delegation); those limits are
  documented rather than hidden behind shared syscall paths.
- Compatibility code remains part of the trusted kernel runtime for x86_64
  when enabled; it is isolated by compile/runtime/persona boundaries rather
  than a separate address space.

## Alternatives considered

- **Implement Linux `svc`/32-bit compatibility on arm64 without tests:** large
  cost and would create untested support claims; rejected in favor of an
  explicit ENOSYS policy and test markers until a real implementation exists.
- **Let compatibility syscalls call core helpers directly:** simpler, but
  bypasses capability/namespace adapters and mixes Linux policy into the core;
  rejected.
- **Drop Linux compatibility entirely:** reduces surface but loses the fixture
  matrix and migration path; kept as an isolated optional runtime.
