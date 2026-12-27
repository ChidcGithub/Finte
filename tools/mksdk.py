#!/usr/bin/env python3
"""Assemble the native Finte SDK tree from the in-tree public headers/libs."""
import argparse
import json
import re
import shutil
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent


def main() -> int:
    ap = argparse.ArgumentParser()
    ap.add_argument("--out", default="build/finte-sdk")
    ap.add_argument("--x86-lib", default="build/libfinte.a")
    ap.add_argument("--arm64-lib", default="build/arm64/libfinte.a")
    ap.add_argument("--version-file", default="build/finte_version.h")
    args = ap.parse_args()

    out = Path(args.out)
    if out.exists():
        shutil.rmtree(out)
    (out / "include").mkdir(parents=True)
    (out / "lib").mkdir()
    (out / "linker").mkdir()
    (out / "examples").mkdir()
    (out / "docs").mkdir()
    (out / "finter").mkdir()
    (out / "finter" / "examples").mkdir()

    version = "unknown"
    vf = Path(args.version_file)
    if vf.exists():
        m = re.search(r'FINTE_VERSION_STRING\s+"([^"]+)"', vf.read_text())
        if m:
            version = m.group(1)

    # Copy public user headers, replacing the repository wrapper with the
    # canonical standalone ABI header so the SDK has no source-tree fallback.
    inc_src = ROOT / "src/user/lib/include"
    for h in sorted(inc_src.glob("*.h")):
        if h.name == "finte_abi.h":
            continue
        shutil.copy2(h, out / "include" / h.name)
    shutil.copy2(ROOT / "src/include/finte/abi.h", out / "include/finte_abi.h")
    shutil.copy2(ROOT / "src/user/syscall.h", out / "include/syscall.h")

    shutil.copy2(Path(args.x86_lib), out / "lib/libfinte-x86_64.a")
    shutil.copy2(Path(args.arm64_lib), out / "lib/libfinte-aarch64.a")
    shutil.copy2(ROOT / "src/user/user.ld", out / "linker/user.ld")
    shutil.copy2(ROOT / "src/user/user_arm64.ld",
                 out / "linker/user_arm64.ld")

    ex_src = ROOT / "sdk/examples"
    for ex in sorted(ex_src.glob("*.c")):
        shutil.copy2(ex, out / "examples" / ex.name)
    shutil.copy2(ROOT / "docs/sdk.md", out / "docs/sdk.md")
    shutil.copy2(ROOT / "docs/abi.md", out / "docs/abi.md")
    shutil.copy2(ROOT / "docs/userlib.md", out / "docs/userlib.md")
    shutil.copy2(ROOT / "docs/finter.md", out / "docs/finter.md")
    shutil.copy2(ROOT / "docs/fresco.md", out / "docs/fresco.md")
    shutil.copy2(ROOT / "docs/finter.md", out / "finter/finter.md")
    shutil.copy2(ROOT / "tools/finterc.py", out / "finter/finterc.py")
    for ex in sorted((ROOT / "examples/finter").glob("*.finter")):
        shutil.copy2(ex, out / "finter/examples" / ex.name)
    shutil.copy2(ROOT / "sdk/README.md", out / "README.md")

    manifest = {
        "name": "finte-sdk",
        "abi_major": 1,
        "abi_minor": 0,
        "kernel_version": version,
        "architectures": ["x86_64", "aarch64"],
        "headers": sorted(p.name for p in (out / "include").glob("*.h")),
        "libraries": {
            "x86_64": "lib/libfinte-x86_64.a",
            "aarch64": "lib/libfinte-aarch64.a",
        },
        "linker_scripts": {
            "x86_64": "linker/user.ld",
            "aarch64": "linker/user_arm64.ld",
        },
        "examples": sorted(p.name for p in (out / "examples").glob("*.c")),
        "finter": {
            "compiler": "finter/finterc.py",
            "documentation": "finter/finter.md",
            "examples": sorted(p.name for p in
                               (out / "finter/examples").glob("*.finter")),
        },
        "fresco": {
            "header": "include/fresco.h",
            "documentation": "docs/fresco.md",
            "libraries": ["lib/libfinte-x86_64.a",
                          "lib/libfinte-aarch64.a"],
        },
    }
    (out / "manifest.json").write_text(json.dumps(manifest, indent=2) + "\n")
    (out / "ABI_VERSION").write_text("1.0\n")
    print(f"SDK: {out} (ABI 1.0, kernel {version})")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
