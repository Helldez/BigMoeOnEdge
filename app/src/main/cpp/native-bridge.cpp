// JNI bridge between the Kotlin app and BigMoeOnEdge's bmoe::Session.
//
// API facts this file relies on (verified against core/include/bmoe/session.h and
// core/src/engine/session.cpp in this repo, see docs/bmoe_real_api_notes.md and patches/):
//   * Session::open(cfg, error) is the only way to get a session; everything in SessionConfig
//     (sampling, cache, dense weights, n_ctx, threads) is fixed for the session's lifetime.
//   * Session::generate() BLOCKS and invokes on_token synchronously on the calling thread, so the
//     JNIEnv of the calling (Kotlin IO) thread is valid inside the callback.
//   * Session::cancel() is a thread-safe atomic flag; a cancelled generate() rolls the whole turn back.
//   * TokenMetrics::text / ::reasoning are CUMULATIVE strings and may end in a partial UTF-8 sequence.
//
// Strings cross JNI as raw UTF-8 byte arrays, never as jstring: NewStringUTF/GetStringUTFChars use
// *modified* UTF-8, which mangles or aborts (CheckJNI) on 4-byte sequences such as emoji and on any
// multi-byte character split across tokens.

#include <jni.h>

#include <android/log.h>

#include <algorithm>
#include <atomic>
#include <cctype>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <exception>
#include <memory>
#include <mutex>
#include <string>
#include <vector>

#include "bmoe/session.h"
#include "ggml-backend.h"
#include "ggml-cpu.h" // ggml_cpu_has_* : one-time CPU feature line in the log (diagnostic only)
#ifdef BMOE_PIN_FAST_CORES
#include "perf_tuning.h"
#endif

#define LOG_TAG "OnEdge-JNI"
#define LOGI(...) __android_log_print(ANDROID_LOG_INFO, LOG_TAG, __VA_ARGS__)
#define LOGW(...) __android_log_print(ANDROID_LOG_WARN, LOG_TAG, __VA_ARGS__)
#define LOGE(...) __android_log_print(ANDROID_LOG_ERROR, LOG_TAG, __VA_ARGS__)

#ifdef BMOE_PIN_FAST_CORES
// Compute thread count of the open session, so the fast-core set is never smaller than it.
static std::atomic<int> g_n_threads{4};
// Slightly favoured scheduling weight for the engine thread (nice 0 -> -4). The UI's own threads run at -10.
static constexpr int kEngineNice = -4;

// Applies the fast-core mask + priority boost to the calling (engine worker) thread for one generate call;
// ggml's compute threads are created from this thread and inherit both. Logs the outcome the first time and
// whenever it changes.
class EnginePerfScope {
public:
    EnginePerfScope()
        : plan_(bmoe_perf::plan_fast_cores("/sys/devices/system/cpu", static_cast<int>(sysconf(_SC_NPROCESSORS_CONF)),
                                           g_n_threads.load())),
          guard_(plan_, kEngineNice) {
        char buf[200];
        std::snprintf(buf, sizeof(buf), "%s | affinity=%d nice=%d", plan_.note.c_str(), guard_.affinity_applied() ? 1 : 0,
                      guard_.nice_applied() ? kEngineNice : 0);
        static std::mutex mu;
        static std::string last;
        std::lock_guard<std::mutex> lk(mu);
        if (last != buf) {
            last = buf;
            LOGI("Engine thread tuning: %s", buf);
        }
    }

private:
    bmoe_perf::CorePlan plan_;
    bmoe_perf::ScopedFastCores guard_;
};
#endif

// Diagnostic only (no behaviour change): one logcat line per generation with the engine's own per-token
// decomposition. cores_busy = cpu_s/token / wall_s/token: close to the thread count means compute-bound;
// much lower means cores were waiting (flash stall) or throttled/preempted. Read with:
//   adb logcat -s OnEdge-JNI
static void log_run_stats(const bmoe::RunSummary & s, bool npu_requested) {
    const double cores_busy = s.s_per_token > 0.0 ? s.cpu_s_per_token / s.s_per_token : 0.0;
    LOGI("Run stats: n_gen=%d tok/s=%.3f s/tok=%.3f compute_s/tok=%.3f io_s/tok=%.3f stall_s/tok=%.3f "
         "mgmt_s/tok=%.3f cpu_s/tok=%.3f cores_busy=%.2f majflt/tok=%.1f loop_overhead_s/tok=%.4f "
         "cache_hit=%.1f%% read_mib=%.0f",
         s.n_generated, s.tokens_per_second, s.s_per_token, s.moe_compute_s_per_token, s.moe_io_s_per_token,
         s.moe_stall_s_per_token, s.moe_mgmt_s_per_token, s.cpu_s_per_token, cores_busy, s.majflt_per_token,
         s.loop_overhead_s_per_token, s.cache_hit_pct, s.moe_read_mib);
    if (npu_requested) {
        LOGI("NPU prefill evidence: device_tokens=%d device_nodes=%lld device_read_mib=%.2f device_stall_s=%.3f",
             s.prefill_device_tokens, s.prefill_device_nodes, s.prefill_device_read_mib, s.prefill_device_stall_seconds);
        if (s.prefill_device_nodes <= 0) {
            LOGW("NPU prefill was requested but this run reported no HTP graph nodes; this is NOT proof of NPU execution. "
                 "The prompt may be too short/reused, or no graph ops/shapes were eligible.");
        }
    }
}

// Layout of the int/float arrays passed to nativeLoadModel. MUST stay in sync with
// LoadConfig.toIntArray()/toFloatArray() in EngineTypes.kt (a unit test pins the Kotlin side).
enum IntIdx {
    I_N_CTX = 0, I_N_BATCH, I_N_UBATCH, I_N_THREADS, I_TOP_K,
    I_CACHE_MODE,      // 0 auto, 1 fixed, 2 off
    I_CACHE_MB, I_CACHE_FLOOR_MB, I_CACHE_CEIL_MB, I_IO_THREADS,
    I_DENSE_MODE,      // 0 mmap, 1 warm, 2 anon, 3 pinned
    I_N_EXPERT_USED, I_DROP_COLD_PCT, I_SUBSTITUTE_PCT, I_PREFETCH_LAYERS, I_PREDICT_PREFETCH,
    I_PREDICT_SPEC_MAX, I_ROUTE_AHEAD,
    I_SPEC_SOURCE,     // 0 off, 1 mtp, 2 ngram
    I_DRAFT_MAX, I_MTP_P_MIN_PCT, I_O_DIRECT, I_OVERLAP, I_ROW_STREAM, I_RELEASE_MMAP,
    I_MMAP_BASELINE,   // 1 = no streaming at all (llama.cpp's ordinary mmap load)
    I_NPU_PREFILL,      // 1 = optional Hexagon/NPU prefill
    I_NPU_LOADERS,      // loader threads for the prefill device
    I_N_THREADS_BATCH, I_BATCH_WIDTH, I_SEED,
    I_IO_TWO_WAVE, I_ROW_STREAM_MB,
    I_NPU_MIN_TOKENS, I_NPU_ROUTED, I_NPU_ROUTED_FULL_PCT,
    I_NGRAM_MIN_MATCH, I_NGRAM_MAX_MATCH,
    I_DROP_RENORM, I_DROP_IN_PREFILL, I_PREDICTION_PROBE, I_LOAD_ALL_EXPERTS,
    I_DECIDE_PREFIX_CACHE, I_FORCE_CACHE,
    I_REPEAT_LAST_N,   // repetition-penalty window: 0 off, < 0 whole context
    I_CACHE_TYPE_K,    // KvCacheType code (see kv_type_from_code), keys
    I_CACHE_TYPE_V,    // values
    I_CTX_CHECKPOINTS, // prompt checkpoints kept for hybrid/recurrent models, 0 = off
    I_COUNT
};
enum FloatIdx { F_TEMPERATURE = 0, F_TOP_P, F_MIN_P, F_REPEAT_PENALTY, F_FREQ_PENALTY, F_PRESENCE_PENALTY, F_COUNT };

