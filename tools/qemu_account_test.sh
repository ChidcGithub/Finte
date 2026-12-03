#!/bin/bash
# Multi-user login and file-isolation test on a writable lfc1 image.
set -u
cd "$(dirname "$0")/.." || exit 1
mkdir -p build

SRC=build/account-root-src
IMG=build/account-root.img
LOG=build/account.log
FIFO=${TMPDIR:-/tmp}/finte-account-$$.in

rm -rf "$SRC" "$IMG" "$LOG" "$FIFO"
mkdir -p "$SRC/etc" "$SRC/home/alice" "$SRC/home/bob" "$SRC/root"

cat > "$SRC/etc/passwd" <<'EOF'
root:0:0:/root
alice:1000:1000:/home/alice
bob:1001:1001:/home/bob
EOF

# SHA-256 of alicepw, bobpw and rootpw.
cat > "$SRC/etc/shadow" <<'EOF'
root:bd6eab916cf4a50484a8ce694156d1cc08ed347992eec5d3aff47167b6d8cb7f
alice:6624974ea2baffac164422e4490376c1c31313cd97724ae8ce62fb3f0a0370f2
bob:e8f318657ce39ec4edeecbbee28fd72dea2261d8a6b2155ce4977393e0ea721b
EOF

printf 'alice-secret\n' > "$SRC/home/alice/alice.txt"
printf 'bob-secret\n' > "$SRC/home/bob/bob.txt"
printf 'public\n' > "$SRC/public.txt"

cat > "$SRC/.lfc1-meta.json" <<'EOF'
{
  "root": {"mode": 448, "uid": 0, "gid": 0, "mtime": 1700000000},
  "home": {"mode": 493, "uid": 0, "gid": 0, "mtime": 1700000000},
  "home/alice": {"mode": 448, "uid": 1000, "gid": 1000, "mtime": 1700000000},
  "home/alice/alice.txt": {"mode": 384, "uid": 1000, "gid": 1000, "mtime": 1700000000},
  "home/bob": {"mode": 448, "uid": 1001, "gid": 1001, "mtime": 1700000000},
  "home/bob/bob.txt": {"mode": 384, "uid": 1001, "gid": 1001, "mtime": 1700000000},
  "public.txt": {"mode": 420, "uid": 0, "gid": 0, "mtime": 1700000000}
}
EOF

python3 tools/mklfc1.py --source "$SRC" --out "$IMG" --label ACCOUNT \
    --size 4194304 >/dev/null || exit 1

mkfifo "$FIFO" || exit 1
timeout 90 qemu-system-x86_64 -m 256M -smp 2 \
    -drive format=raw,file=build/finte.img,if=ide,index=0,media=disk \
    -drive format=raw,file="$IMG",if=ide,index=1,media=disk \
    -boot c -display none -serial stdio -monitor none -no-reboot \
    -device isa-debug-exit,iobase=0xf4,iosize=0x04 \
    < "$FIFO" > "$LOG" 2>&1 &
QPID=$!
exec 3<>"$FIFO"
for _ in $(seq 1 300); do
    grep -q "finte>" "$LOG" 2>/dev/null && break
    kill -0 "$QPID" 2>/dev/null || break
    sleep 0.1
done
if ! grep -q "finte>" "$LOG" 2>/dev/null; then
    echo "account test: shell prompt did not appear"
    tail -30 "$LOG"
    kill "$QPID" 2>/dev/null || true
    exit 1
fi

printf 'mount hd1 /\nlogin alice wrongpw\nid\nlogin alice alicepw\nid\ncat /home/alice/alice.txt\ncat /home/bob/bob.txt\nls /home/bob\nwrite /home/bob/evil.txt nope\nwrite /home/alice/note.txt alice-ok\nstat /home/alice/note.txt\nlogout\nlogin bob bobpw\ncat /home/bob/bob.txt\ncat /home/alice/alice.txt\nwrite /home/alice/evil.txt nope\nlogout\nstat /home/alice/note.txt\ncat /home/alice/note.txt\nshutdown\n' >&3 || true
exec 3>&-
for _ in $(seq 1 600); do
    grep -q "power off" "$LOG" 2>/dev/null && break
    kill -0 "$QPID" 2>/dev/null || break
    sleep 0.1
done
kill "$QPID" 2>/dev/null || true
wait "$QPID" 2>/dev/null || true
rm -f "$FIFO"

fail() {
    echo "account test: $1"
    tail -80 "$LOG"
    exit 1
}
grep -q "login: permission denied" "$LOG" || fail "wrong password was accepted"
grep -q "id: uid=0 gid=0 user=root" "$LOG" || fail "failed login changed the session"
grep -q "login: alice uid=1000 gid=1000 home=/home/alice" "$LOG" ||
    fail "alice login failed"
grep -q "alice-secret" "$LOG" || fail "alice could not read her file"
grep -q "login: bob uid=1001 gid=1001 home=/home/bob" "$LOG" ||
    fail "bob login failed"
grep -q "bob-secret" "$LOG" || fail "bob could not read his file"
[ "$(grep -c 'permission denied' "$LOG")" -ge 5 ] ||
    fail "cross-user access was not denied"
grep -q "name=/home/alice/note.txt.*perm=0644 uid=1000 gid=1000" "$LOG" ||
    fail "alice-created file has the wrong owner"
grep -q "alice-ok" "$LOG" || fail "alice-created file did not persist"

echo "account isolation test: OK"
grep -a -E "login:|id:|permission denied|perm=0644 uid=1000" "$LOG" | tail -20
