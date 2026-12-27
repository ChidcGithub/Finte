#!/usr/bin/env python3
"""Documentation governance and consistency gate (T5.4).

Checks required governance/contract files, README references, the FNKA status
matrix, ADR presence, host test count consistency, stale-claim removal,
platform-address layering, and relative Markdown links.
"""
from pathlib import Path
import re
import sys
from urllib.parse import unquote

ROOT = Path(__file__).resolve().parent.parent
errors = []


def fail(msg):
    errors.append(msg)


def read(rel):
    try:
        return (ROOT / rel).read_text(encoding="utf-8")
    except OSError:
        return ""


required = [
    "README.md",
    "docs/abi.md",
    "docs/compat.md",
    "docs/sdk.md",
    "docs/finter.md",
    "docs/fresco.md",
    "docs/services.md",
    "docs/bootloader.md",
    "docs/building.md",
    "docs/hardware-validation.md",
    "docs/architecture/implementation-status.md",
    "docs/decisions/ADR-001-flow-abstraction.md",
    "docs/decisions/ADR-002-capability-security.md",
    "docs/decisions/ADR-003-hybrid-driver-model.md",
    "docs/decisions/ADR-004-namespace-filesystem-service.md",
    "docs/decisions/ADR-005-compatibility-runtime.md",
    "docs/syscall-matrix.md",
    "docs/development/coding-standards.md",
    "docs/development/release-engineering.md",
    "docs/fnka/README.md",
    "docs/fnka/concepts/capability.md",
    "docs/fnka/concepts/flow.md",
    "docs/fnka/concepts/thread.md",
    "docs/fnka/kernel/kernel-boundary.md",
    "docs/fnka/kernel/syscall-abi.md",
    "docs/fnka/kernel/memory-model.md",
    "docs/fnka/kernel/interrupt-model.md",
    "docs/fnka/kernel/boot-protocol.md",
    "docs/fnka/kernel/testing.md",
    "docs/fnka/drivers/driver-model.md",
    "docs/fnka/drivers/device-model.md",
    "docs/fnka/drivers/dma-model.md",
    "docs/fnka/drivers/arm64-smmu.md",
    "docs/fnka/architecture/x86_64.md",
    "docs/fnka/architecture/arm64.md",
    "docs/fnka/security/security-model.md",
    "docs/fnka/security/threat-model.md",
]
for rel in required:
    if not (ROOT / rel).is_file():
        fail(f"missing required doc: {rel}")

readme = read("README.md")
for ref in [
    "docs/decisions/",
    "docs/development/coding-standards.md",
    "docs/development/release-engineering.md",
    "docs/hardware-validation.md",
    "docs/architecture/implementation-status.md",
    "docs/fnka/README.md",
    "docs/finter.md",
    "docs/fresco.md",
]:
    if ref not in readme:
        fail(f"README.md does not reference {ref}")

fnka_readme = read("docs/fnka/README.md")
for label in ["Implemented", "Partial", "Proposed", "Open"]:
    if f"**{label}**" not in fnka_readme:
        fail(f"docs/fnka/README.md missing status label {label}")
for row in [
    "Flow lifecycle",
    "Capability authority",
    "Interrupts and timers",
    "Boot handoff",
    "Driver framework",
    "Native ABI",
    "Linux compatibility runtime",
    "Security model",
    "Tests",
]:
    if f"| {row} |" not in fnka_readme:
        fail(f"docs/fnka/README.md status matrix missing row: {row}")

for adr in required:
    if not adr.startswith("docs/decisions/ADR-"):
        continue
    text = read(adr)
    if not text.startswith("# ADR-"):
        fail(f"{adr} does not start with an ADR heading")
    if "**Status:**" not in text:
        fail(f"{adr} missing Status line")

# Host test count: source table vs documented current count (T5.3 = 31).
test_main = read("src/tests/test_main.c")
m = re.search(r"static const [A-Za-z0-9_ ]+ g_tests\[\]\s*=\s*\{(.*?)\n\};",
              test_main, re.S)
if not m:
    fail("could not locate g_tests table in src/tests/test_main.c")
else:
    count = len(re.findall(r'^\s*\{ "', m.group(1), re.M))
    for doc in ["docs/fnka/README.md", "docs/fnka/kernel/testing.md"]:
        if f"{count} host tests" not in read(doc):
            fail(f"{doc} does not mention the current host test count ({count})")
    if count < 1:
        fail("host test table appears empty")

# Syscall conformance matrix synchronization: abi.h, kernel headers/dispatch,
# canonical X-macro table, documented table and Linux ring-3 enum handlers.
abi_header = read("src/include/finte/abi.h")
process_header = read("src/include/finte/process.h")
process_c = read("src/core/process.c")
matrix_header = read("src/include/finte/syscall_matrix.h")
matrix_doc = read("docs/syscall-matrix.md")
abi_sys = re.findall(r"#define\s+FINTE_SYS_([A-Z0-9_]+)\s+(\d+)", abi_header)
matrix_entries = re.findall(
    r"X\(\s*([A-Z0-9_]+)\s*,\s*(\d+)\s*,\s*([A-Z0-9_]+)\s*,"
    r"\s*[\\\s]*([A-Z0-9_]+)\s*\)", matrix_header)