namespace {

// KvCacheType wire codes, MUST match KvCacheType.code in EngineTypes.kt.
bmoe::KvCacheType kv_type_from_code(int code) {
    switch (code) {
        case 0: return bmoe::KvCacheType::F16;
        case 2: return bmoe::KvCacheType::Q5_0;
        case 3: return bmoe::KvCacheType::Q4_0;
        case 1:
        default: return bmoe::KvCacheType::Q8_0;
    }
}

// The engine (since 0.39) names the settings a message is about as {name}, the way a command line
// spells them, and leaves it to the front-end to say them in its own words. This app has no command
// line, so a name becomes plain words: {ctx-size} -> "context size". Anything else is left alone.
std::string humanize_setting_names(const std::string & in) {
    struct Alias { const char * name; const char * words; };
    static const Alias k_alias[] = {
        {"ctx-size", "context size"},          {"batch-size", "batch size"},
        {"ubatch-size", "batch width"},        {"cache-type-k", "KV cache keys type"},
        {"cache-type-v", "KV cache values type"}, {"moe-stream", "expert streaming"},
        {"ctx-checkpoints", "prompt checkpoints"}, {"repeat-penalty", "repeat penalty"},
        {"frequency-penalty", "frequency penalty"}, {"presence-penalty", "presence penalty"},
        {"min-p", "min-p"},                    {"mtp-head", "MTP head"},
    };
    std::string out;
    out.reserve(in.size());
    for (size_t i = 0; i < in.size();) {
        if (in[i] == '{') {
            const size_t j = in.find('}', i + 1);
            if (j != std::string::npos && j - i <= 40) {
                const std::string name = in.substr(i + 1, j - i - 1);
                bool plain = !name.empty();
                for (char c : name) plain = plain && (std::isalnum(static_cast<unsigned char>(c)) || c == '-' || c == '_');
                if (plain) {
                    const char * words = nullptr;
                    for (const Alias & a : k_alias) if (name == a.name) { words = a.words; break; }
                    if (words) out += words;
                    else for (char c : name) out += (c == '-' || c == '_') ? ' ' : c;
                    i = j + 1;
                    continue;
                }
            }
        }
        out += in[i++];
    }
    return out;
}

// Guards g_session (the pointer), never held while generating.
std::mutex g_session_mu;
std::shared_ptr<bmoe::Session> g_session;
// Held for the whole duration of a generate() call. unload/reload takes it (after cancel()) so the
// session is never destroyed underneath a running generation.
std::mutex g_generate_mu;
std::string g_model_info;
std::atomic<bool> g_npu_prefill_requested{false};
// Optional per-token CSV writer (Settings -> Metrics CSV). Owned here, lives as long as the session.
std::unique_ptr<bmoe::IMetricsSink> g_csv_sink;

struct NpuRuntimeStatus {
    bool available = false;
    std::string message;
};

// Cache one real backend initialization probe. A build flag alone must never enable the settings UI.
const NpuRuntimeStatus & npu_runtime_status() {
    static const NpuRuntimeStatus status = [] {
        NpuRuntimeStatus out;
#ifdef BMOE_HAVE_HEXAGON
        ggml_backend_dev_t dev = ggml_backend_dev_by_name("HTP0");
        if (!dev) {
            std::string devices;
            for (size_t i = 0; i < ggml_backend_dev_count(); ++i) {
                if (!devices.empty()) devices += ", ";
                devices += ggml_backend_dev_name(ggml_backend_dev_get(i));
            }
            out.message = "Unavailable: this engine was built with Hexagon, but HTP0 was not registered (devices: " +
                          (devices.empty() ? std::string("none") : devices) +
                          "). Check backend registration and the Qualcomm FastRPC runtime.";
            return out;
        }
        ggml_backend_t probe = nullptr;
        std::string reason = "ggml_backend_dev_init returned null; inspect FastRPC/DSP messages in logcat";
        try {
            probe = ggml_backend_dev_init(dev, nullptr);
        } catch (const std::exception & e) {
            reason = e.what();
        } catch (...) {
            reason = "unknown exception while opening HTP0";
        }
        if (!probe) {
            out.message = "Unavailable: HTP0 is registered but its FastRPC/DSP session could not open: " + reason +
                          ". Verify the matching DSP skeleton and ADSP_LIBRARY_PATH.";
            return out;
        }
        ggml_backend_free(probe);
        out.available = true;
        out.message = "Available: HTP0 opened successfully. This proves runtime availability, not that a model graph ran on HTP; check the NPU prefill evidence log after a prompt.";
#else
        out.message = "Unavailable: this APK's native engine was built without Hexagon support (BMOE_HAVE_HEXAGON is not defined).";
#endif
        return out;
    }();
    return status;
}

std::shared_ptr<bmoe::Session> current_session() {
    std::lock_guard<std::mutex> lk(g_session_mu);
    return g_session;
}

std::string from_bytes(JNIEnv * env, jbyteArray arr) {
    if (arr == nullptr) return std::string();
    const jsize n = env->GetArrayLength(arr);
    std::string out(static_cast<size_t>(n), '\0');
    if (n > 0) env->GetByteArrayRegion(arr, 0, n, reinterpret_cast<jbyte *>(&out[0]));
    return out;
}

jbyteArray to_bytes(JNIEnv * env, const std::string & s) {
    jbyteArray arr = env->NewByteArray(static_cast<jsize>(s.size()));
    if (arr != nullptr && !s.empty()) {
        env->SetByteArrayRegion(arr, 0, static_cast<jsize>(s.size()), reinterpret_cast<const jbyte *>(s.data()));
    }
    return arr;
}

// Length of the longest prefix of `s` that does not end inside a multi-byte UTF-8 sequence.
// Bytes after that prefix are held back until the following token completes the character.
size_t utf8_complete_len(const std::string & s) {
    const size_t n = s.size();
    size_t i = n;
    for (int back = 0; i > 0 && back < 4; ++back) {
        const unsigned char c = static_cast<unsigned char>(s[i - 1]);
        if ((c & 0xC0) == 0x80) { // continuation byte: keep looking for its lead byte
            --i;
            continue;
        }
        size_t need = 1;
        if ((c & 0xE0) == 0xC0) need = 2;
        else if ((c & 0xF0) == 0xE0) need = 3;
        else if ((c & 0xF8) == 0xF0) need = 4;
        const size_t have = n - (i - 1);
        return have < need ? i - 1 : n;
    }
    return n; // malformed (only continuation bytes): pass through, Kotlin's decoder substitutes U+FFFD
}

// If `cur` (complete-UTF-8 part) extends what was already sent, return the new suffix and advance `sent`.
// A re-parse can momentarily disagree with an earlier partial parse; text already sent cannot be
// retracted, so in that case wait until the cumulative text extends `sent` again. The authoritative
// final text is delivered in onFinished.
bool next_delta(std::string & sent, const std::string & cur, std::string & delta) {
    const size_t safe = utf8_complete_len(cur);
    if (safe <= sent.size()) return false;
    if (std::memcmp(cur.data(), sent.data(), sent.size()) != 0) return false;
    const size_t start = sent.size();
    const size_t added = safe - start;
    delta.assign(cur.data() + start, added);
    // `cur` has already been proven to extend the exact bytes sent to Kotlin. Append only
    // the new suffix; assigning the whole cumulative answer here copied O(answer length) bytes
    // for every token even though the old prefix can no longer change once this check passes.
    sent.append(cur.data() + start, added);
    return true;
}

void release_session_blocking() {
    std::shared_ptr<bmoe::Session> s = current_session();
    if (s) s->cancel();
    // Wait for an in-flight generate() to unwind before dropping our reference.
    std::lock_guard<std::mutex> gen_lk(g_generate_mu);
    std::lock_guard<std::mutex> lk(g_session_mu);
    g_session.reset();
    g_csv_sink.reset();
    g_model_info.clear();
    g_npu_prefill_requested.store(false, std::memory_order_release);
}

} // namespace

