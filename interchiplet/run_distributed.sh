#!/usr/bin/env bash
set -Eeuo pipefail
ROOT="$(cd -- "$(dirname -- "${BASH_SOURCE[0]}")/.." && pwd)"
if (($#)) && [[ "$1" != --* ]]; then
    config="$1"; shift
    exec "$ROOT/benchmark/distributed/run.sh" --config "$config" "$@"
fi
exec "$ROOT/benchmark/distributed/run.sh" "$@"
