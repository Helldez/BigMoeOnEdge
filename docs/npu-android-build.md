# Android Hexagon HTP prefill build

The ordinary Android APK is CPU-only. The optional NPU APK uses the app's native CMake target under
`app/src/main/cpp/`, compiled inside the pinned Snapdragon toolchain image. The native build script is at
the repository root: `build-hexagon-onedge-engine.sh`. It is not the separate `upstream/` CLI build.

## Workflow

Run `.github/workflows/android-npu.yml` manually with **Run workflow**. It builds the native JNI library and
the supported HTP DSP skeleton targets, uploads both payload directories, then downloads them into a clean
checkout, verifies the split payload, builds the NPU-enabled debug APK with
`-PbmoePrebuiltNative=true`, and verifies the final APK archive.

The regular `.github/workflows/build.yml` builds the CPU-only app and host tests; it does not build an NPU
APK. The ZIP import workflow is `.github/workflows/import-source-zip.yml`; it is not a build workflow.

## Payload layout

The builder deliberately separates two ELF architectures:

- Android ARM64 JNI files go in `app/src/main/jniLibs/arm64-v8a/`: `libonedge-engine.so` and
  `libc++_shared.so`.
- Hexagon DSP skeletons go in `app/src/main/assets/hexagon/`: `libggml-htp-v73.so`,
  `libggml-htp-v75.so`, `libggml-htp-v79.so` and `libggml-htp-v81.so`.

The DSP skeletons are APK assets, not Android ARM64 JNI libraries. At runtime
`HexagonRuntimeSetup` extracts them into app-private storage and prepends that directory to
`ADSP_LIBRARY_PATH` before the engine is loaded.

## Validation

The build script invokes the root-level `verify-npu-payload.sh` after staging. It verifies that the JNI
engine and C++ runtime are AArch64 ELF files, the four skeletons are Hexagon DSP ELF files, that the engine
contains the expected HTP build markers, and that no DSP skeleton was mistakenly placed in jniLibs. The
NPU workflow repeats that check after artifact download and inspects the final APK for both
`lib/arm64-v8a/libonedge-engine.so` and all four `assets/hexagon/libggml-htp-*.so` files.

Run the source-level checks from the repository root:

```bash
bash ./validate-npu-source.sh
bash ./verify-npu-payload.sh app/src/main/jniLibs/arm64-v8a app/src/main/assets/hexagon
```

The payload command requires actual staged binaries. The source validator checks path wiring and shell
syntax only.

## Runtime evidence boundary

A successful native compile, ELF check, APK package or successful HTP0 initialization does not prove that
a model's prompt prefill executed on the NPU. The native run summary emits:

```text
NPU prefill evidence: device_tokens=N device_nodes=M
```

For the current implementation, `device_nodes > 0` is the explicit evidence that at least one eligible
prefill graph node was executed on the device backend for that prompt. A zero count is not evidence of
acceleration. Decode remains CPU-side.

To test on a compatible Snapdragon device, install the artifact from the successful NPU workflow, enable
**Settings → Engine performance → Accelerator · NPU prompt prefill**, reload a model, then send a fresh
prompt longer than the configured NPU minimum-token threshold. Capture:

```bash
adb logcat -c
adb logcat -s OnEdge-HTP OnEdge-JNI
```

For a meaningful A/B comparison, use the same model file, prompt, context size, batch width, thread settings
and fresh KV context, reload between CPU and NPU runs, and compare the median of several prefill timings.
Do not infer NPU execution or speedup from model-load time or a single timing.

**No current workflow result or physical-device run is claimed by this documentation change.** The NPU
workflow must pass, and a real device run must report `device_nodes > 0`, before NPU acceleration is
considered verified.