extern "C" {

// ---------------------------------------------------------------------------------------------
// Model lifecycle
// ---------------------------------------------------------------------------------------------

JNIEXPORT void JNICALL
Java_com_bigmoe_onedge_core_EngineNativeBridge_nativeFreeModel(JNIEnv *, jobject) {
    LOGI("Releasing Session");
    release_session_blocking();
}

// Returns an EMPTY byte array on success, otherwise the UTF-8 error message.
// Every option is applied exactly as the original BigMoeOnEdge Android app's argv builder does
// (AppSettings.sessionArgv): options that need the LRU cache are only set when the cache is on, etc.
JNIEXPORT jbyteArray JNICALL
Java_com_bigmoe_onedge_core_EngineNativeBridge_nativeLoadModel(
    JNIEnv * env, jobject /* thiz */,
    jbyteArray j_model_path, jintArray j_ints, jfloatArray j_floats, jbyteArray j_csv_path,
    jbyteArray j_mmproj_path, jbyteArray j_draft_path)
{
    const std::string model_path = from_bytes(env, j_model_path);
    if (model_path.empty()) return to_bytes(env, "model path is empty");
    if (j_ints == nullptr || env->GetArrayLength(j_ints) < I_COUNT ||
        j_floats == nullptr || env->GetArrayLength(j_floats) < F_COUNT) {
        return to_bytes(env, "internal error: bad config array size");
    }
    jint iv[I_COUNT];
    jfloat fv[F_COUNT];
    env->GetIntArrayRegion(j_ints, 0, I_COUNT, iv);
    env->GetFloatArrayRegion(j_floats, 0, F_COUNT, fv);
    const std::string csv_path = from_bytes(env, j_csv_path);
    const std::string mmproj_path = from_bytes(env, j_mmproj_path);
    const std::string draft_path = from_bytes(env, j_draft_path);

    release_session_blocking();

    const bool npu_requested = iv[I_NPU_PREFILL] != 0;
    // Guess ahead (MTP / n-gram) is compatible: the engine keeps the draft context on the CPU and only
    // requires the NPU threshold to clear the verify width (applied below, once draft_max is known).
    if (npu_requested && iv[I_ROW_STREAM] != 0) {
        return to_bytes(env, "NPU prefill was requested together with Row-stream tables. Disable one of these conflicting settings and reload.");
    }
#ifndef BMOE_HAVE_HEXAGON
    if (npu_requested) {
        return to_bytes(env, "NPU prefill was requested, but this APK was built without the Hexagon backend. Turn NPU prefill off or install an NPU-enabled build.");
    }
#else
    if (npu_requested && !npu_runtime_status().available) {
        return to_bytes(env, "NPU prefill was requested but HTP is unavailable. " + npu_runtime_status().message);
    }
#endif

    bmoe::SessionConfig cfg;
    cfg.model_path = model_path;
    cfg.n_ctx = std::max<int>(256, iv[I_N_CTX]);
    cfg.n_batch = std::clamp<int>(iv[I_N_BATCH], 1, cfg.n_ctx);
    cfg.n_ubatch = std::clamp<int>(iv[I_N_UBATCH], 0, cfg.n_batch);
    cfg.n_threads = std::max<int>(1, iv[I_N_THREADS]);
    cfg.n_threads_batch = std::clamp<int>(iv[I_N_THREADS_BATCH], 1, 32);
    cfg.n_ubatch = std::clamp<int>(iv[I_BATCH_WIDTH], 32, cfg.n_ctx);
    // KV cache element types and prompt checkpoints (engine 0.39). The NPU prefill path was tuned and
    // validated against an f16 cache, so it keeps one whatever the setting says.
    cfg.cache_type_k = kv_type_from_code(iv[I_CACHE_TYPE_K]);
    cfg.cache_type_v = kv_type_from_code(iv[I_CACHE_TYPE_V]);
    if (npu_requested && (cfg.cache_type_k != bmoe::KvCacheType::F16 || cfg.cache_type_v != bmoe::KvCacheType::F16)) {
        LOGI("NPU prefill is on: the KV cache stays f16 (the setting is applied when NPU prefill is off)");
        cfg.cache_type_k = bmoe::KvCacheType::F16;
        cfg.cache_type_v = bmoe::KvCacheType::F16;
    }
    cfg.ctx_checkpoints = std::clamp<int>(iv[I_CTX_CHECKPOINTS], 0, 16);
    cfg.checkpoint_min_step = 4096;
    cfg.chatml = true; // Session renders the model's own chat template over the whole conversation
    cfg.n_expert_used = std::max<int>(0, iv[I_N_EXPERT_USED]); // 0 = the model's own top-k
    cfg.mmproj_path = mmproj_path; // patch 0003; empty = text only
    cfg.spec.mtp_head = draft_path; // a separate MTP-only GGUF; empty = the head inside the model file
#ifdef BMOE_HAVE_HEXAGON
    if (npu_requested) {
        cfg.prefill.device = "HTP0";
        cfg.prefill.load_threads = std::clamp<int>(iv[I_NPU_LOADERS], 1, bmoe::PrefillDeviceConfig::load_threads_max);
        cfg.prefill.min_tokens = std::clamp<int>(iv[I_NPU_MIN_TOKENS], bmoe::PrefillDeviceConfig::min_tokens_floor,
                                                 std::max<int>(bmoe::PrefillDeviceConfig::min_tokens_floor, cfg.n_ubatch));
        cfg.prefill.routed = iv[I_NPU_ROUTED] != 0;
        cfg.prefill.routed_full_frac = std::clamp<float>(static_cast<float>(iv[I_NPU_ROUTED_FULL_PCT]) / 100.0f,
                                                         0.01f, 1.0f);
    }
#endif
    cfg.decide.enabled = true; // required by the app's existing scored-choice API
    switch (iv[I_DECIDE_PREFIX_CACHE]) {
        case 1: cfg.decide.prefix_cache = bmoe::PrefixCacheMode::On; break;
        case 2: cfg.decide.prefix_cache = bmoe::PrefixCacheMode::Off; break;
        default: cfg.decide.prefix_cache = bmoe::PrefixCacheMode::Auto; break;
    }

    cfg.sampling.temp = fv[F_TEMPERATURE];
    cfg.sampling.top_p = fv[F_TOP_P];
    cfg.sampling.top_k = std::max<int>(0, iv[I_TOP_K]);
    cfg.sampling.seed = static_cast<uint32_t>(iv[I_SEED]); // -1 == random per run (UINT32_MAX)
    cfg.sampling.min_p = fv[F_MIN_P];
    cfg.sampling.repeat_penalty = fv[F_REPEAT_PENALTY];
    cfg.sampling.repeat_last_n = iv[I_REPEAT_LAST_N];
    cfg.sampling.freq_penalty = fv[F_FREQ_PENALTY];
    cfg.sampling.presence_penalty = fv[F_PRESENCE_PENALTY];

    const bool streaming = iv[I_MMAP_BASELINE] == 0;
    if (streaming) {
        bmoe::MoeStreamConfig & m = cfg.moe;
        m.enabled = true;
        m.io_threads = std::clamp<int>(iv[I_IO_THREADS], 1, bmoe::MoeStreamConfig::io_threads_max);
        m.o_direct = iv[I_O_DIRECT] != 0;
        m.io_two_wave = iv[I_IO_TWO_WAVE] != 0;
        m.row_stream_mb = std::max<int>(0, iv[I_ROW_STREAM_MB]);
        m.drop_renorm = iv[I_DROP_RENORM] != 0;
        m.drop_prefill = iv[I_DROP_IN_PREFILL] != 0;
        m.predict_log = iv[I_PREDICTION_PROBE] != 0;
        m.load_all = iv[I_LOAD_ALL_EXPERTS] != 0;
        bool cache_on = true;
        switch (iv[I_CACHE_MODE]) {
            case 1: { // fixed budget
                const int mb = std::max<int>(0, iv[I_CACHE_MB]);
                m.cache_auto = false;
                m.cache_mb = mb;
                // Budgets in the pathological band are only accepted when the caller means it.
                m.force_cache = iv[I_FORCE_CACHE] != 0;
                cache_on = mb > 0;
                break;
            }
            case 2: // cache off: experts re-read from flash every token
                m.cache_auto = false;
                m.cache_mb = 0;
                cache_on = false;
                break;
            default: // auto: sized once from free RAM, mutually exclusive with cache_mb
                m.cache_auto = true;
                m.cache_mb = 0;
                m.cache_floor_mb = std::max<int>(0, iv[I_CACHE_FLOOR_MB]);
                m.cache_ceil_mb = std::max<int>(0, iv[I_CACHE_CEIL_MB]);
                break;
        }
        switch (iv[I_DENSE_MODE]) {
            case 0: m.dense_weights = bmoe::DenseWeightsMode::Mmap; break;
            case 1: m.dense_weights = bmoe::DenseWeightsMode::Warmed; break;
            case 3: m.dense_weights = bmoe::DenseWeightsMode::Pinned; break;
            default: m.dense_weights = bmoe::DenseWeightsMode::Anonymous; break;
        }
#ifdef BMOE_HAVE_EXPERT_READY_HOOK
        m.overlap = iv[I_OVERLAP] != 0;
#else
        m.overlap = false; // the ggml-cpu expert-ready hook is not compiled in (patch 0002 missing)
#endif
        if (!m.overlap || !cache_on) m.io_two_wave = false;
        const int prefetch = std::clamp<int>(iv[I_PREFETCH_LAYERS], 0, bmoe::MoeStreamConfig::prefetch_layers_max);
        if (prefetch > 0 && cache_on) m.prefetch_layers = prefetch;
        if (iv[I_PREDICT_PREFETCH] != 0 && cache_on && m.prefetch_layers == 0) {
            m.predict_prefetch = true;
            m.predict_spec_max = std::max<int>(0, iv[I_PREDICT_SPEC_MAX]);
        }
        const bool spec_on = iv[I_SPEC_SOURCE] != 0;
        const int route_ahead = std::clamp<int>(iv[I_ROUTE_AHEAD], 0, bmoe::MoeStreamConfig::route_ahead_max);
        if (route_ahead > 0 && m.prefetch_layers == 0 && !m.predict_prefetch && !spec_on) m.route_ahead = route_ahead;
        if (iv[I_DROP_COLD_PCT] > 0 && cache_on) {
            m.drop_cold_frac = std::clamp<float>(static_cast<float>(iv[I_DROP_COLD_PCT]) / 100.0f, 0.0f, 1.0f);
        }
        m.row_stream = iv[I_ROW_STREAM] != 0;
        if (iv[I_RELEASE_MMAP] != 0 && (m.dense_weights == bmoe::DenseWeightsMode::Anonymous ||
                                        m.dense_weights == bmoe::DenseWeightsMode::Pinned)) {
            m.release_mmap = true;
        }
        if (iv[I_SUBSTITUTE_PCT] > 0 && cache_on) {
            m.substitute_lambda = std::clamp<float>(static_cast<float>(iv[I_SUBSTITUTE_PCT]) / 100.0f, 0.0f, 1.0f);
        }
    }
    // Speculation is a decode-loop change, not a residency policy: applies to the mmap baseline too.
    if (iv[I_SPEC_SOURCE] == 1) {
        cfg.spec.source = bmoe::DraftSource::mtp;
        cfg.spec.draft_max = std::clamp<int>(iv[I_DRAFT_MAX], 1, bmoe::SpecConfig::draft_max_limit);
        if (iv[I_MTP_P_MIN_PCT] > 0) cfg.spec.draft_p_min = static_cast<float>(iv[I_MTP_P_MIN_PCT]) / 100.0f;
    } else if (iv[I_SPEC_SOURCE] == 2) {
        cfg.spec.source = bmoe::DraftSource::ngram;
        cfg.spec.draft_max = std::clamp<int>(iv[I_DRAFT_MAX], 1, bmoe::SpecConfig::draft_max_limit);
        const int ngram_max = std::clamp<int>(iv[I_NGRAM_MAX_MATCH], 1, bmoe::SpecConfig::ngram_match_limit);
        cfg.spec.ngram_max_match = ngram_max;
        cfg.spec.ngram_min_match = std::clamp<int>(iv[I_NGRAM_MIN_MATCH], 1, ngram_max);
    } else if (iv[I_SPEC_SOURCE] == 3) {
        // DSpark block drafter; its GGUF arrives through draft_path (cfg.spec.mtp_head). Session::open refuses it without one.
        cfg.spec.source = bmoe::DraftSource::dspark;
        cfg.spec.draft_max = std::clamp<int>(iv[I_DRAFT_MAX], 1, bmoe::SpecConfig::draft_max_limit);
    }
#ifdef BMOE_HAVE_HEXAGON
    // With speculation the CPU decode graph is 1 + draft_max positions wide, not one token. Every device
    // graph has to be wider than that or llama.cpp could reuse a CPU-scheduled graph for a device one
    // (see PrefillDeviceConfig). Raise the user's threshold rather than refuse the load over a tuning knob.
    if (npu_requested && cfg.spec.enabled() && cfg.prefill.min_tokens <= cfg.spec.draft_max + 1) {
        const int raised = cfg.spec.draft_max + 2;
        LOGW("NPU prefill min tokens %d is not above the speculative verify width %d; using %d",
             cfg.prefill.min_tokens, cfg.spec.draft_max + 1, raised);
        cfg.prefill.min_tokens = raised;
    }
#endif

#ifdef BMOE_PIN_FAST_CORES
    g_n_threads.store(cfg.n_threads > 0 ? cfg.n_threads : 4);
#endif
    LOGI("Opening Session: n_ctx=%d n_batch=%d ubatch=%d threads=%d streaming=%d cache_mode=%d cache_mb=%d "
         "dense=%d overlap=%d drop=%d topk_override=%d spec=%d",
         cfg.n_ctx, cfg.n_batch, cfg.n_ubatch, cfg.n_threads, streaming ? 1 : 0, static_cast<int>(iv[I_CACHE_MODE]),
         cfg.moe.cache_mb, static_cast<int>(iv[I_DENSE_MODE]), cfg.moe.overlap ? 1 : 0, static_cast<int>(iv[I_DROP_COLD_PCT]),
         cfg.n_expert_used, static_cast<int>(iv[I_SPEC_SOURCE]));

    std::string error;
    std::unique_ptr<bmoe::Session> opened;
    try {
        opened = bmoe::Session::open(cfg, error);
    } catch (const std::exception & e) {
        // Last line of defence: an exception must never cross the JNI boundary (it aborts the process).
        error = std::string("model load threw: ") + e.what();
    } catch (...) {
        error = "model load threw an unknown exception";
    }
    if (!opened) {
        LOGE("Session::open failed: %s", error.c_str());
        return to_bytes(env, error.empty() ? std::string("Session::open failed (no message)")
                                           : humanize_setting_names(error));
    }

    std::string info;
    info += "arch=" + opened->arch() + "\n";
    info += "n_ctx=" + std::to_string(opened->n_ctx()) + "\n";
    info += "n_expert_used=" + std::to_string(opened->n_expert_used()) + "\n";
    info += "load_seconds=" + std::to_string(opened->load_seconds()) + "\n";
    info += std::string("think_control=") + bmoe::think_control_name(opened->think_control()) + "\n";
    info += std::string("overlap=") + (cfg.moe.overlap ? "1" : "0") + "\n";
    info += std::string("streaming=") + (streaming ? "1" : "0") + "\n";
    info += std::string("cache_type_k=") + bmoe::kv_cache_type_name(cfg.cache_type_k) + "\n";
    info += std::string("cache_type_v=") + bmoe::kv_cache_type_name(cfg.cache_type_v) + "\n";
    info += "ctx_checkpoints=" + std::to_string(cfg.ctx_checkpoints) + "\n";
    info += std::string("vision=") + (opened->supports_vision() ? "1" : "0") + "\n";
    // Session::open fails if the HTP path was requested but could not initialise. `ready` therefore
    // means the loaded model has an initialised prefill path, not that every prompt op will offload.
    info += std::string("npu_prefill=") + (cfg.prefill.enabled() ? "ready" : "off") + "\n";

    std::unique_ptr<bmoe::IMetricsSink> csv;
    if (!csv_path.empty()) {
        csv = bmoe::make_csv_metrics_sink(csv_path);
        if (!csv) LOGW("could not open metrics CSV at %s", csv_path.c_str());
    }

    {
        std::lock_guard<std::mutex> lk(g_session_mu);
        g_session = std::shared_ptr<bmoe::Session>(std::move(opened));
        g_csv_sink = std::move(csv);
        g_model_info = info;
        g_npu_prefill_requested.store(cfg.prefill.enabled(), std::memory_order_release);
    }
    LOGI("Session opened");
    LOGI("CPU features compiled in: neon=%d fp16_va=%d dotprod=%d i8mm=%d", ggml_cpu_has_neon(), ggml_cpu_has_fp16_va(),
         ggml_cpu_has_dotprod(), ggml_cpu_has_matmul_int8());
    return to_bytes(env, std::string());
}

// Bit 0: libonedge-engine was built with the expert-ready hook (I/O-compute overlap possible).
// Bit 1: built with multimodal support (libmtmd).
JNIEXPORT jint JNICALL
Java_com_bigmoe_onedge_core_EngineNativeBridge_nativeCapabilities(JNIEnv *, jobject) {
    jint caps = 0;
#ifdef BMOE_HAVE_EXPERT_READY_HOOK
    caps |= 1;
#endif
#ifdef BMOE_HAVE_MTMD
    caps |= 2;
#endif
#ifdef BMOE_HAVE_HEXAGON
    if (npu_runtime_status().available) caps |= 4;
#endif
    return caps;
}

JNIEXPORT jbyteArray JNICALL
Java_com_bigmoe_onedge_core_EngineNativeBridge_nativeNpuStatus(JNIEnv * env, jobject) {
    return to_bytes(env, npu_runtime_status().message);
}

JNIEXPORT jbyteArray JNICALL
Java_com_bigmoe_onedge_core_EngineNativeBridge_nativeModelInfo(JNIEnv * env, jobject) {
    std::lock_guard<std::mutex> lk(g_session_mu);
    return to_bytes(env, g_model_info);
}

// ---------------------------------------------------------------------------------------------
// Generation
// ---------------------------------------------------------------------------------------------

// Serialize cache resizing with generate(), generateChat(), decide() and model release.
JNIEXPORT jint JNICALL
Java_com_bigmoe_onedge_core_EngineNativeBridge_nativeCacheBudgetMb(JNIEnv *, jobject) {
    std::lock_guard<std::mutex> gen_lk(g_generate_mu);
    std::shared_ptr<bmoe::Session> s = current_session();
    return s ? static_cast<jint>(s->cache_budget_mb()) : static_cast<jint>(-1);
}

JNIEXPORT jboolean JNICALL
Java_com_bigmoe_onedge_core_EngineNativeBridge_nativeSetCacheBudgetMb(JNIEnv *, jobject, jint mib) {
    if (mib < 0) return JNI_FALSE;
    std::lock_guard<std::mutex> gen_lk(g_generate_mu);
    std::shared_ptr<bmoe::Session> s = current_session();
    if (!s) return JNI_FALSE;
    s->set_cache_budget_mb(static_cast<int>(mib));
    LOGI("Adaptive expert-cache budget set to %d MiB", static_cast<int>(mib));
    return JNI_TRUE;
}

// The reasoning effort for the following turns (see Session::set_reasoning_effort). Empty or unknown = model default.
JNIEXPORT void JNICALL
Java_com_bigmoe_onedge_core_EngineNativeBridge_nativeSetReasoningEffort(JNIEnv * env, jobject, jstring j_effort) {
    std::shared_ptr<bmoe::Session> s = current_session();
    if (!s) return;
    std::string effort;
    if (j_effort != nullptr) {
        const char * chars = env->GetStringUTFChars(j_effort, nullptr);
        if (chars != nullptr) {
            effort = chars;
            env->ReleaseStringUTFChars(j_effort, chars);
        }
    }
    s->set_reasoning_effort(effort);
}

JNIEXPORT void JNICALL
Java_com_bigmoe_onedge_core_EngineNativeBridge_nativeStopGeneration(JNIEnv *, jobject) {
    std::shared_ptr<bmoe::Session> s = current_session();
    if (s) s->cancel();
}

// system_prompt + history_flat ([role0, content0, role1, content1, ...]) only take effect when
// clear_kv is true (see patches/0001-session-chat-context.patch).
// Returns JNI_TRUE when the call completed (including a user cancel); the outcome, error text and
// telemetry are delivered through callback.onFinished().
JNIEXPORT jboolean JNICALL
Java_com_bigmoe_onedge_core_EngineNativeBridge_nativeGenerate(
    JNIEnv * env, jobject /* thiz */,
    jbyteArray j_system, jobjectArray j_history_flat, jbyteArray j_prompt,
    jint max_tokens, jboolean clear_kv, jboolean think,
    jintArray j_image_dims, jobjectArray j_image_data,
    jboolean override_sampling, jfloat temperature, jfloat top_p, jint top_k, jint seed,
    jfloat min_p, jfloat repeat_penalty, jint repeat_last_n, jfloat freq_penalty, jfloat presence_penalty,
    jobject callback)
{
    if (callback == nullptr) return JNI_FALSE;
#ifdef BMOE_PIN_FAST_CORES
    const EnginePerfScope perf_scope;
#endif

    jclass cb_cls = env->GetObjectClass(callback);
    jmethodID on_token_mid = env->GetMethodID(cb_cls, "onToken", "([B[B)Z");
    jmethodID on_finished_mid = env->GetMethodID(cb_cls, "onFinished", "(ZZ[B[B[BIIIDDD)V");
    if (on_token_mid == nullptr || on_finished_mid == nullptr) {
        LOGE("callback is missing onToken/onFinished");
        return JNI_FALSE;
    }

    auto finish = [&](bool ok, bool cancelled, const std::string & error, const std::string & answer,
                      const std::string & reasoning, int n_gen, int n_prompt, int n_past, double tps,
                      double prefill_s, double cache_hit) {
        jbyteArray j_err = to_bytes(env, error);
        jbyteArray j_ans = to_bytes(env, answer);
        jbyteArray j_rea = to_bytes(env, reasoning);
        env->CallVoidMethod(callback, on_finished_mid, static_cast<jboolean>(ok), static_cast<jboolean>(cancelled),
                            j_err, j_ans, j_rea, static_cast<jint>(n_gen), static_cast<jint>(n_prompt),
                            static_cast<jint>(n_past), static_cast<jdouble>(tps), static_cast<jdouble>(prefill_s),
                            static_cast<jdouble>(cache_hit));
        if (env->ExceptionCheck()) env->ExceptionClear();
        env->DeleteLocalRef(j_err);
        env->DeleteLocalRef(j_ans);
        env->DeleteLocalRef(j_rea);
    };

    std::shared_ptr<bmoe::Session> session = current_session();
    if (!session) {
        finish(false, false, "No model is loaded", "", "", 0, 0, 0, 0.0, 0.0, -1.0);
        return JNI_TRUE;
    }

    bmoe::GenerateRequest req;
    req.prompt = from_bytes(env, j_prompt);
    req.n_predict = max_tokens > 0 ? static_cast<int>(max_tokens) : 0; // 0 = fill the remaining context (patch)
    req.think = (think == JNI_TRUE);
    req.clear_kv = (clear_kv == JNI_TRUE);
    req.render_text = true; // engine-side, template-aware split of answer vs reasoning
    req.sampling_override = (override_sampling == JNI_TRUE);
    if (req.sampling_override) {
        req.sampling.temp = static_cast<float>(temperature);
        req.sampling.top_p = static_cast<float>(top_p);
        req.sampling.top_k = static_cast<int>(top_k);
        req.sampling.seed = static_cast<uint32_t>(seed); // -1 = random per generation
        req.sampling.min_p = static_cast<float>(min_p);
        req.sampling.repeat_penalty = static_cast<float>(repeat_penalty);
        req.sampling.repeat_last_n = static_cast<int>(repeat_last_n);
        req.sampling.freq_penalty = static_cast<float>(freq_penalty);
        req.sampling.presence_penalty = static_cast<float>(presence_penalty);
    }
    if (req.clear_kv) {
        req.system_prompt = from_bytes(env, j_system);
        if (j_history_flat != nullptr) {
            const jsize n = env->GetArrayLength(j_history_flat);
            for (jsize i = 0; i + 1 < n; i += 2) {
                auto role = static_cast<jbyteArray>(env->GetObjectArrayElement(j_history_flat, i));
                auto content = static_cast<jbyteArray>(env->GetObjectArrayElement(j_history_flat, i + 1));
                bmoe::ChatTurn turn;
                turn.role = from_bytes(env, role);
                turn.content = from_bytes(env, content);
                req.history.push_back(std::move(turn));
                env->DeleteLocalRef(role);
                env->DeleteLocalRef(content);
            }
        }
    }

    // Images for this turn: dims = [w0, h0, w1, h1, ...], data[i] = w*h*3 RGB bytes (patch 0003).
    if (j_image_dims != nullptr && j_image_data != nullptr) {
        const jsize n_img = env->GetArrayLength(j_image_data);
        std::vector<jint> dims(static_cast<size_t>(n_img) * 2u, 0);
        if (env->GetArrayLength(j_image_dims) >= n_img * 2) env->GetIntArrayRegion(j_image_dims, 0, n_img * 2, dims.data());
        for (jsize i = 0; i < n_img; ++i) {
            auto data = static_cast<jbyteArray>(env->GetObjectArrayElement(j_image_data, i));
            bmoe::ImageRGB img;
            img.width = dims[static_cast<size_t>(i) * 2u];
            img.height = dims[static_cast<size_t>(i) * 2u + 1u];
            const std::string raw = from_bytes(env, data);
            img.rgb.assign(raw.begin(), raw.end());
            req.images.push_back(std::move(img));
            env->DeleteLocalRef(data);
        }
    }

    std::string sent_answer;
    std::string sent_reasoning;
    bool callback_failed = false;

    // Runs on this thread, inside generate(): env is valid here (see file header).
    auto on_token = [&](const bmoe::TokenMetrics & m) {
        if (callback_failed) return;
        std::string answer_delta, reasoning_delta;
        const bool a = next_delta(sent_answer, m.text, answer_delta);
        const bool r = next_delta(sent_reasoning, m.reasoning, reasoning_delta);
        // Call Java for every confirmed token, even when template parsing produces no visible text.
        // This keeps progress accounting authoritative for hidden/special tokens too.

        jbyteArray j_a = to_bytes(env, answer_delta);
        jbyteArray j_r = to_bytes(env, reasoning_delta);
        const jboolean keep_going = env->CallBooleanMethod(callback, on_token_mid, j_a, j_r);
        env->DeleteLocalRef(j_a);
        env->DeleteLocalRef(j_r);
        if (env->ExceptionCheck()) {
            env->ExceptionClear();
            callback_failed = true;
            session->cancel();
            return;
        }
        if (!keep_going) session->cancel();
    };

    bmoe::RunResult result;
    {
        std::lock_guard<std::mutex> gen_lk(g_generate_mu);
        result = session->generate(req, on_token, g_csv_sink.get());
    }

    if (!result.ok) {
        LOGE("Session::generate failed: %s", result.error.c_str());
        finish(false, false, result.error.empty() ? std::string("generate failed (no message)") : humanize_setting_names(result.error), "",
               "", 0, 0, 0, 0.0, 0.0, -1.0);
        return JNI_TRUE;
    }

    const bmoe::RunSummary & s = result.summary;
    log_run_stats(s, g_npu_prefill_requested.load(std::memory_order_acquire));
    finish(true, result.cancelled, "", result.generated_text, result.reasoning_text, s.n_generated, s.n_prompt,
           s.n_past, s.tokens_per_second, s.prefill_seconds, s.cache_hit_pct);
    return JNI_TRUE;
}


// ---------------------------------------------------------------------------------------------
// Stateless chat generation (patch 0004; the local API server). Same blocking/callback contract as
// nativeGenerate, but the whole conversation arrives as OpenAI-format JSON, the KV prefix is reused
// from the previous request, and the result also carries parsed tool calls and a stop reason.
// nativeGenerate above is deliberately untouched.
// ---------------------------------------------------------------------------------------------
JNIEXPORT jboolean JNICALL
Java_com_bigmoe_onedge_core_EngineNativeBridge_nativeGenerateChat(
    JNIEnv * env, jobject /* thiz */,
    jbyteArray j_messages_json, jbyteArray j_tools_json, jbyteArray j_tool_choice, jbyteArray j_json_schema,
    jobjectArray j_stop, jint max_tokens, jboolean think,
    jboolean override_sampling, jfloat temperature, jfloat top_p, jint top_k, jint seed,
    jfloat min_p, jfloat repeat_penalty, jint repeat_last_n, jfloat freq_penalty, jfloat presence_penalty,
    jobject callback)
{
    if (callback == nullptr) return JNI_FALSE;
#ifdef BMOE_PIN_FAST_CORES
    const EnginePerfScope perf_scope;
#endif

    jclass cb_cls = env->GetObjectClass(callback);
    jmethodID on_token_mid = env->GetMethodID(cb_cls, "onToken", "([B[B)Z");
    jmethodID on_finished_mid = env->GetMethodID(cb_cls, "onFinished", "(ZZ[B[B[B[[B[B[BIIIIDDD)V");
    if (on_token_mid == nullptr || on_finished_mid == nullptr) {
        LOGE("chat callback is missing onToken/onFinished");
        return JNI_FALSE;
    }
    jclass byte_arr_cls = env->FindClass("[B");

    auto finish = [&](bool ok, bool cancelled, const std::string & error, const std::string & answer,
                      const std::string & reasoning, const std::vector<bmoe::ChatToolCall> & calls,
                      const std::string & stop_reason, const std::string & stop_sequence, int n_gen,
                      int n_prompt_total, int n_reused, int n_past, double tps, double prefill_s,
                      double cache_hit) {
        jbyteArray j_err = to_bytes(env, error);
        jbyteArray j_ans = to_bytes(env, answer);
        jbyteArray j_rea = to_bytes(env, reasoning);
        jbyteArray j_sr = to_bytes(env, stop_reason);
        jbyteArray j_ss = to_bytes(env, stop_sequence);
        // Tool calls travel as a flat [id0, name0, arguments0, id1, ...] array of UTF-8 byte arrays.
        jobjectArray j_calls = env->NewObjectArray(static_cast<jsize>(calls.size() * 3u), byte_arr_cls, nullptr);
        for (size_t i = 0; i < calls.size(); ++i) {
            const std::string * f[3] = {&calls[i].id, &calls[i].name, &calls[i].arguments};
            for (size_t k = 0; k < 3; ++k) {
                jbyteArray b = to_bytes(env, *f[k]);
                env->SetObjectArrayElement(j_calls, static_cast<jsize>(i * 3u + k), b);
                env->DeleteLocalRef(b);
            }
        }
        env->CallVoidMethod(callback, on_finished_mid, static_cast<jboolean>(ok), static_cast<jboolean>(cancelled),
                            j_err, j_ans, j_rea, j_calls, j_sr, j_ss, static_cast<jint>(n_gen),
                            static_cast<jint>(n_prompt_total), static_cast<jint>(n_reused), static_cast<jint>(n_past),
                            static_cast<jdouble>(tps), static_cast<jdouble>(prefill_s), static_cast<jdouble>(cache_hit));
        if (env->ExceptionCheck()) env->ExceptionClear();
        env->DeleteLocalRef(j_err);
        env->DeleteLocalRef(j_ans);
        env->DeleteLocalRef(j_rea);
        env->DeleteLocalRef(j_calls);
        env->DeleteLocalRef(j_sr);
        env->DeleteLocalRef(j_ss);
    };

    std::shared_ptr<bmoe::Session> session = current_session();
    if (!session) {
        finish(false, false, "No model is loaded", "", "", {}, "", "", 0, 0, 0, 0, 0.0, 0.0, -1.0);
        return JNI_TRUE;
    }

    bmoe::GenerateRequest req;
    req.chat_messages_json = from_bytes(env, j_messages_json);
    req.chat_tools_json = from_bytes(env, j_tools_json);
    req.chat_tool_choice = from_bytes(env, j_tool_choice);
    req.json_schema = from_bytes(env, j_json_schema);
    if (req.chat_messages_json.empty()) {
        finish(false, false, "empty messages", "", "", {}, "", "", 0, 0, 0, 0, 0.0, 0.0, -1.0);
        return JNI_TRUE;
    }
    req.n_predict = max_tokens > 0 ? static_cast<int>(max_tokens) : 0;
    req.think = (think == JNI_TRUE);
    req.clear_kv = false; // ignored in stateless mode; stated for clarity
    req.render_text = true;
    if (j_stop != nullptr) {
        const jsize n = env->GetArrayLength(j_stop);
        for (jsize i = 0; i < n; ++i) {
            auto b = static_cast<jbyteArray>(env->GetObjectArrayElement(j_stop, i));
            std::string st = from_bytes(env, b);
            env->DeleteLocalRef(b);
            if (!st.empty()) req.stop.push_back(std::move(st));
        }
    }
    req.sampling_override = (override_sampling == JNI_TRUE);
    if (req.sampling_override) {
        req.sampling.temp = static_cast<float>(temperature);
        req.sampling.top_p = static_cast<float>(top_p);
        req.sampling.top_k = static_cast<int>(top_k);
        req.sampling.seed = static_cast<uint32_t>(seed); // -1 -> LLAMA_DEFAULT_SEED (random)
        req.sampling.min_p = static_cast<float>(min_p);
        req.sampling.repeat_penalty = static_cast<float>(repeat_penalty);
        req.sampling.repeat_last_n = static_cast<int>(repeat_last_n);
        req.sampling.freq_penalty = static_cast<float>(freq_penalty);
        req.sampling.presence_penalty = static_cast<float>(presence_penalty);
    }

    std::string sent_answer;
    std::string sent_reasoning;
    bool callback_failed = false;

    auto on_token = [&](const bmoe::TokenMetrics & m) {
        if (callback_failed) return;
        std::string answer_delta, reasoning_delta;
        next_delta(sent_answer, m.text, answer_delta);
        next_delta(sent_reasoning, m.reasoning, reasoning_delta);
        jbyteArray j_a = to_bytes(env, answer_delta);
        jbyteArray j_r = to_bytes(env, reasoning_delta);
        const jboolean keep_going = env->CallBooleanMethod(callback, on_token_mid, j_a, j_r);
        env->DeleteLocalRef(j_a);
        env->DeleteLocalRef(j_r);
        if (env->ExceptionCheck()) {
            env->ExceptionClear();
            callback_failed = true;
            session->cancel();
            return;
        }
        if (!keep_going) session->cancel();
    };

    bmoe::RunResult result;
    {
        std::lock_guard<std::mutex> gen_lk(g_generate_mu);
        result = session->generate(req, on_token, g_csv_sink.get());
    }

    if (!result.ok) {
        LOGE("Session::generate (chat) failed: %s", result.error.c_str());
        finish(false, false, result.error.empty() ? std::string("generate failed (no message)") : humanize_setting_names(result.error), "", "",
               {}, "", "", 0, 0, 0, 0, 0.0, 0.0, -1.0);
        return JNI_TRUE;
    }
    const bmoe::RunSummary & sm = result.summary;
    log_run_stats(sm, g_npu_prefill_requested.load(std::memory_order_acquire));
    finish(true, result.cancelled, "", result.generated_text, result.reasoning_text, result.tool_calls,
           result.stop_reason, result.stop_sequence, sm.n_generated, result.n_prompt_total, result.n_reused, sm.n_past,
           sm.tokens_per_second, sm.prefill_seconds, sm.cache_hit_pct);
    return JNI_TRUE;
}

static std::string json_escape(const std::string & s) {
    std::string out;
    out.reserve(s.size() + 8);
    for (unsigned char c : s) {
        switch (c) {
            case '"': out += "\\\""; break;
            case '\\': out += "\\\\"; break;
            case '\b': out += "\\b"; break;
            case '\f': out += "\\f"; break;
            case '\n': out += "\\n"; break;
            case '\r': out += "\\r"; break;
            case '\t': out += "\\t"; break;
            default:
                if (c < 0x20) {
                    char buf[7];
                    std::snprintf(buf, sizeof(buf), "\\u%04x", c);
                    out += buf;
                } else out.push_back(static_cast<char>(c));
        }
    }
    return out;
}

JNIEXPORT jbyteArray JNICALL
Java_com_bigmoe_onedge_core_EngineNativeBridge_nativeDecide(
    JNIEnv * env, jobject /* thiz */,
    jbyteArray j_prefix, jbyteArray j_suffix, jobjectArray j_choices, jboolean reuse_prefix)
{
    std::shared_ptr<bmoe::Session> session = current_session();
    if (!session) return to_bytes(env, "{\"ok\":false,\"error\":\"No model is loaded\"}");

    bmoe::DecideRequest req;
    req.prefix = from_bytes(env, j_prefix);
    req.suffix = from_bytes(env, j_suffix);
    req.reuse_prefix = reuse_prefix == JNI_TRUE;
    if (j_choices != nullptr) {
        const jsize n = env->GetArrayLength(j_choices);
        req.choices.reserve(static_cast<size_t>(n));
        for (jsize i = 0; i < n; ++i) {
            auto item = static_cast<jbyteArray>(env->GetObjectArrayElement(j_choices, i));
            req.choices.push_back(from_bytes(env, item));
            env->DeleteLocalRef(item);
        }
    }

    bmoe::DecideResult result;
    {
        std::lock_guard<std::mutex> gen_lk(g_generate_mu);
        result = session->decide(req);
    }

    std::string out = "{\"ok\":";
    out += result.ok ? "true" : "false";
    out += ",\"cancelled\":";
    out += result.cancelled ? "true" : "false";
    out += ",\"fatal\":";
    out += result.fatal ? "true" : "false";
    out += ",\"error\":\"" + json_escape(humanize_setting_names(result.error)) + "\"";
    out += ",\"best\":" + std::to_string(result.best);
    out += ",\"choice_logp\":[";
    for (size_t i = 0; i < result.choice_logp.size(); ++i) {
        if (i) out += ",";
        char buf[64];
        std::snprintf(buf, sizeof(buf), "%.17g", result.choice_logp[i]);
        out += buf;
    }
    out += "]";
    char buf[128];
    std::snprintf(buf, sizeof(buf), ",\"prefill_s\":%.6f,\"n_prefilled\":%d,\"n_reused\":%d,\"prefix_state_mib\":%.3f",
                  result.prefill.seconds, result.n_prefilled, result.n_reused,
                  static_cast<double>(result.prefix_state_bytes) / (1024.0 * 1024.0));
    out += buf;
    out += "}";
    return to_bytes(env, out);
}

} // extern "C"
