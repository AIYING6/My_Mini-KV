#!/usr/bin/env bash
set -euo pipefail
build="${1:-build}"; port="${MINIKV_PORT:-19091}"; db="${TMPDIR:-/tmp}/minikv_tcp_demo_$$"; rm -rf "$db"
"$build/bin/minikv-server" "$db" "$port" 2 >"$db.server.log" 2>&1 & pid=$!
trap 'kill "$pid" 2>/dev/null || true; wait "$pid" 2>/dev/null || true; rm -rf "$db" "$db.server.log"' EXIT
python3 - "$port" <<'PYINNER'
import socket,sys,time
p=int(sys.argv[1])
for _ in range(100):
    try:
        s=socket.create_connection(("127.0.0.1",p),timeout=.2);break
    except OSError: time.sleep(.02)
else: raise SystemExit("server did not start")
f=s.makefile("rwb",buffering=0)
def cmd(line, expect=None):
    f.write(line+b"\n"); out=f.readline().decode().rstrip()
    print(out)
    if expect is not None and out!=expect: raise SystemExit(f"expected {expect!r}, got {out!r}")
    return out
cmd(b"PING", "OK PONG")
cmd(b"PUT alpha one", "OK")
cmd(b"PUT bravo two", "OK")
cmd(b"PUT charlie three", "OK")
cmd(b"GET alpha", "OK one")
# SCAN is ascending; SCAN_REVERSE is the exact mirror over the same range.
cmd(b"SCAN a z", "OK alpha=one bravo=two charlie=three")
cmd(b"SCAN_REVERSE a z", "OK charlie=three bravo=two alpha=one")
# Tombstones are suppressed in both directions.
cmd(b"DELETE bravo", "OK")
cmd(b"SCAN a z", "OK alpha=one charlie=three")
cmd(b"SCAN_REVERSE a z", "OK charlie=three alpha=one")
cmd(b"GET alpha", "OK one")
cmd(b"QUIT", "OK")
s.close()
PYINNER
