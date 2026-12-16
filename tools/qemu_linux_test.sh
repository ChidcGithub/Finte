#!/bin/bash
# Boot the Linux-personality image and run static and dynamic musl programs.
set -u
cd "$(dirname "$0")/.." || exit 1
mkdir -p build
LOG=build/linux.log
UDP_LOG=build/linux-udp.log
rm -f "$LOG" "$UDP_LOG"
python3 tools/net_udp_echo_server.py 45679 "$UDP_LOG" &
UDP_SERVER=$!
trap 'kill "$UDP_SERVER" 2>/dev/null || true' EXIT

(
    sleep 12
    echo 'linux musl_hello.elf'
    sleep 3
    echo 'linux musl_exec.elf'
    sleep 3
    echo 'mount hd1 /'
    sleep 1
    echo 'linux dyn_hello'
    sleep 3
    echo 'linux dyn_shared'
    sleep 3
    echo 'linux dyn_exec'
    sleep 3
    echo 'linux musl_perm.elf'
    sleep 3
    echo 'linux musl_suid_driver.elf'
    sleep 4
    echo 'linux musl_stack.elf'
    sleep 2
    echo 'linux musl_stack.elf'
    sleep 2
    echo 'linux musl_pthread.elf'
    sleep 6
    echo 'linux linux-sigthread.elf'
    sleep 4
    echo 'linux linux-threads.elf'
    sleep 4
    echo 'linux linux-conform.elf'
    sleep 4
    echo 'linux musl_fork.elf'
    sleep 6
    echo 'linux musl_siginfo.elf'
    sleep 6
    echo 'linux musl_net.elf'
    sleep 12
    echo 'linux musl_tcp.elf'
    sleep 6
    echo 'linux musl_ipv6.elf'
    sleep 4
    echo 'linux musl_futex.elf'
    sleep 4
    echo 'linux linux_negative.elf'
    sleep 3
    echo 'shutdown'
) | timeout 180 qemu-system-x86_64 -m 256M -smp 4 \
    -drive format=raw,file=build/finte-linux.img,if=ide,index=0,media=disk \
    -drive format=raw,file=build/linux-root.img,if=ide,index=1,media=disk \
    -boot c -display none -serial stdio -monitor none -no-reboot \
    -netdev user,id=n0 -device pcnet,netdev=n0 \
    -device isa-debug-exit,iobase=0xf4,iosize=0x04 \
    >"$LOG" 2>&1 || true

if grep -q "file=31 size=103 read0=H map0=H argc=1 arg0=musl_hello.elf" "$LOG" &&
   grep -q "argc=2 arg0=exec-child arg1=extra" "$LOG" &&
   grep -q "arg0=dyn_hello" "$LOG" &&
   grep -q "shared=42" "$LOG" &&
   grep -q "configured=77 fork=1" "$LOG" &&
   grep -q "root_denied=1 user_write=1 user_mtime=1700000" "$LOG" &&
   grep -q "suid real_uid=1000 euid=0 real_gid=1000 egid=0 root_open=1" "$LOG" &&
   grep -q "setgid=0 setuid=0 denied=1 reesc=-1" "$LOG" &&
   grep -q "pie=1" "$LOG" &&
   [ "$(grep -o 'stack=0x[0-9a-f]*' "$LOG" | sort -u | wc -l)" -ge 2 ] &&
   grep -q "pthread value=42 ret=42" "$LOG" &&
   grep -q "\[linux-sigthread\] perthread=1 OK" "$LOG" &&
   grep -q "\[linux-threads\] clone_flow=1 tid=1 tls=1 clear_tid=1 exit_group=1 OK" "$LOG" &&
   grep -q "\[linux-conform\] edge=OK" "$LOG" &&
   grep -q "\[linux-conform\] gap-syscalls=8 OK" "$LOG" &&
   grep -q "fork child=" "$LOG" &&
   grep -q "fork/signal: OK" "$LOG" &&
   grep -q "siginfo sig=10 info=1 alt=1 mask=1 restored=1" "$LOG" &&
   grep -q "siginfo/sigaltstack: OK" "$LOG" &&
   grep -q "getaddrinfo example.com " "$LOG" &&
   grep -q "udp from 10.0.2.2:45679 udp-from-host" "$LOG" &&
   grep -q "linux net: OK" "$LOG" &&
   grep -q "tcp accept4 peer=127.0.0.1:" "$LOG" &&
   grep -q "tcp exchanges=2" "$LOG" &&
   grep -q "tcp server: OK" "$LOG" &&
   grep -q "ipv6 getaddrinfo=::1" "$LOG" &&
   grep -q "ipv6 tcp=ping6/pong6 udp=udp6/reply6" "$LOG" &&
   grep -q "ipv6 loopback: OK" "$LOG" &&
   grep -q "futex empty=0 mismatch=-1 timeout=-1 waiters=2 value=0" "$LOG" &&
   grep -q "futex wait/wake: OK" "$LOG" &&
   grep -q "\[linux-neg\] enosys=1 efault=1 escape=1 arch_gs=1 gate=1 OK" "$LOG" &&
   grep -q "data=b'finte-udp'" "$UDP_LOG" &&
   [ "$(grep -c 'linux: OK' "$LOG")" -ge 8 ]; then
    echo "Linux musl test: OK"
    grep -E "hello from musl|shared=|perm |stack=|pthread value|linux: OK|getaddrinfo|udp from|linux net" "$LOG"
    exit 0
fi

echo "Linux musl test: FAILED"
tail -60 "$LOG"
exit 1
