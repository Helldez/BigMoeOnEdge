# Adaptive expert-cache memory governor

**Status:** unreleased implementation on PR #2. The published Android app version remains 0.7.1 (versionCode 21); this work is not part of that release and has not been merged into main.

## Purpose

The governor adjusts the active expert-cache budget in response to Android memory pressure. It is intended to reduce the risk that a streaming MoE session competes with the operating system and other apps for RAM, while allowing the cache to recover gradually when headroom returns.

This describes a memory-budget control mechanism. It does not establish a measured speed improvement or prove that a model will fit in RAM.

## Eligibility

The governor only requests changes when a model is loaded with:

- CacheMode.AUTO;
- a non-mmap-baseline session with an adjustable expert cache.

It does not override FIXED or OFF cache modes. If the active native cache budget cannot be read while the session is idle, the governor does not invent a current value or apply a change.

## Signals and sampling

AdaptiveMemoryGovernor uses Android ActivityManager.MemoryInfo:

- total device memory;
- currently available memory;
- Android's low-memory threshold;
- Android's lowMemory signal.

It samples when a model becomes ready or changes, when an Activity resumes, and in response to ComponentCallbacks2.onTrimMemory / onLowMemory. It is event-driven; this implementation does not run a constant polling loop.

## Budget policy

The normal reserve is calculated as:

max(Android low-memory threshold, 5% of total RAM, configured cacheFloorMb) + 512 MiB.

Here, cacheFloorMb means RAM to leave available to the system; it is **not** the minimum expert-cache size.

The policy estimates headroom after that reserve:

- When headroom is negative, it reduces the current cache budget by the deficit.
- When headroom is positive, it uses half of that headroom to grow the current budget gradually.
- The target is clamped to the engine's non-pathological minimum of 1500 MiB and the configured cache ceiling. If the configured ceiling is lower than 1500 MiB, the ceiling takes precedence.
- A zero cache ceiling means that no user-defined ceiling is configured. The native cache still cannot exceed the model's available expert data.

A low-memory signal or a qualifying critical trim event requests the minimum permitted budget. Ordinary changes smaller than 128 MiB are ignored. Increases are throttled by a 30-second recovery cooldown; emergency reductions do not wait for that cooldown.

## Safe application

The Android layer coalesces pending requests and applies them only when generation is idle. It does not resize the expert cache in the middle of token generation.

The native getter and setter are exposed through JNI. Both use the same native mutex that serializes generation and model teardown, providing a second serialization boundary. Pending and applied values are reset when the loaded model changes.

## Implementation map

- AdaptiveMemoryGovernor.kt: Android memory callbacks and sampling.
- AdaptiveCacheBudgetPolicy.kt: deterministic target-budget calculation and change threshold.
- EngineController.kt: eligibility checks, request coalescing and idle-time application.
- EngineNativeBridge.kt and native-bridge.cpp: JNI cache-budget getter and setter.
- OnEdgeApplication.kt: registers the application-level memory and Activity callbacks.
- Native Session: exposes the active expert-cache budget and applies a new budget.

## Validation recorded on 2026-12-24

The following evidence is from code commit f432992b41ee6ba101938713a420d767881d4859:

- GitHub Actions run [51586094876](https://github.com/aboud512/Big-Mixture-of-Experts-on-Edge-plus/actions/runs/51586094876) passed the focused AdaptiveCacheBudgetPolicyTest and EngineControllerTest.adaptiveCacheBudget* tests.
- The same run completed :app:assembleDebug successfully and uploaded the CPU debug APK artifact adaptive-cache-cpu-debug-apk (18,280,817 bytes). The artifact is temporary and is not a signed release APK.
- The broader Build and test run [51586094866](https://github.com/aboud512/Big-Mixture-of-Experts-on-Edge-plus/actions/runs/51586094866) passed source-integration checks and Linux/Windows host-core tests. Its Android JVM suite reported 602 tests with 48 failures, so that workflow failed before its combined APK-build command could complete. The macOS host-core job was cancelled.

## Not yet verified

- Installation and inference on a physical Android device.
- Governor behaviour under sustained real-device memory pressure.
- Stability, cache hit rate, TTFT, decode throughput, peak RAM/PSS or battery impact under controlled benchmarks.
- Any NPU execution or NPU performance effect.

Do not describe the governor as device-validated or claim a performance gain until those tests and measurements exist.
