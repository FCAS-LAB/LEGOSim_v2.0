#!/usr/bin/env bash
set -Eeuo pipefail
BENCH="$(cd -- "$(dirname -- "${BASH_SOURCE[0]}")" && pwd)"
cd "$BENCH/../.."
set +u
source setup_env.sh >/dev/null
set -u
make -C "$BENCH" all >&2
exec python3 "$BENCH/run.py" "$@"
