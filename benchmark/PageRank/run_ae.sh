#!/usr/bin/env bash
# Measured PageRank AE layout; run separately for static, flat and LEGOSim.
set -Eeuo pipefail
BENCH_DIR="$(cd -- "$(dirname -- "${BASH_SOURCE[0]}")" && pwd)"
engine=legosim_v2
sync=static
extra=()
while (($#)); do
    case "$1" in
        --engine|--sync)
            if (($# < 2)); then printf 'Missing value for %s\n' "$1" >&2; exit 2; fi
            if [[ "$1" == --engine ]]; then engine="$2"; else sync="$2"; fi
            shift 2 ;;
        --engine=*) engine="${1#*=}"; shift ;;
        --sync=*) sync="${1#*=}"; shift ;;
        *) extra+=("$1"); shift ;;
    esac
done
args=(--profile ae --load 1 --graph-placement halves --graph-community-gpus 12
      --graph-iterations 30 --workers 1 --profile-window 400000 --phase-cycles 400000
      --timeout 7200 --engine "$engine")
case "$engine" in
    legosim_v2) args+=(--sync "$sync" --gpu-progress-period 1536) ;;
    legosim) args+=(--sync flat) ;;
    *) printf 'Unknown engine: %s\n' "$engine" >&2; exit 2 ;;
esac
exec "$BENCH_DIR/run.sh" "${args[@]}" "${extra[@]}"
