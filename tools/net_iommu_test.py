#!/usr/bin/env python3
"""Boot q35/OVMF with VT-d enabled, run the TCP exchange over the PCnet NIC
that is behind a second-level IOMMU domain, then run the edu isolation test in
the same boot. Both must pass, and the host peer must see the payload."""
import os
import select
import shutil
import subprocess
import sys
import time
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent
os.chdir(ROOT)

QEMU = os.environ.get("QEMU", "qemu-system-x86_64")
ISO = Path("build/finte-x86_64.iso")
LOG = Path("build/net-iommu.log")
SERVER_LOG = Path("build/net-iommu-server.log")
OVMF_CODE = os.environ.get("OVMF_CODE", "/usr/share/OVMF/OVMF_CODE_4M.fd")
OVMF_VARS = os.environ.get("OVMF_VARS", "/usr/share/OVMF/OVMF_VARS_4M.fd")

for path in (ISO, Path(OVMF_CODE), Path(OVMF_VARS)):
    if not path.exists():
        print(f"net iommu test: missing {path}")
        sys.exit(1)

shutil.copyfile(OVMF_VARS, "build/OVMF_VARS.fd")
LOG.unlink(missing_ok=True)
SERVER_LOG.unlink(missing_ok=True)

server = subprocess.Popen(
    [sys.executable, "tools/net_echo_server.py", "45678", str(SERVER_LOG)],
    stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)
for _ in range(50):
    if SERVER_LOG.exists() and "ready" in SERVER_LOG.read_text(errors="replace"):
        break
    time.sleep(0.1)
else:
    server.kill()
    print("net iommu test: echo server did not start")
    sys.exit(1)

args = [
    QEMU, "-m", "256M", "-smp", "2", "-machine", "q35",
    "-device", "intel-iommu,caching-mode=on", "-device", "edu",
    "-netdev", "user,id=n0", "-device", "pcnet,netdev=n0",
    "-drive", f"if=pflash,format=raw,readonly=on,file={OVMF_CODE}",
    "-drive", "if=pflash,format=raw,file=build/OVMF_VARS.fd",
    "-cdrom", str(ISO), "-boot", "d",
    "-display", "none", "-serial", "stdio", "-monitor", "none",
    "-no-reboot",
]

log = LOG.open("wb")
qemu = subprocess.Popen(args, stdin=subprocess.PIPE, stdout=subprocess.PIPE,
                        stderr=subprocess.STDOUT)
buf = b""
mark = 0
stage = 0
deadline = time.time() + 180


def drain(timeout):
    global buf
    r, _, _ = select.select([qemu.stdout], [], [], timeout)
    if not r:
        return
    chunk = os.read(qemu.stdout.fileno(), 65536)
    if not chunk:
        return
    buf += chunk
    log.write(chunk)
    log.flush()
    sys.stdout.buffer.write(chunk)
    sys.stdout.buffer.flush()


try:
    while time.time() < deadline:
        drain(0.3)
        if stage == 0 and b"finte>" in buf:
            mark = len(buf)
            qemu.stdin.write(b"net test\n")
            qemu.stdin.flush()
            stage = 1
            deadline = time.time() + 90
        elif stage == 1:
            out = buf[mark:]
            if b"net test: OK" in out:
                mark = len(buf)
                qemu.stdin.write(b"iommu test\n")
                qemu.stdin.flush()
                stage = 2
                deadline = time.time() + 30
            elif any(msg in out for msg in (
                    b"net: gateway ARP failed", b"net: TCP connect failed",
                    b"net: TCP send failed", b"net: TCP receive failed",
                    b"net: no supported NIC found")):
                break
        elif stage == 2:
            out = buf[mark:]
            if b"iommu: PASS" in out or b"iommu: FAIL" in out:
                qemu.stdin.write(b"shutdown\n")
                qemu.stdin.flush()
                stage = 3
                deadline = time.time() + 20
        if qemu.poll() is not None:
            break
    drain(1)
finally:
    if qemu.poll() is None:
        qemu.kill()
    log.close()
    server.kill()

text = LOG.read_text(errors="replace")
server_text = SERVER_LOG.read_text(errors="replace") if SERVER_LOG.exists() else ""
errors = []
if "pcnet: VT-d domain active" not in text:
    errors.append("PCnet did not activate its IOMMU domain")
if "net test: OK" not in text:
    errors.append("TCP exchange did not complete")
if "iommu: PASS" not in text:
    errors.append("edu DMA isolation did not pass")
if "data=b'finte-hello'" not in server_text:
    errors.append("host peer did not receive the payload")
if errors:
    print("\nnet iommu test: " + "; ".join(errors))
    tail = "\n".join(text.splitlines()[-30:])
    print(tail)
    sys.exit(1)

print("\nnet + VT-d test: OK")
print("  pcnet: VT-d domain active")
print("  net test: OK")
print("  iommu: PASS")
