#!/usr/bin/env bash
set -euo pipefail

ROOT=$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)
BUILD=${1:-$ROOT/build/release}
OUT=${2:-$ROOT/benchmark-output/minikv-rocksdb}
OPS=${KV_BENCH_OPS:-50000}
KEYS=${KV_BENCH_KEYS:-50000}
VALUE_BYTES=${KV_BENCH_VALUE_BYTES:-128}
THREADS=${KV_BENCH_THREADS:-4}
SYNC=${KV_BENCH_SYNC:-0}
WORKLOADS=${KV_BENCH_WORKLOADS:-"fillseq fillrandom readrandom overwrite scan"}
STRICT=${ROCKSDB_BASELINE_STRICT:-0}

MINIKV_BIN="$BUILD/bin/minikv-workload-benchmark"
[[ -x "$MINIKV_BIN" ]] || {
  echo "missing $MINIKV_BIN" >&2
  echo "build it with: cmake --build $BUILD --target minikv-workload-benchmark" >&2
  exit 2
}
mkdir -p "$OUT"

CXX=${CXX:-c++}
ROCKSDB_BIN="$OUT/rocksdb-workload-benchmark"
CXXFLAGS=${ROCKSDB_CXXFLAGS:-}
LDFLAGS=${ROCKSDB_LDFLAGS:-}

if [[ -z "$CXXFLAGS" && -z "$LDFLAGS" ]] && command -v pkg-config >/dev/null 2>&1 && pkg-config --exists rocksdb; then
  CXXFLAGS=$(pkg-config --cflags rocksdb)
  LDFLAGS=$(pkg-config --libs rocksdb)
elif [[ -z "$LDFLAGS" ]] && [[ -f /usr/include/rocksdb/db.h ]] && ldconfig -p 2>/dev/null | grep -q 'librocksdb'; then
  LDFLAGS='-lrocksdb -pthread'
fi

if [[ -z "$LDFLAGS" ]]; then
  echo "ROCKSDB_BASELINE_PENDING reason=rocksdb_development_library_not_found"
  echo "Install a RocksDB development package or set ROCKSDB_CXXFLAGS/ROCKSDB_LDFLAGS." 
  echo "Example: ROCKSDB_CXXFLAGS='-I/path/to/rocksdb/include' ROCKSDB_LDFLAGS='-L/path/to/rocksdb -lrocksdb -pthread' ..."
  if [[ "$STRICT" == "1" ]]; then exit 3; fi
  exit 0
fi

# shellcheck disable=SC2086
"$CXX" -std=c++20 -O3 -DNDEBUG $CXXFLAGS "$ROOT/benchmarks/rocksdb_workload_benchmark.cpp" -o "$ROCKSDB_BIN" $LDFLAGS -pthread

python3 - "$MINIKV_BIN" "$ROCKSDB_BIN" "$OUT" "$OPS" "$KEYS" "$VALUE_BYTES" "$THREADS" "$SYNC" "$WORKLOADS" <<'PY'
import json
import pathlib
import shlex
import subprocess
import sys

mini, rocks, out_s, ops, keys, value_bytes, threads, sync, workloads = sys.argv[1:]
out = pathlib.Path(out_s)
workloads = shlex.split(workloads)

def run(engine, binary, workload):
    db = out / f"db-{engine}-{workload}"
    cmd = [binary, str(db), workload, ops, keys, value_bytes, threads, sync]
    proc = subprocess.run(cmd, check=True, text=True, stdout=subprocess.PIPE, stderr=subprocess.STDOUT)
    parsed = {}
    for line in proc.stdout.splitlines():
        if '=' in line:
            k, v = line.split('=', 1)
            parsed[k.strip()] = v.strip()
    parsed['command'] = cmd
    (out / f"{engine}-{workload}.txt").write_text(proc.stdout, encoding='utf-8')
    return parsed

summary = {
    'contract': {
        'operations': int(ops), 'keys': int(keys), 'value_bytes': int(value_bytes),
        'threads': int(threads), 'sync': int(sync), 'seed': 20260911,
        'note': (
            'Same benchmark contract; engines retain their own implementation defaults '
            'unless explicitly normalized in the adapters. '
            'Physical-over-live ratios are post-flush size snapshots, not '
            'write-amplification measurements.'
        )
    },
    'workloads': []
}
for workload in workloads:
    m = run('minikv', mini, workload)
    r = run('rocksdb', rocks, workload)
    mt = float(m['throughput_ops_s'])
    rt = float(r['throughput_ops_s'])
    msst = int(m['sstable_bytes'])
    rsst = int(r['sstable_bytes'])
    mdb = int(m['database_bytes'])
    rdb = int(r['database_bytes'])

    # Fixed-width keys are exactly 17 bytes ("k" + 16 hex digits). For fill
    # workloads the final live-key count equals operations; prefilled workloads
    # retain the configured key count. These ratios are physical-bytes/live-bytes
    # snapshots, not write-amplification measurements.
    live_entries = int(ops) if workload in ('fillseq', 'fillrandom') else int(keys)
    logical_bytes = live_entries * (17 + int(value_bytes))

    item = {
        'workload': workload,
        'minikv': m,
        'rocksdb': r,
        'minikv_throughput_vs_rocksdb': mt / rt if rt else None,
        'minikv_sstable_bytes_vs_rocksdb': msst / rsst if rsst else None,
        'minikv_database_bytes_vs_rocksdb': mdb / rdb if rdb else None,
        'logical_live_bytes': logical_bytes,
        'minikv_sstable_physical_over_live': msst / logical_bytes if logical_bytes else None,
        'rocksdb_sstable_physical_over_live': rsst / logical_bytes if logical_bytes else None,
        'minikv_database_physical_over_live': mdb / logical_bytes if logical_bytes else None,
        'rocksdb_database_physical_over_live': rdb / logical_bytes if logical_bytes else None,
    }
    summary['workloads'].append(item)
    print(
        f"{workload:10s} "
        f"MiniKV={mt:12.2f} ops/s RocksDB={rt:12.2f} ops/s "
        f"throughput_ratio={mt/rt if rt else 0:.3f} "
        f"sstable_bytes_ratio={msst/rsst if rsst else 0:.3f} "
        f"database_bytes_ratio={mdb/rdb if rdb else 0:.3f}"
    )
(out / 'summary.json').write_text(json.dumps(summary, indent=2), encoding='utf-8')
print(f"ROCKSDB_BASELINE_OK out={out}")
PY
