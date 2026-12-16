#!/usr/bin/env bash
set -euo pipefail
build="${1:-build}"; rounds="${MINIKV_SOAK_ROUNDS:-20}"; ops="${MINIKV_SOAK_OPS:-2000}"
for ((i=1;i<=rounds;i++)); do "$build/bin/minikv-benchmark" "$ops" >/dev/null; done
echo "SOAK_OK rounds=$rounds ops_per_round=$ops"
