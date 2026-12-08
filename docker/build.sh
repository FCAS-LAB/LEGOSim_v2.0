#!/usr/bin/env bash
set -euo pipefail
HERE="$(cd -- "$(dirname -- "${BASH_SOURCE[0]}")" && pwd)"
exec docker build --tag "${LEGOSIM_V2_IMAGE:-legosim-v2-artifact:u1804}" "$@" "$HERE"
