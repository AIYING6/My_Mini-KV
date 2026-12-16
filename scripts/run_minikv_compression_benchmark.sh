#!/usr/bin/env bash
set -euo pipefail

if [[ $# -lt 1 || $# -gt 2 ]]; then
  echo "usage: $0 <minikv-workload-benchmark> [output-dir]" >&2
  exit 2
fi

BENCHMARK="$1"
OUTPUT_DIR="${2:-benchmark-output/minikv-compression}"
mkdir -p "$OUTPUT_DIR"

OPERATIONS="${MINIKV_COMPRESSION_OPERATIONS:-10000}"
KEYS="${MINIKV_COMPRESSION_KEYS:-10000}"
VALUE_BYTES="${MINIKV_COMPRESSION_VALUE_BYTES:-4096}"
THREADS="${MINIKV_COMPRESSION_THREADS:-1}"
ZSTD_LEVEL="${MINIKV_ZSTD_LEVEL:-3}"
GROUP_COMMIT_DELAY_US="${MINIKV_COMPRESSION_GROUP_COMMIT_DELAY_US:-0}"
REPEATS="${MINIKV_COMPRESSION_REPEATS:-3}"

run_case() {
  local pattern="$1"
  local compression="$2"
  local run="$3"
  local output="$OUTPUT_DIR/${pattern}-${compression}-run${run}.txt"
  "$BENCHMARK" "$OUTPUT_DIR/db-${pattern}-${compression}-run${run}" fillrandom \
    "$OPERATIONS" "$KEYS" "$VALUE_BYTES" "$THREADS" 0 \
    "--compression=${compression}" "--zstd-level=${ZSTD_LEVEL}" \
    "--group-commit-delay-us=${GROUP_COMMIT_DELAY_US}" \
    "--value-pattern=${pattern}" >"$output"
  cat "$output"
}

for pattern in repeat pseudo-random; do
  for compression in none zstd; do
    for ((run = 1; run <= REPEATS; ++run)); do
      run_case "$pattern" "$compression" "$run"
    done
  done

  python3 - "$OUTPUT_DIR" "$pattern" "$REPEATS" <<'PY'
import statistics
import sys
from pathlib import Path

root = Path(sys.argv[1])
pattern = sys.argv[2]
repeats = int(sys.argv[3])

def load(path):
    result = {}
    for line in path.read_text().splitlines():
        if "=" in line:
            key, value = line.split("=", 1)
            result[key] = value
    return result

def rows(compression):
    return [load(root / f"{pattern}-{compression}-run{run}.txt")
            for run in range(1, repeats + 1)]

def median(data, key):
    return statistics.median(float(row[key]) for row in data)

plain = rows("none")
zstd = rows("zstd")
plain_bytes = int(plain[0]["sstable_bytes"])
zstd_bytes = int(zstd[0]["sstable_bytes"])
plain_db_bytes = int(plain[0]["database_bytes"])
zstd_db_bytes = int(zstd[0]["database_bytes"])
space_saving = 0.0 if plain_bytes == 0 else 100.0 * (plain_bytes - zstd_bytes) / plain_bytes
database_saving = (0.0 if plain_db_bytes == 0 else
                   100.0 * (plain_db_bytes - zstd_db_bytes) / plain_db_bytes)

plain_put = median(plain, "throughput_ops_s")
zstd_put = median(zstd, "throughput_ops_s")
plain_flush = median(plain, "flush_seconds")
zstd_flush = median(zstd, "flush_seconds")
plain_e2e = median(plain, "end_to_end_ops_s")
zstd_e2e = median(zstd, "end_to_end_ops_s")

put_delta = 0.0 if plain_put == 0 else 100.0 * (zstd_put - plain_put) / plain_put
flush_delta = 0.0 if plain_flush == 0 else 100.0 * (zstd_flush - plain_flush) / plain_flush
e2e_delta = 0.0 if plain_e2e == 0 else 100.0 * (zstd_e2e - plain_e2e) / plain_e2e

summary = [
    f"comparison_pattern={pattern}",
    f"repetitions={repeats}",
    f"group_commit_delay_us={plain[0]['group_commit_delay_us']}",
    f"plain_sstable_bytes={plain_bytes}",
    f"zstd_sstable_bytes={zstd_bytes}",
    f"space_saving_percent={space_saving:.2f}",
    f"plain_database_bytes={plain_db_bytes}",
    f"zstd_database_bytes={zstd_db_bytes}",
    f"database_space_saving_percent={database_saving:.2f}",
    f"plain_put_throughput_median={plain_put:.2f}",
    f"zstd_put_throughput_median={zstd_put:.2f}",
    f"put_throughput_delta_percent={put_delta:.2f}",
    f"plain_flush_seconds_median={plain_flush:.6f}",
    f"zstd_flush_seconds_median={zstd_flush:.6f}",
    f"flush_time_delta_percent={flush_delta:.2f}",
    f"plain_end_to_end_ops_s_median={plain_e2e:.2f}",
    f"zstd_end_to_end_ops_s_median={zstd_e2e:.2f}",
    f"end_to_end_throughput_delta_percent={e2e_delta:.2f}",
]
text = "\n".join(summary) + "\n"
print(text, end="")
(root / f"{pattern}-summary.txt").write_text(text)
PY
done
