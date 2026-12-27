#!/bin/bash
set -u
cd "$(dirname "$0")/.." || exit 1
mkdir -p build
rm -f build/cli.log

(
    sleep 10
    printf 'uname\nls\ncat hello.txt\nwc hello.txt\nucat readme.txt\nhwtest\ndemo\nfinter\nfresco\ncompat\nstacktest\naslrtest\nshutdown\n'
) | timeout 120 qemu-system-x86_64 -m 256M -smp 4 \
    -drive format=raw,file=build/finte.img,if=ide,index=0,media=disk \
    -boot c -display none -serial stdio -monitor none -no-reboot \
    -device isa-debug-exit,iobase=0xf4,iosize=0x04 \
    > build/cli.log 2>&1 || true

if grep -q "pipeline=OK" build/cli.log &&
   grep -q "persona=OK" build/cli.log &&
   grep -q "stack grow: OK" build/cli.log &&
   [ "$(grep -o 'aslr: 0x[0-9a-f]*' build/cli.log | sort -u | wc -l)" -ge 2 ] &&
   grep -q "hello.txt" build/cli.log &&
   grep -q "wc: hello.txt lines=3 words=18 bytes=103" build/cli.log &&
   grep -Fq 'The core has no path namespace: this ramdisk is persona policy.' build/cli.log &&
   grep -Fq '[finter] compiled and running' build/cli.log &&
   grep -Fq '[finter] OK' build/cli.log &&
   grep -Fq '[fresco] 2d=OK 3d=OK rtt=OK parallel=OK fpctx=OK' build/cli.log &&
   grep -Fq '[fresco] OK' build/cli.log &&
   grep -q "\[hw\] PASS" build/cli.log &&
   grep -Eq "\[hw\] smp stress=OK flows=4 workers=8 roundtrips=96 messages=192 allocs=192 caps=192 pages=192 cpus=[2-9] lockdep=OK" build/cli.log &&
   grep -Eq "\[hw\] smp sustained=OK rounds=64 flows=256 workers=512 roundtrips=6144 messages=12288 allocs=12288 caps=12288 pages=12288 cpus=[2-9] lockdep=OK" build/cli.log &&
   grep -Eq "\[post\] lockdep: locks=[1-9][0-9]* acquired=[1-9][0-9]* violations=0 self-test=OK" build/cli.log &&
   grep -q "Finte 0.3.1" build/cli.log &&
   grep -q "Finte (base) 0.3.1" build/cli.log; then
    echo "CLI boot test: OK"
    grep -E "Finte \(base\) 0.3.1|Finte 0.3.1|hello.txt|pipeline=OK|persona=OK|\[hw\]|bye" build/cli.log
    exit 0
fi

echo "CLI boot test: FAILED"
cat build/cli.log
exit 1
