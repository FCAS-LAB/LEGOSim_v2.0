#!/usr/bin/env bash
set -Eeuo pipefail
BENCH="$(cd -- "$(dirname -- "${BASH_SOURCE[0]}")" && pwd)"
exec "$BENCH/run.sh" --profile-window "${PROFILE_WINDOW:-40000}" --phase-cycles "${PHASE_CYCLES:-400000}" --workers "${NOI_WORKERS:-1}" "$@"
