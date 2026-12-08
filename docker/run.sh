#!/usr/bin/env bash
set -euo pipefail
ROOT="$(cd -- "$(dirname -- "${BASH_SOURCE[0]}")/.." && pwd)"
TTY=(); if [[ -t 0 && -t 1 ]]; then TTY=(-it); fi
CPUSET=(); if [[ -n "${LEGOSIM_V2_CPUSET:-}" ]]; then CPUSET=(--cpuset-cpus "$LEGOSIM_V2_CPUSET"); fi
(($#)) || set -- bash
exec docker run --rm --init "${TTY[@]}" "${CPUSET[@]}" --user "$(id -u):$(id -g)" \
    --volume "$ROOT:/workspace/sim" --workdir /workspace/sim \
    --entrypoint /bin/bash "${LEGOSIM_V2_IMAGE:-legosim-v2-artifact:u1804}" -c 'exec "$@"' _ "$@"
