#!/usr/bin/env bash
set -euo pipefail

SERVER_BIN=${1:?missing minikv-server path}
PORT=${2:-17777}
WORK_DIR=$(mktemp -d)
DB_DIR="$WORK_DIR/db"
SERVER_LOG="$WORK_DIR/server.log"

cleanup() {
  [[ -n "${SERVER_PID:-}" ]] && kill "$SERVER_PID" 2>/dev/null || true
  wait "${SERVER_PID:-}" 2>/dev/null || true
  rm -rf "$WORK_DIR"
}
trap cleanup EXIT

"$SERVER_BIN" "$DB_DIR" "$PORT" 2 >"$SERVER_LOG" 2>&1 &
SERVER_PID=$!

python3 - "$PORT" <<'PY'
import socket
import sys
import time

port = int(sys.argv[1])
deadline = time.time() + 10
while time.time() < deadline:
    try:
        conn = socket.create_connection(("127.0.0.1", port), timeout=1)
        break
    except OSError:
        time.sleep(0.05)
else:
    raise SystemExit("minikv-server did not become ready")

with conn:
    stream = conn.makefile("rwb")
    def command(text):
        stream.write((text + "\n").encode())
        stream.flush()
        return stream.readline().decode().strip()

    assert command("PING") == "OK PONG"
    assert command("HEALTH") == "OK status=ok"
    assert command("PUT v2 health") == "OK"
    stats = command("STATS")
    assert stats.startswith("OK "), stats
    for key in ("writers=", "wal_syncs=", "group_commits=", "write_stalls=", "sstables="):
        assert key in stats, stats
    assert command("QUIT") == "OK"
    print("MINIKV_HEALTH_STATS_OK", stats)
PY

echo "MiniKV health/stats integration demo passed."
