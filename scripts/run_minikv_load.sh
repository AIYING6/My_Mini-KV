#!/usr/bin/env bash
set -euo pipefail

ROOT=$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)
BUILD=${1:-$ROOT/build}
OUT=${2:-$ROOT/benchmark-output/minikv-load}
THREADS=${MINIKV_LOAD_THREADS:-8}
WRITES_PER_THREAD=${MINIKV_LOAD_WRITES_PER_THREAD:-1000}
MAX_GROUP_WRITERS=${MINIKV_LOAD_MAX_GROUP_WRITERS:-32}
GROUP_DELAY_US=${MINIKV_LOAD_GROUP_DELAY_US:-200}

BENCH="$BUILD/bin/minikv-benchmark"
WRITE_BENCH="$BUILD/bin/minikv-write-benchmark"
[[ -x "$BENCH" ]] || { echo "missing $BENCH" >&2; exit 2; }
[[ -x "$WRITE_BENCH" ]] || { echo "missing $WRITE_BENCH" >&2; exit 2; }
mkdir -p "$OUT"
DB_DIR="$OUT/write-db"

{
  echo "build=$BUILD"
  echo "threads=$THREADS"
  echo "writes_per_thread=$WRITES_PER_THREAD"
  echo "max_group_writers=$MAX_GROUP_WRITERS"
  echo "group_delay_us=$GROUP_DELAY_US"
  echo "timestamp=$(date -Iseconds)"
} > "$OUT/environment.log"

"$BENCH" "${MINIKV_LOAD_SEQUENTIAL_OPS:-20000}" \
  | tee "$OUT/sequential.log"
"$WRITE_BENCH" "$DB_DIR" "$THREADS" "$WRITES_PER_THREAD" \
  "$MAX_GROUP_WRITERS" "$GROUP_DELAY_US" \
  | tee "$OUT/concurrent-durable.log"

total=$((THREADS * WRITES_PER_THREAD))
echo "MINIKV_LOAD_OK threads=$THREADS writes=$total out=$OUT" \
  | tee "$OUT/summary.log"