if len(abi_sys) != len(matrix_entries):
    fail(f"syscall matrix count {len(matrix_entries)} != abi.h {len(abi_sys)}")
abi_map = {name: num for name, num in abi_sys}
matrix_map = {}
for name, num, arch, probe in matrix_entries:
    if name in matrix_map:
        fail(f"duplicate syscall matrix entry: {name}")
    matrix_map[name] = num
    if abi_map.get(name) != num:
        fail(f"syscall matrix number mismatch for {name}: {num} != {abi_map.get(name)}")
    if arch != "FINTE_CONFORM_ARCH_BOTH":
        fail(f"syscall matrix {name} must declare x86_64+arm64 support")
    if not probe.startswith("FINTE_CONFORM_PROBE_"):
        fail(f"syscall matrix {name} has invalid probe class {probe}")
    if not re.search(rf"^#define\s+FPROC_SYS_{name}\b", process_header,
                     re.M):
        fail(f"process.h missing FPROC_SYS_{name}")
    if not re.search(rf"\b(?:FPROC_SYS_|FINTE_SYS_){name}\b", process_c):
        fail(f"process.c dispatcher missing {name}")
    if f"| {num} | `{name}` | PASS | PASS |" not in matrix_doc:
        fail(f"docs/syscall-matrix.md missing native row {num} {name}")
for name in abi_map:
    if name not in matrix_map:
        fail(f"syscall {name} missing from conformance matrix")
linux_header = read("src/include/finte/compat_linux.h")
linux_entries = re.findall(r"FINTE_NR_([a-z0-9_]+)\s*=\s*(\d+)", linux_header)
linux_c = read("src/compat/linux_x86_64.c")
linux_idx = linux_c.find("uint64_t finte_linux_proc_syscall")
linux_switch = linux_c[linux_idx:] if linux_idx >= 0 else ""
if not linux_entries or not linux_switch:
    fail("could not locate Linux ring-3 syscall table/dispatcher")
for name, num in linux_entries:
    if not re.search(rf"\bFINTE_NR_{name}\b", linux_switch):
        fail(f"linux_x86_64.c 64-bit dispatcher missing FINTE_NR_{name}")
    if f"| {num} | `{name}` |" not in matrix_doc:
        fail(f"docs/syscall-matrix.md missing Linux row {num} {name}")

# Stale claim / old-address guards.
stale_patterns = [
    "0x40080000",
    "GICv3 is not implemented",
    "No Device Tree is parsed",
    "ACPI/DTB discovery is passed through but not parsed",
    "No arm64 ACPI/DTB",
    "arm64 has no SMMU/IOMMU equivalent",
]
scan_files = [ROOT / "README.md"]
scanned = set()
for rel in required:
    p = ROOT / rel
    if p.exists():
        scanned.add(p)
for p in (ROOT / "docs").rglob("*.md"):
    if p.name == "assessment-and-plan.md":
        continue  # historical audit baseline
    scanned.add(p)
for p in sorted(scanned):
    text = p.read_text(encoding="utf-8")
    for pat in stale_patterns:
        if pat in text:
            fail(f"stale claim '{pat}' in {p.relative_to(ROOT)}")

# Architecture/platform layering: QEMU virt addresses belong only to the
# platform defaults/discovery, not to arch HAL/driver code.
for sub in ["src/arch/arm64", "src/drivers"]:
    for p in (ROOT / sub).rglob("*"):
        if p.suffix not in (".c", ".h", ".S"):
            continue
        text = p.read_text(encoding="utf-8", errors="ignore")
        for addr in ["0x09000000", "0x08000000", "0x08010000", "0x0A000000"]:
            if addr in text:
                fail(f"hardcoded QEMU address {addr} in {p.relative_to(ROOT)}")

# Relative Markdown links resolve. Skip fenced code blocks and external URLs.
link_docs = [ROOT / "README.md"]
for p in (ROOT / "docs").rglob("*.md"):
    if p.name == "assessment-and-plan.md":
        continue
    link_docs.append(p)
link_re = re.compile(r"!?\[[^\]]*\]\(([^)]+)\)")
for p in sorted(set(link_docs)):
    text = p.read_text(encoding="utf-8")
    text = re.sub(r"```.*?```", "", text, flags=re.S)
    for target in link_re.findall(text):
        target = target.strip().split()[0].strip("<>")
        if not target or target.startswith("#"):
            continue
        if re.match(r"^[a-zA-Z][a-zA-Z0-9+.-]*:", target):
            continue
        target = unquote(target.split("#", 1)[0])
        if not target:
            continue
        path = (p.parent / target).resolve()
        try:
            path.relative_to(ROOT.resolve())
        except ValueError:
            fail(f"link escapes repo in {p.relative_to(ROOT)}: {target}")
            continue
        if not path.exists():
            fail(f"broken link in {p.relative_to(ROOT)}: {target}")

if errors:
    print("docs consistency check: FAILED")
    for e in errors:
        print(f"  - {e}")
    sys.exit(1)
print("docs consistency check: OK")
