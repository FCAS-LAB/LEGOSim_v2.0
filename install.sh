#!/usr/bin/env bash
set -Eeuo pipefail
ROOT="$(cd -- "$(dirname -- "${BASH_SOURCE[0]}")" && pwd)"
cd "$ROOT"
export SIMULATOR_ROOT="$ROOT"
JOBS=4
SELECTED=()
WITH_DEPS=0
WITH_DISTRIBUTED=OFF
DRY_RUN=0
usage() {
    cat <<'HELP'
Usage: ./install.sh [--simulators LIST | --all] [--jobs N] [--deps] [--distributed] [--dry-run]
  LIST: interchiplet,popnet,sniper,gpgpu-sim (comma separated)
  Default: interchiplet,popnet; controller is always installed.
  --all               Install all supported simulator backends and distributed controller.
  --distributed       Also build the optional ZeroMQ multi-server controller.
  --deps              Install Debian/Ubuntu build prerequisites (uses sudo if needed).
  --dry-run           Print selected build commands without changing files.
  --help              Show this help.
CUDA is needed only when selecting gpgpu-sim. Backend downloads may require internet.
HELP
}
while (($#)); do
    case "$1" in
        --simulators) IFS=',' read -r -a SELECTED <<< "${2:?Missing simulator list}"; shift 2 ;;
        --all) SELECTED=(interchiplet popnet sniper gpgpu-sim); WITH_DISTRIBUTED=ON; shift ;;
        --distributed) WITH_DISTRIBUTED=ON; shift ;;
        --jobs|-j) JOBS="${2:?Missing job count}"; shift 2 ;;
        --deps) WITH_DEPS=1; shift ;;
        --dry-run) DRY_RUN=1; shift ;;
        --help|-h) usage; exit 0 ;;
        *) echo "Unknown option: $1" >&2; usage >&2; exit 2 ;;
    esac
done
[[ "$JOBS" =~ ^[1-9][0-9]*$ ]] || { echo 'Invalid job count' >&2; exit 2; }
((${#SELECTED[@]})) || SELECTED=(interchiplet popnet)
for sim in "${SELECTED[@]}"; do
    case "$sim" in interchiplet|popnet|sniper|gpgpu-sim) ;; *) echo "Unknown simulator: $sim" >&2; exit 2 ;; esac
done
run() { printf '+ '; printf '%q ' "$@"; printf '\n'; if (( !DRY_RUN )); then "$@"; fi; }
if (( !DRY_RUN )); then
    mkdir -p artifact/logs
    exec > >(tee -a "artifact/logs/install-$(date -u +%Y%m%dT%H%M%SZ).log") 2>&1
fi
if (( !DRY_RUN )); then
    set +u
    source "$ROOT/setup_env.sh"
    set -u
fi
if ((WITH_DEPS)); then
    PRIV=(); ((EUID == 0)) || PRIV=(sudo)
    run "${PRIV[@]}" apt-get update
    run "${PRIV[@]}" apt-get install -y build-essential cmake git pkg-config wget curl bzip2 xz-utils libboost-all-dev libzmq3-dev zlib1g-dev libbz2-dev python3 python3-dev python3-pip python3-setuptools python2.7 python2.7-dev libsqlite3-dev libelf-dev libgl1-mesa-dev libglu1-mesa-dev xutils-dev m4 bison flex
    if [[ "$WITH_DISTRIBUTED" == ON && ! -f /usr/include/zmq.hpp && ! -f /usr/local/include/zmq.hpp ]]; then
        run "${PRIV[@]}" apt-get install -y cppzmq-dev
    fi
fi
ensure_module() {
    local module="$1" patch="${2:-}"
    # A source archive includes populated modules without Git metadata.
    if [[ ! -e "$module/.git" && ! -f "$module/CMakeLists.txt" && ! -f "$module/Makefile" && ! -f "$module/SConstruct" ]]; then
        run git submodule update --init --recursive -- "$module"
    fi
    if [[ -n "$patch" && -s "$patch" ]]; then
        if ((DRY_RUN)); then echo "+ apply patch if not already applied: $patch";
        elif git -C "$module" apply --reverse --check "$ROOT/$patch" >/dev/null 2>&1; then echo "Patch already applied: $module";
        else git -C "$module" apply --check "$ROOT/$patch"; run git -C "$module" apply "$ROOT/$patch"; fi
    fi
}
for module in interchiplet/thirdparty/CLI11 interchiplet/thirdparty/spdlog interchiplet/thirdparty/yaml-cpp; do ensure_module "$module"; done
run cmake -S interchiplet -B interchiplet/build -DBUILD_DISTRIBUTED="$WITH_DISTRIBUTED" -DCMAKE_BUILD_TYPE=Release
run cmake --build interchiplet/build -j "$JOBS"
HEADER_HASH="$(find interchiplet/includes -name '*.h' -type f -print0 | sort -z | xargs -0 sha256sum | sha256sum | cut -d' ' -f1)"
refresh_backend_headers() {
    local backend="$1"; shift
    if ((DRY_RUN)); then echo "+ refresh $backend objects if integration headers changed"; return; fi
    mkdir -p .build-state
    local stamp=".build-state/headers.v2.$backend"
    if [[ ! -f "$stamp" || "$(cat "$stamp")" != "$HEADER_HASH" ]]; then
        for source in "$@"; do [[ ! -f "$source" ]] || touch "$source"; done
    fi
}
record_backend_headers() {
    if (( !DRY_RUN )); then printf '%s\n' "$HEADER_HASH" > ".build-state/headers.v2.$1"; fi
}
for sim in "${SELECTED[@]}"; do
    case "$sim" in
        interchiplet) ;;
        popnet)
            ensure_module popnet_chiplet interchiplet/patch/popnet_chiplet.diff
            run cmake -S popnet_chiplet -B popnet_chiplet/build -DCMAKE_BUILD_TYPE=Release
            run cmake --build popnet_chiplet/build -j "$JOBS" ;;
        sniper)
            ensure_module snipersim interchiplet/patch/snipersim.diff
            refresh_backend_headers sniper snipersim/sift/recorder/syscall_modeling.cc snipersim/common/core/syscall_model.cc snipersim/common/system/core_manager.cc snipersim/common/system/simulator.cc
            run make -C snipersim -j "$JOBS"
            record_backend_headers sniper ;;
        gpgpu-sim)
            ensure_module gpgpu-sim interchiplet/patch/gpgpu-sim.diff
            if ((DRY_RUN)); then echo '+ source setup_env.sh from repository root; make -C gpgpu-sim';
            else
                command -v nvcc >/dev/null || [[ -x "${CUDA_INSTALL_PATH:-/usr/local/cuda}/bin/nvcc" ]] || { echo 'CUDA toolkit not found' >&2; exit 1; }
                set +u
                source "$ROOT/setup_env.sh"
                set -u
                refresh_backend_headers gpgpu-sim gpgpu-sim/libcuda/cuda_runtime_api.cc gpgpu-sim/src/gpgpu-sim/gpu-sim.cc
                run make -C gpgpu-sim -j "$JOBS"
                record_backend_headers gpgpu-sim
            fi ;;

    esac
done
echo 'Installation completed. Run: python3 tests/ae/run.py'
