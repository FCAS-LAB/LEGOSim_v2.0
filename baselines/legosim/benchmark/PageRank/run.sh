#!/usr/bin/env bash
set -Eeuo pipefail
BENCH_DIR="$(cd -- "$(dirname -- "${BASH_SOURCE[0]}")" && pwd)"
exec "$BENCH_DIR/../run.sh" --benchmark "$(basename "$BENCH_DIR")" "$@"
