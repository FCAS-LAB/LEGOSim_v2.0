#!/usr/bin/env bash
set -euo pipefail
ROOT="$(cd -- "$(dirname -- "${BASH_SOURCE[0]}")" && pwd)"
for backend in snipersim gpgpu-sim popnet_chiplet; do
    patch="$ROOT/interchiplet/patch/$backend.diff"
    if git -C "$ROOT/$backend" apply --reverse --check "$patch" >/dev/null 2>&1; then continue; fi
    git -C "$ROOT/$backend" apply --check "$patch"
    git -C "$ROOT/$backend" apply "$patch"
done
