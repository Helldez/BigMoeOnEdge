#!/usr/bin/env bash
# The Actions cache key of a GPU module gpu-modules.yml builds, for the commit checked out:
#
#   bash scripts/gpu-module-key.sh cuda linux-x86_64
#   bash scripts/gpu-module-key.sh hip linux-x86_64
#
# The toolkit, the pinned llama.cpp commit, and a digest of the files that decide how the module is
# configured and built: a release that did not move them gets the same bytes. The top-level
# CMakeLists' project() line is left out: it carries the version, which moves with every release
# and changes nothing here. gpu-modules.yml restores and saves under this key, and
# scripts/gpu-cache-check.sh asks whether main holds it; one formula for both.
set -euo pipefail
KIND="${1:?usage: gpu-module-key.sh cuda|hip <target>}"
TARGET="${2:?usage: gpu-module-key.sh cuda|hip <target>}"
cd "$(git rev-parse --show-toplevel)"
WF=.github/workflows/gpu-modules.yml

# The toolkit versions, as gpu-modules.yml installs them: its CUDA_VERSION and its ROCm image.
CUDA="$(sed -n 's/^  CUDA_VERSION: *//p' "$WF" | tr -d "\r\"'")"
ROCM="$(sed -n 's|^ *container: rocm/dev-ubuntu-22.04:||p' "$WF" | tr -d '\r')"
[ -n "$CUDA" ] && [ -n "$ROCM" ] || { echo "gpu-module-key.sh: no toolkit version in $WF" >&2; exit 1; }

LLAMA="$(git rev-parse HEAD:third_party/llama.cpp)"
digest() {
    { sed '/^project(/d' CMakeLists.txt; cat "$WF" scripts/gpu-module-key.sh "$@"; } |
        tr -d '\r' | { sha256sum 2>/dev/null || shasum -a 256; } | cut -c1-16
}
case "$KIND" in
    cuda) echo "gpu-cuda-$TARGET-$CUDA-$LLAMA-$(digest scripts/fetch-cuda-redist.py cmake/llama_targets.cmake)" ;;
    hip)  echo "gpu-hip-$TARGET-rocm$ROCM-$LLAMA-$(digest scripts/llama-targets.py cmake/llama_targets.cmake)" ;;
    *)    echo "gpu-module-key.sh: no module kind '$KIND'" >&2; exit 2 ;;
esac
