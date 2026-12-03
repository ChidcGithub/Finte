#!/usr/bin/env python3
"""One-shot UDP peer for the native and musl networking tests."""
import socket
import sys

port = int(sys.argv[1])
log = sys.argv[2]
with open(log, "w", encoding="ascii") as f:
    f.write("ready\n")

s = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
s.bind(("127.0.0.1", port))
s.settimeout(120)
try:
    data, addr = s.recvfrom(2048)
    with open(log, "a", encoding="ascii") as f:
        f.write(f"peer={addr[0]}:{addr[1]} data={data!r}\n")
    s.sendto(b"udp-from-host", addr)
finally:
    s.close()
