#!/bin/bash
# Boot the BIOS image with a PCnet NIC, run the TCP client against a host
# loopback server, and verify both directions of the exchange.
set -u
cd "$(dirname "$0")/.." || exit 1
mkdir -p build

QEMU=${QEMU:-qemu-system-x86_64}
PORT=${NET_PORT:-45678}
UDP_PORT=${NET_UDP_PORT:-45679}
LOG=build/net-server.log
UDP_LOG=build/net-udp-server.log
OUT=build/net-test.log
IMG=build/finte.img
FIFO=${TMPDIR:-/tmp}/finte-net-$$.in

rm -f "$LOG" "$UDP_LOG" "$OUT" "$FIFO"
mkfifo "$FIFO" || exit 1
python3 tools/net_echo_server.py "$PORT" "$LOG" &
SERVER=$!
python3 tools/net_udp_echo_server.py "$UDP_PORT" "$UDP_LOG" &
UDP_SERVER=$!
trap 'kill "$SERVER" "$UDP_SERVER" 2>/dev/null || true; rm -f "$FIFO"' EXIT

for _ in $(seq 1 50); do
    [ -f "$LOG" ] && [ -f "$UDP_LOG" ] && break
    sleep 0.1
done
if [ ! -f "$LOG" ] || [ ! -f "$UDP_LOG" ]; then
    echo "network test: server did not start"
    exit 1
fi

if [ "$PORT" != "45678" ] || [ "$UDP_PORT" != "45679" ]; then
    echo "network test: the userland clients use ports 45678/45679"
    exit 1
fi

timeout 60 "$QEMU" -m 256M \
    -drive format=raw,file="$IMG",if=ide,index=0,media=disk \
    -boot c -display none -serial stdio -monitor none -no-reboot \
    -netdev user,id=n0 -device pcnet,netdev=n0 < "$FIFO" >"$OUT" 2>&1 &
QPID=$!
exec 3<>"$FIFO"

for _ in $(seq 1 300); do
    if grep -q "finte>" "$OUT" 2>/dev/null; then
        break
    fi
    if ! kill -0 "$QPID" 2>/dev/null; then
        break
    fi
    sleep 0.1
done
if ! grep -q "finte>" "$OUT" 2>/dev/null; then
    echo "network test: shell prompt did not appear"
    tail -20 "$OUT"
    kill "$QPID" 2>/dev/null || true
    exit 1
fi

printf 'net dhcp\n' >&3 || true
for _ in $(seq 1 300); do
    if grep -q "net: dhcp ip" "$OUT" 2>/dev/null; then
        break
    fi
    if ! kill -0 "$QPID" 2>/dev/null; then
        break
    fi
    sleep 0.1
done
printf 'netuser\n' >&3 || true
for _ in $(seq 1 300); do
    if grep -q "user net: OK" "$OUT" 2>/dev/null; then
        break
    fi
    if ! kill -0 "$QPID" 2>/dev/null; then
        break
    fi
    sleep 0.1
done
printf 'netudp\n' >&3 || true
for _ in $(seq 1 300); do
    if grep -q "user udp: OK" "$OUT" 2>/dev/null; then
        break
    fi
    if ! kill -0 "$QPID" 2>/dev/null; then
        break
    fi
    sleep 0.1
done
printf 'shutdown\n' >&3 || true
for _ in $(seq 1 100); do
    if grep -q "power off" "$OUT" 2>/dev/null; then
        break
    fi
    sleep 0.1
done
exec 3>&-
kill "$QPID" 2>/dev/null || true
wait "$QPID" 2>/dev/null || true

if ! grep -q "net: dhcp ip 10.0.2.15" "$OUT"; then
    echo "network test: DHCP did not assign the QEMU lease"
    grep -a "net:" "$OUT" | tail -10
    exit 1
fi
if ! grep -q "user net: OK" "$OUT"; then
    echo "network test: userland client did not complete the TCP exchange"
    tail -20 "$OUT"
    exit 1
fi
if ! grep -q "data=b'finte-hello'" "$LOG"; then
    echo "network test: host did not receive the guest payload"
    cat "$LOG"
    exit 1
fi
if ! grep -q "hello-from-host" "$OUT"; then
    echo "network test: guest did not receive the host payload"
    tail -20 "$OUT"
    exit 1
fi
if ! grep -q "user udp: OK" "$OUT"; then
    echo "network test: userland UDP client did not complete"
    tail -20 "$OUT"
    exit 1
fi
if ! grep -q "data=b'finte-udp'" "$UDP_LOG"; then
    echo "network test: host did not receive the UDP payload"
    cat "$UDP_LOG"
    exit 1
fi
if ! grep -q "udp-from-host" "$OUT"; then
    echo "network test: guest did not receive the UDP reply"
    tail -20 "$OUT"
    exit 1
fi

echo "network TCP/UDP test: OK"
