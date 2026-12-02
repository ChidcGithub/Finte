#!/usr/bin/env python3
"""One-shot TCP peer for the QEMU networking test."""
import socket
import sys

port = int(sys.argv[1])
log = sys.argv[2]
with open(log, "w", encoding="ascii") as f:
    f.write("ready\n")

s = socket.socket(socket.AF_INET, socket.SOCK_STREAM)
s.setsockopt(socket.SOL_SOCKET, socket.SO_REUSEADDR, 1)
s.bind(("127.0.0.1", port))
s.listen(1)
s.settimeout(30)
try:
    conn, addr = s.accept()
    with conn:
        conn.settimeout(10)
        data = conn.recv(256)
        with open(log, "a", encoding="ascii") as f:
            f.write(f"peer={addr[0]}:{addr[1]} data={data!r}\n")
        conn.sendall(b"hello-from-host")
finally:
    s.close()
