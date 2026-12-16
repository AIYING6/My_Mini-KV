#!/usr/bin/env bash
set -euo pipefail
build="${1:-build}"
"$build/bin/minikv-io-info"
echo "kernel=$(uname -r)"
if command -v perf >/dev/null 2>&1; then echo "perf=available"; else echo "perf=missing"; fi
if pkg-config --exists liburing 2>/dev/null; then echo "liburing=available"; else echo "liburing=missing (pread remains verified backend)"; fi
