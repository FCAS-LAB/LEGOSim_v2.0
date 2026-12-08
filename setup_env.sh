# Source this file from the repository root.
export SIMULATOR_ROOT="$(pwd)"
export CUDA_INSTALL_PATH="${CUDA_INSTALL_PATH:-/usr/local/cuda}"
export PATH="$CUDA_INSTALL_PATH/bin:$PATH"
if command -v nvcc >/dev/null 2>&1 && [[ -f gpgpu-sim/setup_environment ]]; then
    source gpgpu-sim/setup_environment
fi
