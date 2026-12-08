#!/usr/bin/env bash
set -Eeuo pipefail
ROOT="$(cd -- "$(dirname -- "${BASH_SOURCE[0]}")/.." && pwd)"
ENGINE=legosim_v2
NEXT=0
for arg in "$@"; do
    if ((NEXT)); then ENGINE="$arg"; NEXT=0
    else case "$arg" in --engine) NEXT=1 ;; --engine=*) ENGINE="${arg#--engine=}" ;; esac; fi
done
SIM_ROOT="$ROOT"
[[ "$ENGINE" != legosim ]] || SIM_ROOT="$ROOT/baselines/legosim"
cd "$SIM_ROOT"
set +u
source setup_env.sh >/dev/null
set -u
exec python3 "$ROOT/benchmark/common/run.py" "$@"
