#!/usr/bin/env bash
# Static source-level checks for the optional Android Hexagon path.
# This deliberately does not claim that native code built or that HTP ran on a device.
set -euo pipefail
ROOT="$(cd "$(dirname "$0")" && pwd)"
APP="$ROOT/app"

fail() { echo "FAIL: $*" >&2; exit 1; }
need() {
  local file="$1" needle="$2"
  grep -Fq -- "$needle" "$file" || fail "missing '$needle' in ${file#"$ROOT"/}"
}

# App's actual native build switches.
need "$APP/src/main/cpp/CMakeLists.txt" 'option(BMOE_ENABLE_HEXAGON "Enable the optional Hexagon/NPU prefill path" OFF)'
need "$APP/src/main/cpp/CMakeLists.txt" 'set(GGML_HEXAGON ON CACHE BOOL "" FORCE)'
need "$APP/src/main/cpp/CMakeLists.txt" 'target_compile_definitions(onedge-engine PRIVATE BMOE_HAVE_HEXAGON=1)'
need "$APP/src/main/cpp/prebuilt/CMakeLists.txt" 'add_library(onedge-native-prebuilt STATIC noop.cpp)'

# Root-level builder and payload verifier must agree on the split APK layout.
need "$ROOT/build-hexagon-onedge-engine.sh" '-DBMOE_ENABLE_HEXAGON=ON'
need "$ROOT/build-hexagon-onedge-engine.sh" '-DPREBUILT_LIB_DIR="$PREBUILT_LIB_DIR"'
need "$ROOT/build-hexagon-onedge-engine.sh" 'PREBUILT_LIB_DIR="${PREBUILT_LIB_DIR:-android_aarch64}"'
need "$ROOT/build-hexagon-onedge-engine.sh" 'cmake --build "$OUT" --target onedge-engine'
need "$ROOT/build-hexagon-onedge-engine.sh" 'bash "$ROOT/verify-npu-payload.sh"'
need "$ROOT/verify-npu-payload.sh" 'libonedge-engine.so'
need "$ROOT/verify-npu-payload.sh" 'libggml-htp-v73.so'
need "$ROOT/verify-npu-payload.sh" 'QUALCOMM DSP'
need "$ROOT/verify-npu-payload.sh" 'assets directory'
need "$ROOT/verify-npu-payload.sh" 'ggml-hex: Hexagon backend (experimental)'

# CI must transfer both payload directories and validate the actual APK contents.
need "$ROOT/.github/workflows/android-npu.yml" 'workflow_dispatch:'
need "$ROOT/.github/workflows/android-npu.yml" 'bash /workspace/build-hexagon-onedge-engine.sh'
need "$ROOT/.github/workflows/android-npu.yml" 'app/src/main/jniLibs/arm64-v8a/'
need "$ROOT/.github/workflows/android-npu.yml" 'app/src/main/assets/hexagon/'
need "$ROOT/.github/workflows/android-npu.yml" 'path: app/src/main'
need "$ROOT/.github/workflows/android-npu.yml" 'bash ./verify-npu-payload.sh app/src/main/jniLibs/arm64-v8a app/src/main/assets/hexagon'
need "$ROOT/.github/workflows/android-npu.yml" ':app:assembleDebug -PbmoePrebuiltNative=true'
need "$ROOT/.github/workflows/android-npu.yml" 'assets/hexagon/$f'

# Native/Kotlin runtime status and fail-closed behavior must remain wired.
need "$APP/src/main/cpp/native-bridge.cpp" 'BMOE_HAVE_HEXAGON'
need "$APP/src/main/cpp/native-bridge.cpp" 'cfg.prefill.device = "HTP0";'
need "$APP/src/main/cpp/native-bridge.cpp" 'nativeNpuStatus'
need "$APP/src/main/cpp/native-bridge.cpp" 'npu_runtime_status().available'
need "$APP/src/main/cpp/native-bridge.cpp" 'NPU prefill evidence: device_tokens=%d device_nodes=%lld'
need "$APP/src/main/cpp/core/src/engine/session.cpp" 'refusing CPU fallback'
need "$APP/src/main/java/com/bigmoe/onedge/core/HexagonRuntimeSetup.kt" 'ADSP_LIBRARY_PATH'
need "$APP/src/main/java/com/bigmoe/onedge/core/HexagonRuntimeSetup.kt" 'filesDir, TARGET_DIR'

# Shell syntax is checked here; YAML parsing is performed when PyYAML is present.
bash -n "$ROOT/build-hexagon-onedge-engine.sh"
bash -n "$ROOT/verify-npu-payload.sh"
python - "$ROOT/.github/workflows/android-npu.yml" <<'PY'
import sys
try:
    import yaml
except ImportError:
    print("NOTE: PyYAML is not installed; optional local YAML parse skipped.")
else:
    with open(sys.argv[1], encoding="utf-8") as stream:
        yaml.safe_load(stream)
    print("PASS: Android NPU workflow YAML parses.")
PY

echo "PASS: NPU source wiring, root-level helper paths, split JNI/DSP payload paths and APK checks are present."
echo "BOUNDARY: this is a static check; it does not compile the Android engine, build an APK, or prove HTP execution."
