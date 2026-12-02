#!/bin/bash
# Boot the BIOS image with a PCnet NIC, run the TCP client against a host
# loopback server, and verify both directions of the exchange.
set -u
cd "$(dirname "$0")/.." || exit 1
mkdir -p build

QEMU=${QEMU:-qemu-system-x86_64}
PORT=${NET_PORT:-45678}
LOG=build/net-server.log
OUT=build/net-test.log
IMG=build/finte.img

rm -f "$LOG" "$OUT"
python3 tools/net_echo_server.py "$PORT" "$LOG" &
SERVER=$!
trap 'kill "$SERVER" 2>/dev/null || true' EXIT

for _ in $(seq 1 50); do
    [ -f "$LOG" ] && break
    sleep 0.1
done
if [ ! -f "$LOG" ]; then
    echo "network test: server did not start"
    exit 1
fi

if [ "$PORT" != "45678" ]; then
    echo "network test: the userland client uses port 45678"
    exit 1
fi
(sleep 4; echo "netuser"; sleep 10; echo "shutdown") |
    timeout 40 "$QEMU" -m 256M \
        -drive format=raw,file="$IMG",if=ide,index=0,media=disk \
        -boot c -display none -serial stdio -monitor none -no-reboot \
        -netdev user,id=n0 -device pcnet,netdev=n0 >"$OUT" 2>&1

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

echo "network TCP test: OK"
