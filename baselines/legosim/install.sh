#!/usr/bin/env bash
set -Eeuo pipefail
BASE="$(cd -- "$(dirname -- "${BASH_SOURCE[0]}")" && pwd)"
cd "$BASE"
JOBS=4
SELECTED=(popnet)
while (($#)); do
    case "$1" in
        --simulators) IFS=',' read -r -a SELECTED <<< "${2:?Missing simulator list}"; shift 2 ;;
        --all) SELECTED=(popnet sniper gpgpu-sim); shift ;;
        --jobs|-j) JOBS="${2:?Missing job count}"; shift 2 ;;
        --help|-h) echo 'Usage: ./baselines/legosim/install.sh [--simulators interchiplet,popnet,sniper,gpgpu-sim | --all] [--jobs N]'; exit 0 ;;
        *) echo "Unknown option: $1" >&2; exit 2 ;;
    esac
done
[[ "$JOBS" =~ ^[1-9][0-9]*$ ]] || { echo 'Invalid job count' >&2; exit 2; }
for sim in "${SELECTED[@]}"; do
    case "$sim" in interchiplet|popnet|sniper|gpgpu-sim) ;; *) echo "Unknown backend: $sim" >&2; exit 2 ;; esac
done
mkdir -p logs
exec > >(tee -a "logs/install-$(date -u +%Y%m%dT%H%M%SZ).log") 2>&1
set +u
source ./setup_env.sh
set -u
cmake -S interchiplet -B interchiplet/build -DCMAKE_BUILD_TYPE=Release
cmake --build interchiplet/build --target interchiplet interchiplet_c -j "$JOBS"
HEADER_HASH="$(find interchiplet/includes -name '*.h' -type f -print0 | sort -z | xargs -0 sha256sum | sha256sum | cut -d' ' -f1)"
mkdir -p .build-state
for sim in "${SELECTED[@]}"; do
    stamp=".build-state/headers.$sim"
    if [[ ! -f "$stamp" || "$(cat "$stamp")" != "$HEADER_HASH" ]]; then
        case "$sim" in
            sniper) touch snipersim/sift/recorder/syscall_modeling.cc snipersim/common/core/syscall_model.cc snipersim/common/system/core_manager.cc snipersim/common/system/simulator.cc ;;
            gpgpu-sim) touch gpgpu-sim/libcuda/cuda_runtime_api.cc gpgpu-sim/src/gpgpu-sim/gpu-sim.cc ;;
        esac
    fi
    case "$sim" in
        interchiplet) ;;
        popnet)
            cmake -S popnet_chiplet -B popnet_chiplet/build -DCMAKE_BUILD_TYPE=Release
            cmake --build popnet_chiplet/build -j "$JOBS" ;;
        sniper) make -C snipersim -j "$JOBS" ;;
        gpgpu-sim) make -C gpgpu-sim -j "$JOBS" ;;
    esac
    printf '%s\n' "$HEADER_HASH" > "$stamp"
done
echo "Independent LEGOSim AE installation completed in $BASE"
