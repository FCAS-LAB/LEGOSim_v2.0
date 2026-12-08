#!/usr/bin/env bash
set -Eeuo pipefail
BENCH="$(cd -- "$(dirname -- "${BASH_SOURCE[0]}")" && pwd)"
exec "$BENCH/run.sh" --sweep "$@"
