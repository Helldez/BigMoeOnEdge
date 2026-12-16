#!/usr/bin/env bash
# Build bmoe-cli and bmoe-server with the Hexagon NPU, Vulkan and OpenCL backends, inside upstream's
# Snapdragon toolchain container
# (ghcr.io/snapdragon-toolchain/arm64-android, which carries the NDK and the Hexagon SDK; no
# Qualcomm account needed). This is the release recipe: .github/workflows/release-apk.yml runs it.
# From the host:
#
#   docker run --rm -v <repo>:/workspace "$(python3 scripts/llama-targets.py snapdragon-image)" \
#       bash /workspace/scripts/build-hexagon-android.sh
#
# The image is the one llama.cpp's own Android Snapdragon release builds in, read from the pinned
# submodule, so a bump that needs a newer Hexagon SDK brings it along.
#
# From a git worktree whose third_party/llama.cpp is a Windows junction, the junction does not
# resolve inside the container: mount the real submodule over it with a second
# `-v <checkout>/third_party/llama.cpp:/workspace/third_party/llama.cpp`.
#
# Every backend is a module beside the engine, the CPU one once per instruction-set tier with the
# best picked at start-up (BMOE_BACKEND_MODULES, the top-level CMakeLists): a module whose driver
# library the phone lacks is not loaded, and the planner measures what registered. The Hexagon
# backend only registers where the phone has the fastrpc driver, and the engine only opens it when
# the plan arms it for the prefill.
#
# The GPU backends ride in the same build, so the one APK carries every backend a phone may have a
# device for and the planner measures whichever its drivers register (docs/hardware-planning.md).
# scripts/android-gpu-deps.sh fetches what the NDK does not carry for them - the Khronos headers
# and the OpenCL ICD loader, which is what lets a phone without OpenCL start the engine at all.
#
# Output in $OUT (default /workspace/build-hexagon): the CLI, the server, the ggml/llama shared
# libs, the CPU modules, libggml-hexagon.so, one DSP-side skel libggml-htp-v<arch>.so per NPU
# generation ggml-hexagon declares (the backend loads the one matching the phone; the files are
# listed in $OUT/htp-skels.txt, which cmake/llama_targets.cmake writes), libggml-vulkan.so, libggml-opencl.so,
# and this NDK's libc++_shared.so (the one the libs were built against).
# scripts/stage-hexagon-jnilibs.ps1 puts them in the app.
#
#   HTP_ARCHS  only these skels, for a quicker local build (e.g. "v79"; default: every one
#              ggml-hexagon declares, which is what a release ships). htp-skels.txt still lists all.
#   GPU_DEPS   where android-gpu-deps.sh puts the Vulkan and OpenCL dependencies ($OUT/gpu-deps)
set -euo pipefail

OUT="${OUT:-/workspace/build-hexagon}"
GPU_DEPS="${GPU_DEPS:-$OUT/gpu-deps}"

ANDROID_NDK_HOME="$ANDROID_NDK_ROOT" bash "$(dirname "$0")/android-gpu-deps.sh" "$GPU_DEPS"

cmake -S /workspace -B "$OUT" \
  -G Ninja \
  -DCMAKE_TOOLCHAIN_FILE="$ANDROID_NDK_ROOT/build/cmake/android.toolchain.cmake" \
  -DANDROID_ABI=arm64-v8a -DANDROID_PLATFORM=android-29 \
  -DCMAKE_BUILD_TYPE=Release \
  -DCMAKE_C_FLAGS="-D_GNU_SOURCE" -DCMAKE_CXX_FLAGS="-D_GNU_SOURCE" \
  -DBMOE_BUILD_TESTS=OFF -DBMOE_BUILD_SERVER=ON \
  -DGGML_NATIVE=OFF -DGGML_OPENMP=OFF -DGGML_LLAMAFILE=OFF \
  -DGGML_VULKAN=ON -DGGML_OPENCL=ON $(cat "$GPU_DEPS/cmake-flags") \
  -DGGML_HEXAGON=ON \
  -DHEXAGON_SDK_ROOT="$HEXAGON_SDK_ROOT" -DHEXAGON_TOOLS_ROOT="$HEXAGON_TOOLS_ROOT" \
  -DPREBUILT_LIB_DIR=android_aarch64 \
  -DLLAMA_CURL=OFF -DLLAMA_OPENSSL=OFF

# The DSP skels are ExternalProjects and the llama.cpp subdirectory is EXCLUDE_FROM_ALL here:
# bmoe-htp-skels builds every one ggml-hexagon declares (cmake/llama_targets.cmake).
SKELS=(bmoe-htp-skels)
if [ -n "${HTP_ARCHS:-}" ]; then SKELS=(); for v in $HTP_ARCHS; do SKELS+=("htp-$v"); done; fi
cmake --build "$OUT" --target bmoe-cli bmoe-server "${SKELS[@]}" -j "$(nproc)"

cp -f "$ANDROID_NDK_ROOT/toolchains/llvm/prebuilt/linux-x86_64/sysroot/usr/lib/aarch64-linux-android/libc++_shared.so" "$OUT/"
echo "built:"
find "$OUT" -maxdepth 6 \( -name 'bmoe-cli' -o -name 'bmoe-server' -o -name 'lib*.so' \) -newer "$OUT/CMakeCache.txt" | sort
