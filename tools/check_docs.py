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
