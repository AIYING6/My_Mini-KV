#!/usr/bin/env bash
set -euo pipefail
ROOT_DIR=$(cd "$(dirname "$0")/.." && pwd)
BUILD_DIR=${1:-$ROOT_DIR/build}
BIN="$BUILD_DIR/bin/minikv-crash-worker"
OUT=${CRASH_OUT:-"$ROOT_DIR/benchmark-output/crash-matrix"}
mkdir -p "$OUT"
points=(after_wal_sync after_sstable_build before_manifest_save after_manifest_save before_wal_reclaim before_compaction_manifest)
ROUNDS=${CRASH_ROUNDS:-3}
pass=0
total=0
: > "$OUT/matrix.log"
for point in "${points[@]}"; do
  for round in $(seq 1 "$ROUNDS"); do
    total=$((total+1))
    work="$OUT/${point}_${round}"
    rm -rf "$work"; mkdir -p "$work/db"
    set +e
    "$BIN" crash "$point" "$work/db" "$work/progress.txt" >"$work/crash.log" 2>&1
    rc=$?
    set -e
    if [[ $rc -ne 137 ]]; then
      echo "FAIL point=$point round=$round crash_rc=$rc" | tee -a "$OUT/matrix.log"
      continue
    fi
    if "$BIN" verify "$work/db" "$work/progress.txt" >"$work/verify.log" 2>&1; then
      pass=$((pass+1))
      frontier=$(sed -n 's/.*frontier=//p' "$work/verify.log" | tail -1)
      echo "PASS point=$point round=$round crash_rc=$rc frontier=$frontier" | tee -a "$OUT/matrix.log"
    else
      echo "FAIL point=$point round=$round verify" | tee -a "$OUT/matrix.log"
    fi
  done
done
echo "DETERMINISTIC_CRASH_MATRIX total=$total passed=$pass" | tee -a "$OUT/matrix.log"
[[ $pass -eq $total ]]
