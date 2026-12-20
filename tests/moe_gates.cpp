// Byte-identity gates for MoE expert streaming.
//
// Greedy generation is a deterministic function of the graph, so streaming only the
// routed experts must produce output identical to running with every expert resident.
// These gates assert exactly that on the tiny synthetic model (scripts/make-tiny-moe.py),
// which the test harness generates first. Pass the model path as argv[1].
//
//   G1  resident (no streaming)        == streaming, cache off
//   G2  streaming, cache off           == streaming, small LRU cache (forces evictions)
//   G2l same, the cache evicting by plain LRU (G4l: under overlap); the default is decayed frequency
//   G2p same, a prompt's misses admitted cold, under LRU and decayed frequency (G4p: under overlap)
//   G3  streaming, selective           == streaming, --load-all (every expert each token)
//   G6  resident                       == streaming + --dense-odirect (dense weights rebound to
//                                          O_DIRECT anon buffers — the rebind must be byte-identical)
//   G7  resident                       == streaming + --dense-odirect with O_DIRECT off (the rebind
//                                          is byte-identical whether or not the read bypasses the cache)
//   G4  overlap (async reads + per-expert wait hook) == serial streaming, cache off
//         a) overlap, cache off              b) overlap, small forced cache
//         c) overlap, cache off, io_threads=1 (single lane → maximal stalls)
//
// If G3 passes, the streamer provably never gathers an unrouted (garbage) slice. If G4
// passes, the async path gates each expert correctly — compute never races ahead of its read.
// G4, G5b and S2 run only when the CPU backend loaded here exposes the fork's expert-ready hook.
//
//   S1  two sequential Session generates (warm cache) == one-shot resident, per prompt
//   S3  same, with an explicit budget shrink between the two generates (full eviction pass)
//   S2  same as S1, under overlap
//   G5  streaming + temporal prefetch == streaming (prefetch changes latency, not bytes)
//         a) serial + cache + prefetch   b) overlap + cache + prefetch
//
// S1/S2 guard the session refactor: the expert LRU cache now survives across generate() calls,
// so a second prompt starts warm. That must change only latency, never the produced bytes.
// S3 guards set_cache_budget_mb: evicting a warm cache mid-session must cost only re-reads.
// G5 guards temporal prefetch: speculatively reading the next layers' experts must only warm the
// cache — the routed slices a token actually consumes, and thus its output, are unchanged.
//
//   G9  streaming + --predict-log == streaming (the prediction probe observes and nothing more),
//       and its zero-staleness control reproduces the router it measures
//
// G9's second half is the probe measuring itself: the control shares every line of code with the
// prediction under test and differs only in having no staleness, so it must agree with llama.cpp's
// own routing. A probe that is quietly wrong would otherwise report a plausible number.
//
//   G10 streaming + --predict-prefetch == streaming (speculating on the prediction only warms the
//       cache), and the run must actually have speculated — an inert predictor passes vacuously.
//   G8  streaming + --drop-cold-experts, plumbing vs policy: an inert threshold drops nothing, the
//       top-weighted expert is never dropped, and full strength survives a constantly evicting cache
//   G13 the speculative decode loop, via the n-gram source on a prompt with nothing to match: it
//       abstains, so every step takes the plain path and the output must be identical; greedy (a-c)
//       and under a sampling chain (d-f): abstaining it draws exactly as plain does, and a top-k 1
//       chain drafting verifies exactly as greedy drafting does
//   G14 --route-ahead, in two halves: a horizon past every layer overrides nothing and must be
//       identical, and a horizon of one must commit real routings and still generate, on the int8
//       gate mirror and on the float gates alike
////   G15 --row-stream, the dense tables the graph only gathers rows from: a) served from flash
//       inside the default window and b) inside a window of one slab, so nearly every gather
//       evicts what the last one fetched. Both must be byte-identical to the resident reference.
//   G18 decide(): a restored prefix state scores == a fresh session computing it (a), a state stored
//       after a partial restore scores == itself as computed (b), == perplexity's choices after the
//       same text (c), resident == streaming (d), a generate() after decide() == one without (e), and
//       a session without decide enabled refuses it harmlessly (f), and with a prefill device
//       decisions (no prefix state kept) and a generate() after them == all CPU (g). G16 and G17 are
//       the prefill-device gates.
//   G22 context checkpoints: a follow-up whose prompt diverges from the cached one inside the
//       previous answer (the client resent it edited) restarts from the checkpoint at the end of the
//       previous prompt where the memory refuses the cut, and answers exactly as the same pieces
//       prefilled without any restore (a); with checkpoints off such a memory prefills it all (b).
//       (c) a follow-up that diverges further back than a sliding window does not reuse the window's
//       memory, which accepts the cut but no longer holds what the next token reads: it starts again
//       and answers as a fresh session does.
//   G27 checkpoints where llama.cpp's server places them: on a memory that refuses the cut, a new
//       conversation with the same system message restores the checkpoint at the start of its user
//       message and answers exactly as a fresh session does, and a follow-up that sends the answer
//       back reuses at least the preamble, and (c) the preamble's checkpoint outlives a conversation
//       that fills the list; a memory that cuts anywhere needs none.
//   G23 the KV cache at f16, llama.cpp's type: streaming == resident. q8_0 is the default, so every
//       other gate runs on a quantized cache; this one keeps the lossless type covered. The cache
//       type changes the output, never what streaming the experts produces.
//   G20 the fitter's placement for a model larger than the device: dense parts on a device with
//       memory of its own, experts streamed from the host, == the same placement resident, serial
//       (a) and under --overlap (b). The router's ids are then read through a host copy.
//   G24 the knob trial switches the decode thread count and overlap between timed windows of the
//       answer it decodes: == resident over one long answer (a) and over four turns that each end
//       inside a window (b), and the trial must have reached its verdicts. The graph width's side
//       timed for a decision across loads (c) == resident, with its rates and request in the record.
//       A load with the width's trade and no side timed records its requests, no rate (g).
//   G25 the device tier: llama.cpp's device-side expert cache over resident experts (a), over
//       streamed experts (b) and streamed under n-gram speculation (c), and over resident experts
//       with half the cache's misses computed on the host (d), each == the resident placement; and
//       each side of the device tier timed for a decision across loads (e), with its rate in the
//       record; and warmed at load with more experts than it holds (w), == the resident placement.
//       G25h: the same on a device whose memory the host writes in place, read ahead, with host
//       calls, lent to a prompt, and warmed at load (d), each == the same cache filled by copies.
//   G26 the real-layer probe fills every device's facts and agrees with the host on the layer's
//       matmuls; it is timed, not gated, on the tiny models.
//   G28 the answer check of a model held whole on a device (KnobTrialConfig::answer_device): answers
//       that match the cores' are confirmed and the placement serves (a); answers made to differ
//       reopen the session on the cores, which serve (b); the record carries each word.
//   G29 a new chat after another, longer conversation == the same chat in a fresh session, resident
//       (a) and streamed (b). Dropping a conversation forgets the cells but does not zero the
//       buffers, so the chat decodes over stale KV and, on a hybrid stack, over an advanced recurrent
//       state. Both must stay invisible. The control (c) continues the first conversation instead
//       and must differ, or the gate could not see a leak. (d) the same with a prefill device, whose
//       moved state is not zeroed either, at load or on a drop: the new chat, prefilled on the
//       device, == the fresh session, with the same control. (e) perplexity after the other
//       conversation == in a fresh session, nll/top1 bit for bit, resident and with the device:
//       every position's logits, so a leak that moves them without flipping a greedy token shows.
//
// G15 needs no separate "did it do anything" check of the G10 kind: the tensor is bound to
// RESERVED address space, so a row the policy fails to fetch is not a slightly wrong weight but
// memory that was never written, and the output diverges on the first token. Identity is proof
// that every gathered row was fetched. What it cannot prove is that a table qualified at all —
// on a tiny model with tied embeddings none would, and the gate would pass vacuously. That is
// what the run's own "moe-rows:" line reports, on the real model.
//
// Gate numbers are allocated once and never reused: a failing label has to name one thing. G11 and
// G12 are reserved for the zero-copy branch (PR #143) and must not be taken here.
//
// The forward predictors (the stale half of G9b, G10b, G14b) target the layer after the one they
// stand in, so they only have something to predict when two MoE blocks are adjacent. A hybrid
// stack that interleaves every MoE block with a Mamba or attention block (nemotron_h_moe) has no
// such pair: there those three are reported N/A instead of failing, while their identity halves
// and the G9b control still run and must pass.
#include "bmoe/config.h"
#include "bmoe/runtime.h"
#include "bmoe/probe.h"
#include "bmoe/session.h"
#include "gguf_offsets.h"
#include "platform_io.h"
#include "tensor_names.h"

#include "ggml-backend.h"
#include "gguf.h"
#include "../core/src/util/backend_procs.h"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <memory>
#include <set>
#include <limits>
#include <string>
#include <thread>
#include <vector>

#if defined(_WIN32)
#include <winsock2.h>
#include <ws2tcpip.h>
#else
#include <arpa/inet.h>
#include <netinet/in.h>
#include <sys/socket.h>
#include <sys/wait.h>
#include <unistd.h>
#endif

using namespace bmoe;

// ── G16 support: a second device on any host ────────────────────────────────────────────────────
// The prefill-device path moves weights onto another backend's buffers between graphs. The RPC
// backend fronting this same CPU is a device every host has, and since it computes with the very
// kernels the local CPU uses, placement is the ONLY thing that differs: the output must be
// byte-identical. Hexagon's own numerics (fp16 on HMX) are a device question, not this gate's.

// A port the kernel picks per process: two gate runs on one machine (two build trees, two CI jobs on
// one runner) must not meet on a fixed port, where the second would register the first's server.
// The probe socket is closed before the server binds, so another process could take the port in
// between: the server then fails to bind and, if the taker answers on it, the gate would register a
// stranger's endpoint. The window is the few milliseconds between the two binds on a loopback port
// the kernel just handed out, which is small enough to accept for a test fixture, not zero.
static int free_loopback_port() {
#if defined(_WIN32)
    static bool wsa = [] {
        WSADATA d;
        return WSAStartup(MAKEWORD(2, 2), &d) == 0;
    }();
    if (!wsa) return 0;
    SOCKET s = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
    if (s == INVALID_SOCKET) return 0;
    int len = sizeof(sockaddr_in);
#else
    int s = socket(AF_INET, SOCK_STREAM, 0);
    if (s < 0) return 0;
    socklen_t len = sizeof(sockaddr_in);
#endif
    sockaddr_in a{};
    a.sin_family = AF_INET;
    a.sin_port = 0;
    inet_pton(AF_INET, "127.0.0.1", &a.sin_addr);
    int port = 0;
    if (bind(s, (sockaddr *) &a, sizeof(a)) == 0 && getsockname(s, (sockaddr *) &a, &len) == 0)
        port = ntohs(a.sin_port);
#if defined(_WIN32)
    closesocket(s);
#else
    close(s);
#endif
    return port;
}

// True once something accepts on the endpoint. The RPC client aborts the process when it cannot
// connect, so the server has to be seen listening before it is registered.
static bool port_accepts(int port) {
#if defined(_WIN32)
    static bool wsa = [] {
        WSADATA d;
        return WSAStartup(MAKEWORD(2, 2), &d) == 0;
    }();
    if (!wsa) return false;
    SOCKET s = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
    if (s == INVALID_SOCKET) return false;
#else
    int s = socket(AF_INET, SOCK_STREAM, 0);
    if (s < 0) return false;
#endif
    sockaddr_in a{};
    a.sin_family = AF_INET;
    a.sin_port = htons((unsigned short) port);
    inet_pton(AF_INET, "127.0.0.1", &a.sin_addr);
    const bool ok = connect(s, (sockaddr *) &a, sizeof(a)) == 0;
#if defined(_WIN32)
    closesocket(s);
#else
    close(s);
#endif
    return ok;
}

// Starts an in-process rpc-server over the CPU device and returns the client device's registry
// name, or "" when this build has no RPC backend.
static std::string loopback_rpc_device() {
    ggml_backend_reg_t rpc = ggml_backend_reg_by_name("RPC");
    ggml_backend_dev_t cpu = ggml_backend_dev_by_type(GGML_BACKEND_DEVICE_TYPE_CPU);
    if (!rpc || !cpu) return "";
    using start_fn = void (*)(const char *, const char *, size_t, size_t, ggml_backend_dev_t *);
    using add_fn = ggml_backend_reg_t (*)(const char *);
    auto start = (start_fn) ggml_backend_reg_get_proc_address(rpc, bmoe::procs::k_rpc_start_server);
    auto add = (add_fn) ggml_backend_reg_get_proc_address(rpc, bmoe::procs::k_rpc_add_server);
    if (!start || !add) return "";
    // One port per process: a second call meets the server the first one started, as it always has.
    static const int port = free_loopback_port();
    if (port == 0) return "";
    static const std::string endpoint = "127.0.0.1:" + std::to_string(port);
    // Serves until the process exits; the gates are one process.
    std::thread([start, cpu] {
        ggml_backend_dev_t devs[1] = {cpu};
        start(endpoint.c_str(), nullptr, 2, 1, devs);
    }).detach();
    // One probe that connects, then time for the server to take it: it queues a single connection, and
    // on macOS one more on top of a probe still queued is reset, which killed the gates with SIGPIPE.
    bool up = false;
    for (int i = 0; i < 200 && !up; ++i) {
        up = port_accepts(port);
        std::this_thread::sleep_for(std::chrono::milliseconds(25));
    }
    if (!up) return "";
    ggml_backend_reg_t srv = add(endpoint.c_str());
    if (!srv || ggml_backend_reg_dev_count(srv) == 0) return "";
    ggml_backend_register(srv);
    return ggml_backend_dev_name(ggml_backend_reg_dev_get(srv, 0));
}

// Whether the model's trunk has two adjacent MoE blocks, read from the file: a MoE block is one
// with a router (blk.<il>.ffn_gate_inp), and a NextN/MTP block (it carries nextn.* tensors) is not
// part of the trunk the predictors walk. A file it cannot read counts as adjacent, so a parse
// failure keeps every check strict rather than excusing it.
static bool has_adjacent_moe_layers(const std::string & model) {
    const GgufOffsets off = read_gguf_offsets(model.c_str());
    if (!off.ok) return true;
    auto has = [&](int il, const char * suffix) {
        return off.off_by_name.count("blk." + std::to_string(il) + "." + suffix) != 0;
    };
    auto is_trunk_moe = [&](int il) { return has(il, "ffn_gate_inp.weight") && !has(il, "nextn.eh_proj.weight"); };
    for (const auto & kv : off.off_by_name) {
        int il = -1;
        if (std::sscanf(kv.first.c_str(), "blk.%d.", &il) == 1 && is_trunk_moe(il) && is_trunk_moe(il + 1)) return true;
    }
    return false;
}

static RunConfig base(const std::string & model) {
    RunConfig c;
    c.model_path = model;
    c.prompt = "Hello world, this is a streaming test.";
    c.n_predict = 24;
    c.n_threads = 2;
    c.n_ctx = 256;
    return c;
}

// A run with a device expert cache computes from the cache it was asked for, or it proves nothing: with
// a smaller one, down to none, the experts' bytes still come out right.
static bool cache_as_asked(const RunConfig & c, const RunResult & r, std::string & err) {
    if (r.summary.device_cache_mb == c.moe.device_cache_mb) return true;
    err = "the device expert cache opened at " + std::to_string(r.summary.device_cache_mb) + " MiB of the " +
          std::to_string(c.moe.device_cache_mb) + " asked";
    return false;
}

// The session takes what left the device's free memory since its first context off the cache
// (MoeStreamConfig::device_cache_headroom_mb). The loopback device is the processor, whose free memory
// on Windows is the system's, moved by any other process: a few MiB, and a gate's few MiB of cache were
// gone. A headroom no such drift reaches keeps the cache the gate asks for.
constexpr int k_gate_cache_headroom_mb = 1 << 20;

static bool gen(const RunConfig & c, std::string & out, std::string & err) {
    RunResult r = run(c);
    if (!r) {
        err = r.error;
        return false;
    }
    if (!cache_as_asked(c, r, err)) return false;
    out = r.generated_text;
    return true;
}

// Every expert of every block, as a device expert cache warmed at load takes them ((layer << 16) | expert, in
// order): more than a small cache holds, so the warm fills it to its last slot and stops there.
static std::shared_ptr<const std::vector<uint32_t>> every_expert(const std::string & model) {
    const GgufModelInfo info = read_gguf_model_info(model.c_str());
    auto keys = std::make_shared<std::vector<uint32_t>>();
    for (int il = 0; il < info.n_block; ++il)
        for (int e = 0; e < info.n_expert; ++e)
            keys->push_back((uint32_t) il << 16 | (uint32_t) e);
    return keys;
}

// A run warmed at load (MoeStreamConfig::device_cache_warm): its text, and whether the warm filled any
// slot, since identity alone would pass if it had filled none.
static bool gen_warm(const RunConfig & c, std::string & out, bool & warmed, std::string & err) {
    RunResult r = run(c);
    if (!r) {
        err = r.error;
        return false;
    }
    if (!cache_as_asked(c, r, err)) return false;
    out = r.generated_text;
    warmed = r.knobs.warm_experts > 0;
    return true;
}

// Open a Session from a RunConfig and generate the same prompt twice. The second generate runs
// against the cache the first left warm — the whole point of session mode — so its output is the
// interesting one: it must still match the cold one-shot reference.
static bool session_two_gens(const RunConfig & c, std::string & out1, std::string & out2, std::string & err) {
    SessionConfig sc;
    sc.model_path = c.model_path;
    sc.n_threads = c.n_threads;
    sc.n_ctx = c.n_ctx;
    sc.n_batch = c.n_ctx;
    sc.chatml = c.chatml;
    sc.moe = c.moe;

    std::unique_ptr<Session> s = Session::open(sc, err);
    if (!s) return false;

    GenerateRequest req;
    req.prompt = c.prompt;
    req.n_predict = c.n_predict;
    req.clear_kv = true;

    RunResult r1 = s->generate(req);
    if (!r1) {
        err = r1.error;
        return false;
    }
    RunResult r2 = s->generate(req);
    if (!r2) {
        err = r2.error;
        return false;
    }
    out1 = r1.generated_text;
    out2 = r2.generated_text;
    return true;
}

// Open a Session (cache on), generate, shrink the cache budget hard between generations to force a
// mass eviction of the warm cache, then generate again. The second output must still match the cold
// resident reference: a runtime resize only changes residency, never the produced bytes.
static bool
session_shrink_gen(const RunConfig & c, int shrink_mib, std::string & out1, std::string & out2, std::string & err) {
    SessionConfig sc;
    sc.model_path = c.model_path;
    sc.n_threads = c.n_threads;
    sc.n_ctx = c.n_ctx;
    sc.n_batch = c.n_ctx;
    sc.chatml = c.chatml;
    sc.moe = c.moe;

    std::unique_ptr<Session> s = Session::open(sc, err);
    if (!s) return false;

    GenerateRequest req;
    req.prompt = c.prompt;
    req.n_predict = c.n_predict;
    req.clear_kv = true;

    RunResult r1 = s->generate(req);
    if (!r1) {
        err = r1.error;
        return false;
    }
    s->set_cache_budget_mb(shrink_mib); // between generations (no decode in flight): evicts to budget
    RunResult r2 = s->generate(req);
    if (!r2) {
        err = r2.error;
        return false;
    }
    out1 = r1.generated_text;
    out2 = r2.generated_text;
    return true;
}

// G29's other conversation, about twice as long as the reference one (prompt and answer), so the
// reference decodes into cells it wrote and leaves cells it wrote behind, unused but not zeroed. It
// has to fit the gates' 256-token context: the tiny models spend more than a token per byte.
static const char * const k_other_conversation =
    "A longer, different conversation comes first and fills the cache past where the reference ends.";

// Open a Session, run `first` as a conversation of its own, then c.prompt. With `new_chat` the
// second generate drops the first conversation (clear_kv) and must read like a fresh session; without
// it the second continues the first, which is G29's control. `device_tokens`, when given, gets the
// second generate's prompt tokens a prefill device computed.
static bool session_after_other(const RunConfig & c,
                                const std::string & first,
                                bool new_chat,
                                std::string & out,
                                std::string & err,
                                int * device_tokens = nullptr) {
    std::unique_ptr<Session> s = Session::open(session_config_from(c), err);
    if (!s) return false;
    GenerateRequest g1;
    g1.prompt = first;
    g1.n_predict = c.n_predict;
    g1.clear_kv = true;
    RunResult r1 = s->generate(g1);
    if (!r1) {
        err = r1.error;
        return false;
    }
    GenerateRequest g2;
    g2.prompt = c.prompt;
    g2.n_predict = c.n_predict;
    g2.clear_kv = new_chat;
    RunResult r2 = s->generate(g2);
    if (!r2) {
        err = r2.error;
        return false;
    }
    out = r2.generated_text;
    if (device_tokens) *device_tokens = r2.summary.prefill_device_tokens;
    return true;
}

// The text G16c and G29e score, one constant so the two stay in step.
static const char * const k_ppl_text =
    "The quick brown fox jumps over the lazy dog, and then it runs back home to sleep.";

// G29e: the perplexity of k_ppl_text in a Session that first held `first` as a conversation of its
// own ("" for none), as nll/top1 to compare bit for bit. perplexity() drops the memory itself, so
// every position's logits read the drop, where a greedy answer shows only the leaks that flip a
// token.
static bool ppl_after_other(const RunConfig & c, const std::string & first, std::string & out, std::string & err) {
    std::unique_ptr<Session> s = Session::open(session_config_from(c), err);
    if (!s) return false;
    if (!first.empty()) {
        GenerateRequest g;
        g.prompt = first;
        g.n_predict = c.n_predict;
        g.clear_kv = true;
        RunResult r = s->generate(g);
        if (!r) {
            err = r.error;
            return false;
        }
    }
    PplRequest pr;
    pr.text = k_ppl_text;
    pr.skip = 2;
    PplResult p = s->perplexity(pr);
    if (!p.ok) {
        err = p.error;
        return false;
    }
    char buf[64];
    std::snprintf(buf, sizeof(buf), "%.17g/%d", p.nll, p.n_top1);
    out = buf;
    return true;
}

static int check(const char * name, const std::string & a, const std::string & b) {
    if (a == b) {
        std::printf("[PASS] %s\n", name);
        return 0;
    }
    std::printf("[FAIL] %s\n  A: %s\n  B: %s\n", name, a.c_str(), b.c_str());
    return 1;
}

// Equal to within `rel`, element by element, where two paths put the same tokens through
// different batch shapes. The streamed-versus-resident gates stay bit-exact: this is only for a
// comparison upstream never promised to be bitwise, a wide prefill against one row at a time,
// whose kernels may accumulate in another order (seen on the ARM CPU backend from the 2026-10
// base: the three choices' log-probabilities differing by the same 1e-12 relative, the
// log-softmax normaliser one ulp apart). The bound is nine orders of magnitude below a wrong answer.
static int check_close(const char * name, const std::vector<double> & a, const std::vector<double> & b, double rel) {
    bool ok = a.size() == b.size();
    for (size_t i = 0; ok && i < a.size(); ++i)
        ok = std::fabs(a[i] - b[i]) <= rel * (std::fabs(a[i]) > std::fabs(b[i]) ? std::fabs(a[i]) : std::fabs(b[i]));
    if (ok) {
        std::printf("[PASS] %s\n", name);
        return 0;
    }
    std::string sa, sb;
    char buf[64];
    for (double v : a) {
        std::snprintf(buf, sizeof buf, "%a ", v);
        sa += buf;
    }
    for (double v : b) {
        std::snprintf(buf, sizeof buf, "%a ", v);
        sb += buf;
    }
    std::printf("[FAIL] %s\n  A: %s\n  B: %s\n", name, sa.c_str(), sb.c_str());
    return 1;
}

// G25h's placement: the model held whole on one device, every block there.
static RunConfig held_whole_on(const std::string & model, const std::string & dev_name) {
    RunConfig whole = base(model);
    whole.moe.enabled = false;
    whole.n_gpu_layers = read_gguf_model_info(model.c_str()).n_block;
    whole.device_split = {{dev_name, whole.n_gpu_layers}};
    whole.n_ctx = 2048;
    whole.n_predict = 64;
    return whole;
}

// G25h's device: one whose backend exports "ggml_backend_buffer_get_host_base" (a capability, never a
// device's name) and whose own buffers have a host address; empty where there is none.
static std::string host_writable_device() {
    std::string dev_name;
    for (size_t i = 0; i < ggml_backend_dev_count() && dev_name.empty(); ++i) {
        ggml_backend_dev_t d = ggml_backend_dev_get(i);
        const auto type = ggml_backend_dev_type(d);
        ggml_backend_reg_t reg = ggml_backend_dev_backend_reg(d);
        if ((type != GGML_BACKEND_DEVICE_TYPE_GPU && type != GGML_BACKEND_DEVICE_TYPE_IGPU) || reg == nullptr) {
            continue;
        }
        // exporting the function is not enough: the device's own buffers must have a host address (a
        // virtual machine's GPU keeps Metal buffers in private storage, which the host cannot write)
        using host_base_fn = void * (*) (ggml_backend_buffer_t);
        const auto host_base = (host_base_fn) ggml_backend_reg_get_proc_address(reg, bmoe::procs::k_buffer_host_base);
        if (host_base == nullptr) {
            continue;
        }
        ggml_backend_buffer_t probe = ggml_backend_buft_alloc_buffer(ggml_backend_dev_buffer_type(d), 4096);
        if (probe != nullptr && host_base(probe) != nullptr) {
            dev_name = ggml_backend_dev_name(d);
        }
        ggml_backend_buffer_free(probe);
    }
    return dev_name;
}

// G25h's reference for a run on that device: the same cache, its misses copied from the host experts
// as they always were, nothing read ahead, lent or warmed. It computes through the same cached matmuls,
// so a byte a fill, a read-ahead, the lend or the warm put wrong is the only thing that can differ.
// The model held whole is not the reference: there the device computes the experts with other kernels
// (no slot lookup, routing fused differently), equal to the cache's in the tokens they pick only until
// two candidates come close, which a longer answer reaches (measured on Metal: the log-probabilities
// differ from the first decoded token, while this reference matches the cache bit for bit).
static RunConfig copied_ref(RunConfig c) {
    c.moe.device_cache_fill_lanes = 0;
    c.moe.device_cache_read_ahead = 0;
    c.moe.device_cache_fill_delay_us = 0;
    c.moe.device_cache_lend = false;
    c.moe.device_cache_warm = false;
    c.moe.device_cache_warm_experts = nullptr;
    return c;
}

// G25h's comparisons on that device, the number that failed.
static int g25h_compare(const std::string & model, const std::string & dev_name) {
    int fails = 0;
    std::string err;
    const RunConfig whole = held_whole_on(model, dev_name);
    std::string wide_prompt;
    for (int i = 0; i < 24; ++i) {
        wide_prompt += "the streamed experts fill the slots again ";
    }
    RunConfig filled = whole;
    filled.buft_overrides = {"\\.ffn_(up|down|gate|gate_up)_(ch|)exps"};
    filled.moe.device_cache_mb = 3; // a part of the experts, so that slots are evicted and read ahead
    filled.moe.device_cache_headroom_mb = k_gate_cache_headroom_mb;
    filled.moe.device_cache_fill_lanes = 2;
    filled.moe.device_cache_read_ahead = 2;
    filled.moe.device_cache_fill_delay_us = 5000;
    RunConfig filled_lend = filled;
    filled_lend.prompt = wide_prompt;
    filled_lend.n_ubatch = 128;
    filled_lend.moe.device_cache_lend = true;

    std::string s_ref, s_ref_w, s_a, s_c;
    if (!gen(copied_ref(filled), s_ref, err) || !gen(copied_ref(filled_lend), s_ref_w, err) || !gen(filled, s_a, err) ||
        !gen(filled_lend, s_c, err)) {
        std::printf("[FAIL] G25h a run on %s failed: %s\n", dev_name.c_str(), err.c_str());
        ++fails;
    } else {
        fails += check("G25h a) device cache filled in place, read ahead == filled by copies", s_ref, s_a);
        fails += check("G25h c) the same lent to a wide prompt == filled by copies", s_ref_w, s_c);
        // d) warmed at load, in place, with more experts than it holds, then read ahead as in a).
        RunConfig filled_warm = filled;
        filled_warm.moe.device_cache_warm = true;
        filled_warm.moe.device_cache_warm_experts = every_expert(model);
        std::string s_d;
        bool warmed = false;
        if (!gen_warm(filled_warm, s_d, warmed, err)) {
            std::printf("[FAIL] G25h d) a warmed run on %s failed: %s\n", dev_name.c_str(), err.c_str());
            ++fails;
        } else {
            fails += check("G25h d) the same warmed at load == filled by copies", s_ref, s_d);
            if (!warmed) {
                std::printf("[FAIL] G25h d) the warm filled no slot\n");
                ++fails;
            }
        }
    }
    return fails;
}

int main(int argc, char ** argv) {
    std::setvbuf(stdout, nullptr, _IONBF, 0); // a crash must not swallow the verdicts printed before it
    if (argc < 2) {
        std::fprintf(stderr, "usage: %s <tiny-moe.gguf>\n", argv[0]);
        return 2;
    }
    const std::string model = argv[1];
    // --require-hook: this build is expected to carry the fork's expert-ready hook, so the overlap
    // gates must run and their absence is a failure, not a skip. A module build only learns at run
    // time which CPU backend it loaded; without this, a bump or a stripped module would retire G4,
    // G5b and S2 without a word and the suite would stay green. CI passes it on the job whose
    // purpose is to prove --overlap byte-identical (BMOE_GATES_REQUIRE_HOOK).
    bool require_hook = false;
    std::string g25h_on; // G25h, run in a process of its own: see there
    for (int i = 2; i < argc; ++i) {
        if (std::string(argv[i]) == "--require-hook") require_hook = true;
        if (std::string(argv[i]) == "--g25h-on" && i + 1 < argc) g25h_on = argv[++i];
    }
    // The backends come from beside this executable, loaded the way the engine loads them, and the
    // hook is judged on what loaded: asked before any backend is registered, the registry has no
    // CPU device and the answer would be "absent" on every build.
    register_backends();
    if (!g25h_on.empty()) return (std::min)(g25h_compare(model, g25h_on), 100); // parenthesised: windows.h defines min
    const bool have_hook = expert_ready_hook_available();
    int hook_missing = 0;
    if (require_hook && !have_hook) {
        std::printf("[FAIL] the CPU backend loaded here has no expert-ready hook, and --require-hook says this build "
                    "must: G4, G5b and S2 cannot run\n");
        hook_missing = 1;
    }
    const bool adjacent_moe = has_adjacent_moe_layers(model);

    // resident reference
    RunConfig resident = base(model);
    resident.moe.enabled = false;

    // streaming, cache off
    RunConfig stream0 = base(model);
    stream0.moe.enabled = true;
    stream0.moe.cache_mb = 0;
    stream0.moe.io_threads = 4;

    // streaming, small LRU cache (pathological band → force it on for the test)
    RunConfig streamc = base(model);
    streamc.moe.enabled = true;
    streamc.moe.cache_mb = 2;
    streamc.moe.force_cache = true;
    streamc.moe.io_threads = 4;

    // streaming, load-all baseline
    RunConfig streamall = base(model);
    streamall.moe.enabled = true;
    streamall.moe.cache_mb = 0;
    streamall.moe.load_all = true;

    // streaming, cache off, dense weights read via O_DIRECT into anon buffers and rebound (the
    // Anonymous policy, which does not warm — so the gate exercises the rebind alone: the rebound
    // bytes must equal the mmap reference).
    RunConfig dense_od = base(model);
    dense_od.moe.enabled = true;
    dense_od.moe.cache_mb = 0;
    dense_od.moe.io_threads = 4;
    dense_od.moe.dense_weights = DenseWeightsMode::Anonymous;

    // Same, but with the expert stream's O_DIRECT off: the dense reader still bypasses the cache on
    // its own choice, so this proves the rebind is byte-identical regardless of the expert flag.
    RunConfig dense_od_buf = dense_od;
    dense_od_buf.moe.o_direct = false;

    // Row-gathered dense tables served from flash instead of RAM. The table is bound to reserved
    // address space, so a row the policy failed to fetch is not a slightly wrong weight — it is
    // unwritten memory, and the output diverges immediately. That makes byte-identity the whole
    // test: G15a covers the ordinary path, G15b the eviction path, with a window of one slab so that
    // almost every gather has to re-read what the previous one just handed back.
    RunConfig rows = base(model);
    rows.moe.enabled = true;
    rows.moe.cache_mb = 0;
    rows.moe.io_threads = 4;
    rows.moe.row_stream = true;

    RunConfig rows_tight = rows;
    rows_tight.moe.row_stream_mb = 0; // clamped to a single slab: maximum eviction pressure

    std::string s_res, s_s0, s_sc, s_all, s_dod, s_dodb, err;
    if (!gen(resident, s_res, err)) {
        std::fprintf(stderr, "resident run failed: %s\n", err.c_str());
        return 2;
    }
    if (!gen(stream0, s_s0, err)) {
        std::fprintf(stderr, "stream0 run failed: %s\n", err.c_str());
        return 2;
    }
    if (!gen(streamc, s_sc, err)) {
        std::fprintf(stderr, "streamc run failed: %s\n", err.c_str());
        return 2;
    }
    if (!gen(streamall, s_all, err)) {
        std::fprintf(stderr, "load-all run failed: %s\n", err.c_str());
        return 2;
    }
    if (!gen(dense_od, s_dod, err)) {
        std::fprintf(stderr, "dense-odirect run failed: %s\n", err.c_str());
        return 2;
    }
    if (!gen(dense_od_buf, s_dodb, err)) {
        std::fprintf(stderr, "dense-odirect(no O_DIRECT) run failed: %s\n", err.c_str());
        return 2;
    }
    std::string s_rows, s_rows_tight;
    if (!gen(rows, s_rows, err)) {
        std::fprintf(stderr, "row-stream run failed: %s\n", err.c_str());
        return 2;
    }
    if (!gen(rows_tight, s_rows_tight, err)) {
        std::fprintf(stderr, "row-stream(one-slab window) run failed: %s\n", err.c_str());
        return 2;
    }

    int fails = hook_missing; // --require-hook with the hook absent: one failure before any gate
    fails += check("G1 resident == streaming(cache off)", s_res, s_s0);
    fails += check("G2 streaming(cache off) == streaming(LRU cache)", s_s0, s_sc);

    // G2l — plain LRU picks other victims from the same tiny budget than the default decayed
    // frequency; the bytes a token consumes, and so its output, must not move.
    {
        RunConfig lru = streamc;
        lru.moe.cache_freq_half_life = 0;
        std::string s_lru;
        if (!gen(lru, s_lru, err)) {
            std::fprintf(stderr, "streaming(LRU cache) run failed: %s\n", err.c_str());
            return 2;
        }
        fails += check("G2l streaming(cache off) == streaming(LRU cache)", s_s0, s_lru);
    }

    // G2p — a prompt's misses admitted cold, under LRU and under decayed frequency. The width that
    // makes a graph a prompt is lowered so the gate reaches the cold path whatever its template, and
    // the run must show it went there: a cold path never taken would pass vacuously.
    for (int hl : {0, MoeStreamConfig::cache_freq_half_life_default}) {
        RunConfig cold = streamc;
        cold.moe.cache_prefill_cold = true;
        cold.moe.test_prefill_cold_min_tokens = 2;
        cold.moe.cache_freq_half_life = hl;
        RunResult r = run(cold);
        if (!r) {
            std::fprintf(stderr, "streaming(prefill-cold cache) run failed: %s\n", r.error.c_str());
            return 2;
        }
        const std::string label = hl ? "G2p streaming(cache off) == streaming(prompt admitted cold, decayed frequency)"
                                     : "G2p streaming(cache off) == streaming(prompt admitted cold, LRU)";
        fails += check(label.c_str(), s_s0, r.generated_text);
        if (r.summary.cache_cold_admits <= 0) {
            std::printf("[FAIL] %s: no miss was admitted cold\n", label.c_str());
            ++fails;
        } else {
            std::printf("[PASS] %s: %lld misses admitted cold\n", label.c_str(), r.summary.cache_cold_admits);
        }
    }

    // G2r — the routing record the planner prices the cache from is the engine's own: replayed
    // through the planner's replay (bmoe/routing.h) at the run's budget and eviction policy, it must give the hit rate
    // the engine's cache measured, prompt included and decode alone. Bounded by the record's own limit.
    {
        // The run's own eviction policy. The prompt is admitted hot here: the replay keeps it as one
        // batch, where the engine's last narrow piece re-promotes what a cold admission put at the
        // drop end (bmoe/routing.h), so the identity is held with the cold admission off.
        RunConfig recc = streamc;
        recc.moe.cache_prefill_cold = false;
        RunResult r = run(recc);
        const RoutingTrace & rec = r.routing;
        const int hl = recc.moe.cache_freq_half_life;
        const ReplayCounts rp = replay_cache(rec, (uint64_t) recc.moe.cache_mb << 20, hl);
        RoutingTrace back;
        std::string perr;
        const bool round = parse_routing_trace(format_routing_trace(rec), back, perr) &&
                           replay_cache(back, (uint64_t) recc.moe.cache_mb << 20, hl).hits == rp.hits;
        const double cum = 100.0 * rp.hit(), dec = 100.0 * rp.decode_hit();
        if (!r || rec.empty() || rec.decode_tokens == 0 || rec.decode_tokens > (uint32_t) r.summary.n_generated ||
            rec.prefill_tokens == 0 || std::fabs(cum - r.summary.cache_hit_pct) > 0.05 ||
            std::fabs(dec - r.summary.cache_hit_decode_pct) > 0.05 || !round) {
            std::printf("[FAIL] G2r routing record replays to the measured hit rate: %u prompt + %u decode tokens, "
                        "replay %.2f%% / %.2f%% decode, engine %.2f%% / %.2f%%%s\n",
                        rec.prefill_tokens, rec.decode_tokens, cum, dec, r.summary.cache_hit_pct,
                        r.summary.cache_hit_decode_pct, round ? "" : ", and it does not read back");
            ++fails;
        } else {
            std::printf("[PASS] G2r routing record (%u prompt + %u decode tokens) replays to the engine's "
                        "%.2f%% (%.2f%% decode)\n",
                        rec.prefill_tokens, rec.decode_tokens, r.summary.cache_hit_pct, r.summary.cache_hit_decode_pct);
        }
        RunConfig capped = streamc;
        capped.moe.routing_record_tokens = 4;
        RunConfig off = streamc;
        off.moe.routing_record_tokens = 0;
        const RunResult rc = run(capped);
        const RunResult ro = run(off);
        if (!rc || !ro || rc.routing.decode_tokens != 4 || !ro.routing.empty() ||
            rc.generated_text != r.generated_text || ro.generated_text != r.generated_text) {
            std::printf("[FAIL] G2r' the record stops at its bound, is off at 0, and changes no output (%u decode "
                        "tokens at a bound of 4, %zu batches off)\n",
                        rc.routing.decode_tokens, ro.routing.batches.size());
            ++fails;
        } else {
            std::printf("[PASS] G2r' the record stops at its bound, is off at 0, and changes no output\n");
        }
        // G2v — the plan counts a token's routed layers, and the bytes it routes through, as the
        // engine routes them. The profile a plan is made from (the file, with the engine's own layer
        // count) against the record of this run: a model whose graph runs a block more than once
        // routes at every run, and a plan that counted its blocks would price half the token.
        {
            const ModelProfile planned = probe_model(model.c_str(), probe_engine_layers(model.c_str()));
            uint64_t routings = 0, bytes = 0;
            for (const RoutingBatch & b : rec.batches) {
                if (!b.decode) continue;
                ++routings;
                if (b.layer < rec.expert_bytes.size()) bytes += (uint64_t) b.experts.size() * rec.expert_bytes[b.layer];
            }
            const uint64_t tokens = rec.decode_tokens;
            const uint64_t want_bytes = planned.token_cycle_bytes * tokens;
            // The profile averages the runs over the blocks, so it may be a byte per token short.
            const bool bytes_ok = bytes >= want_bytes && bytes - want_bytes <= tokens;
            if (!planned.ok || tokens == 0 || routings != (uint64_t) planned.moe_layer_runs() * tokens || !bytes_ok) {
                std::printf(
                    "[FAIL] G2v the plan's token is the engine's: %llu routings and %llu bytes over %llu decoded "
                    "tokens, planned %u routings and %llu bytes a token (%u layers over %u blocks)\n",
                    (unsigned long long) routings, (unsigned long long) bytes, (unsigned long long) tokens,
                    planned.moe_layer_runs(), (unsigned long long) planned.token_cycle_bytes, planned.n_layer,
                    planned.n_block);
                ++fails;
            } else {
                std::printf(
                    "[PASS] G2v the plan's token is the engine's: %u routings and %llu bytes a token (%u layers "
                    "over %u blocks)\n",
                    planned.moe_layer_runs(), (unsigned long long) planned.token_cycle_bytes, planned.n_layer,
                    planned.n_block);
            }
        }
    }
    // G2u — a run that does not stream records its routing only when asked to, and the record is the
    // same routing a streamed run of the same prompt asked its cache for (routing does not depend on
    // where an expert lives). Asked or not, the output is the resident run's.
    {
        RunConfig plain = base(model);
        RunConfig asked = plain;
        asked.moe.record_unstreamed = true;
        const RunResult rp = run(plain);
        const RunResult ra = run(asked);
        const RunResult rs = run(streamc);
        size_t same = 0, decoded = 0;
        for (size_t i = 0, j = 0; i < ra.routing.batches.size() && j < rs.routing.batches.size();) {
            const RoutingBatch & a = ra.routing.batches[i];
            const RoutingBatch & b = rs.routing.batches[j];
            if (!a.decode) {
                ++i;
                continue;
            }
            if (!b.decode) {
                ++j;
                continue;
            }
            ++decoded;
            same += a.layer == b.layer && a.experts == b.experts;
            ++i;
            ++j;
        }
        if (!rp || !ra || !rp.routing.empty() || ra.routing.decode_tokens == 0 ||
            ra.generated_text != rp.generated_text || decoded == 0 || same != decoded) {
            std::printf("[FAIL] G2u an unstreamed run records only when asked, the routing a stream asks for, and "
                        "changes no output (%zu batches unasked, %u decode tokens asked, %zu of %zu decode batches "
                        "match the stream's)\n",
                        rp.routing.batches.size(), ra.routing.decode_tokens, same, decoded);
            ++fails;
        } else {
            std::printf("[PASS] G2u an unstreamed run records only when asked (%u decode tokens), the routing a "
                        "stream asks for, and changes no output\n",
                        ra.routing.decode_tokens);
        }
    }
    fails += check("G3 streaming(selective) == streaming(load-all)", s_s0, s_all);
    // G6: rebinding the dense weights onto O_DIRECT anon buffers must not change a byte — same
    // bytes, same offsets, so identical output to the mmap-resident reference. This is the
    // correctness proof for --dense-odirect (the risk is rebinding the wrong tensor).
    fails += check("G6 dense-odirect(rebind) == resident", s_res, s_dod);
    // G7: the rebind is byte-identical whether or not the dense read bypassed the page cache.
    fails += check("G7 dense=anon + expert O_DIRECT off == resident", s_res, s_dodb);
    fails += check("G15a row-stream(row-gathered tables from flash) == resident", s_res, s_rows);
    fails += check("G15b row-stream(one-slab window, evicting) == resident", s_res, s_rows_tight);

    // G21 — the discardable cache. An entry nothing used for one pass of the stack is offered to the
    // kernel, which may drop it; a lookup then has to notice and read it again. Pressure cannot be
    // summoned in a test, so cache_discard_drop drops an offered entry just before a lookup takes
    // it back: each such hit is a re-read, and a lost entry served as a hit would be zeros in a
    // weight, which no output survives. The cache holds every expert, so nothing is evicted and every
    // drop is a would-be hit. G21a also proves the drops happened - a gate whose path never ran
    // would pass the same way. G18b is the same cache offered and never dropped (reclaim intact).
    // A platform without the mechanism (pio::vm_discard_supported) keeps an ordinary cache: nothing
    // is offered, so there is no re-read path to prove.
    if (!pio::vm_discard_supported()) {
        std::printf("[SKIP] G21a-d (this platform offers no memory for the kernel to drop)\n");
    } else {
        RunConfig dropall = base(model);
        dropall.moe.enabled = true;
        dropall.moe.cache_mb = 64;
        dropall.moe.force_cache = true;
        dropall.moe.io_threads = 4;
        dropall.moe.cache_discard = true;
        dropall.moe.cache_discard_drop = true;
        RunConfig offered = dropall;
        offered.moe.cache_discard_drop = false;
        const RunResult rd = run(dropall);
        const RunResult ro = run(offered);
        if (!rd || !ro) {
            std::fprintf(stderr, "G21 run failed: %s\n", (!rd ? rd.error : ro.error).c_str());
            return 2;
        }
        fails += check("G21a discardable cache, every offered entry dropped == streaming(cache off)", s_s0,
                       rd.generated_text);
        fails += check("G21b discardable cache, offered and kept == streaming(cache off)", s_s0, ro.generated_text);
        // The re-read path must have run: a gate whose drops were never looked up would pass the
        // same way. (The tail sweep is the policy's, proven without a model in discardable_entries.)
        if (rd.summary.cache_discarded_on_hit == 0) {
            std::printf("[FAIL] G21a no lookup found an entry dropped: the re-read path never ran\n");
            ++fails;
        } else {
            std::printf("[PASS] G21a %lld lookups found their entry dropped and read it again\n",
                        rd.summary.cache_discarded_on_hit);
        }
        // G21d - #505's cold admission and the discard together: a dropped entry looked up by a wide
        // graph is that graph's miss, admitted at the cold end like the others, so a prompt still
        // cannot flush what decode reuses, and the re-read is still byte-identical.
        RunConfig coldrop = dropall;
        coldrop.moe.cache_prefill_cold = true;
        coldrop.moe.test_prefill_cold_min_tokens = 2;
        const RunResult rc = run(coldrop);
        if (!rc) {
            std::fprintf(stderr, "G21d run failed: %s\n", rc.error.c_str());
            return 2;
        }
        fails += check("G21d discardable cache dropped, prompt admitted cold == streaming(cache off)", s_s0,
                       rc.generated_text);
        if (rc.summary.cache_discarded_on_hit == 0 || rc.summary.cache_cold_admits == 0) {
            std::printf("[FAIL] G21d the cold re-read path never ran (%lld dropped hits, %lld cold admits)\n",
                        rc.summary.cache_discarded_on_hit, rc.summary.cache_cold_admits);
            ++fails;
        }
    }

    if (!have_hook) {
        std::printf("[SKIP] G4 (the CPU backend here has no expert-ready hook)\n");
    } else {
        // overlap, cache off
        RunConfig ov0 = base(model);
        ov0.moe.enabled = true;
        ov0.moe.cache_mb = 0;
        ov0.moe.io_threads = 4;
        ov0.moe.overlap = true;

        // overlap, small forced cache (same cache config as G2's streamc)
        RunConfig ovc = base(model);
        ovc.moe.enabled = true;
        ovc.moe.cache_mb = 2;
        ovc.moe.force_cache = true;
        ovc.moe.io_threads = 4;
        ovc.moe.overlap = true;

        // overlap, cache off, single I/O lane (stress: the compute threads stall on every expert)
        RunConfig ov1 = base(model);
        ov1.moe.enabled = true;
        ov1.moe.cache_mb = 0;
        ov1.moe.io_threads = 1;
        ov1.moe.overlap = true;

        // overlap, cache, two-wave publish: the lanes wake on the first projection's jobs and the
        // batch grows mid-generation. Exercises the grown-batch worker predicate and the split
        // commit; the wait-per-expert hook must still gate every projection to the same bytes.
        RunConfig ov2w = base(model);
        ov2w.moe.enabled = true;
        ov2w.moe.cache_mb = 2;
        ov2w.moe.force_cache = true;
        ov2w.moe.io_threads = 4;
        ov2w.moe.overlap = true;
        ov2w.moe.io_two_wave = true;

        std::string s_ov0, s_ovc, s_ov1, s_ov2w;
        if (!gen(ov0, s_ov0, err)) {
            std::fprintf(stderr, "overlap(cache off) run failed: %s\n", err.c_str());
            return 2;
        }
        if (!gen(ovc, s_ovc, err)) {
            std::fprintf(stderr, "overlap(cache) run failed: %s\n", err.c_str());
            return 2;
        }
        if (!gen(ov1, s_ov1, err)) {
            std::fprintf(stderr, "overlap(io_threads=1) run failed: %s\n", err.c_str());
            return 2;
        }
        if (!gen(ov2w, s_ov2w, err)) {
            std::fprintf(stderr, "overlap(two-wave) run failed: %s\n", err.c_str());
            return 2;
        }
        fails += check("G4a overlap(cache off) == streaming(cache off)", s_s0, s_ov0);
        fails += check("G4b overlap(LRU cache) == streaming(cache off)", s_s0, s_ovc);
        fails += check("G4c overlap(io_threads=1) == streaming(cache off)", s_s0, s_ov1);
        fails += check("G4d overlap(two-wave publish) == streaming(cache off)", s_s0, s_ov2w);
        {
            RunConfig ovl = ovc;
            ovl.moe.cache_freq_half_life = 0;
            std::string s_ovl;
            if (!gen(ovl, s_ovl, err)) {
                std::fprintf(stderr, "overlap(LRU cache) run failed: %s\n", err.c_str());
                return 2;
            }
            fails += check("G4l overlap(LRU cache) == streaming(cache off)", s_s0, s_ovl);
        }
        {
            RunConfig ovp = ovc;
            ovp.moe.cache_prefill_cold = true;
            ovp.moe.test_prefill_cold_min_tokens = 2;
            std::string s_ovp;
            if (!gen(ovp, s_ovp, err)) {
                std::fprintf(stderr, "overlap(prompt admitted cold) run failed: %s\n", err.c_str());
                return 2;
            }
            fails += check("G4p overlap(prompt admitted cold) == streaming(cache off)", s_s0, s_ovp);
        }

        // G21c — the discard re-read on the async path: a dropped hit has to become a miss whose
        // reads are published and waited on per expert, with two-wave splitting its commits.
        if (pio::vm_discard_supported()) {
            RunConfig ovdrop = ov2w;
            ovdrop.moe.cache_mb = 64;
            ovdrop.moe.cache_discard = true;
            ovdrop.moe.cache_discard_drop = true;
            const RunResult rod = run(ovdrop);
            if (!rod) {
                std::fprintf(stderr, "G21c run failed: %s\n", rod.error.c_str());
                return 2;
            }
            fails += check("G21c overlap + two-wave, every offered entry dropped == streaming(cache off)", s_s0,
                           rod.generated_text);
            if (rod.summary.cache_discarded_on_hit == 0) {
                std::printf("[FAIL] G21c no entry was dropped and read again on the async path\n");
                ++fails;
            }
        }
    }

    // ── S1/S2: warm cache across Session generates must not change bytes ──
    // A forced small LRU cache so the first generate leaves state (resident + evicted entries)
    // the second one reuses — exercising the "starts warm" path, not a cold re-run.
    RunConfig sess = base(model);
    sess.moe.enabled = true;
    sess.moe.cache_mb = 2;
    sess.moe.force_cache = true;
    sess.moe.io_threads = 4;

    std::string s_g1, s_g2;
    if (!session_two_gens(sess, s_g1, s_g2, err)) {
        std::fprintf(stderr, "session run failed: %s\n", err.c_str());
        return 2;
    }
    fails += check("S1a session generate #1 == resident", s_res, s_g1);
    fails += check("S1b session generate #2 (warm cache) == resident", s_res, s_g2);

    // S3: an explicit runtime budget change (set_cache_budget_mb, as an app's memory-pressure callback
    // makes it) evicts warm entries mid-session; the next generation must rebuild them from flash
    // byte-for-byte. Reuse the small forced cache, then drop it to ~0 MiB between generates to force a
    // full eviction pass.
    std::string s_sh1, s_sh2;
    if (!session_shrink_gen(sess, /*shrink_mib=*/0, s_sh1, s_sh2, err)) {
        std::fprintf(stderr, "session shrink run failed: %s\n", err.c_str());
        return 2;
    }
    fails += check("S3a session generate #1 == resident", s_res, s_sh1);
    fails += check("S3b session generate #2 (after budget shrink) == resident", s_res, s_sh2);

    // ── G29: a new chat after another conversation must read like a fresh session ──
    // (d), the same with a prefill device, runs in the G16 block, which has the device.
    {
        const std::string other = k_other_conversation;
        std::string s_nc_res, s_nc_str, s_cont;
        if (!session_after_other(resident, other, /*new_chat=*/true, s_nc_res, err) ||
            !session_after_other(sess, other, /*new_chat=*/true, s_nc_str, err) ||
            !session_after_other(resident, other, /*new_chat=*/false, s_cont, err)) {
            std::fprintf(stderr, "G29 session run failed: %s\n", err.c_str());
            return 2;
        }
        fails += check("G29a resident: new chat after another conversation == fresh", s_res, s_nc_res);
        fails += check("G29b streaming(LRU cache): new chat after another conversation == fresh", s_res, s_nc_str);
        // A tiny model may answer the reference prompt with the same greedy bytes whatever came
        // before it, and there the control can show nothing: G29a/b only prove the drop is
        // consistent. The models whose answer does depend on their past (the hybrid stacks among
        // them) are the runs that show the gate would see a leak.
        if (s_cont == s_res) {
            std::printf("[N/A]  G29c control: this model's greedy output ignores earlier context, so a leak "
                        "would not show here; the runs where the control passes cover it\n");
        } else {
            std::printf("[PASS] G29c control: continuing the other conversation changes the output\n");
        }
        std::string p_fresh, p_after;
        if (!ppl_after_other(resident, "", p_fresh, err) || !ppl_after_other(resident, other, p_after, err)) {
            std::fprintf(stderr, "G29e perplexity run failed: %s\n", err.c_str());
            return 2;
        }
        fails += check("G29e resident: perplexity after another conversation == fresh (nll/top1, bit for bit)", p_fresh,
                       p_after);
    }

    // ── G5: temporal prefetch must not change bytes ──
    // A forced cache (prefetch needs one) plus a couple of look-ahead layers, exercising the
    // speculative queue, integration and eviction against the plain streamed reference.
    RunConfig pf = base(model);
    pf.moe.enabled = true;
    pf.moe.cache_mb = 2;
    pf.moe.force_cache = true;
    pf.moe.io_threads = 4;
    pf.moe.prefetch_layers = 2;
    std::string s_pf;
    if (!gen(pf, s_pf, err)) {
        std::fprintf(stderr, "prefetch run failed: %s\n", err.c_str());
        return 2;
    }
    fails += check("G5a streaming(prefetch) == streaming(cache off)", s_s0, s_pf);

    if (!have_hook) {
        std::printf("[SKIP] G5b (the CPU backend here has no expert-ready hook)\n");
    } else {
        RunConfig pf_ov = pf;
        pf_ov.moe.overlap = true;
        std::string s_pf_ov;
        if (!gen(pf_ov, s_pf_ov, err)) {
            std::fprintf(stderr, "prefetch overlap run failed: %s\n", err.c_str());
            return 2;
        }
        fails += check("G5b overlap(prefetch) == streaming(cache off)", s_s0, s_pf_ov);
    }

    // G5c forces speculative reads to complete synchronously, so the integrate-then-hit path (a
    // prefetched expert becoming resident and a later routing hitting it) is deterministically
    // exercised — the timing race in G5a/b rarely reaches it on a fast host.
    RunConfig pf_sync = pf;
    pf_sync.moe.prefetch_sync = true;
    std::string s_pf_sync;
    if (!gen(pf_sync, s_pf_sync, err)) {
        std::fprintf(stderr, "prefetch(sync) run failed: %s\n", err.c_str());
        return 2;
    }
    fails += check("G5c prefetch(sync integrate+hit) == streaming(cache off)", s_s0, s_pf_sync);

    if (!have_hook) {
        std::printf("[SKIP] S2 (the CPU backend here has no expert-ready hook)\n");
    } else {
        RunConfig sess_ov = sess;
        sess_ov.moe.overlap = true;
        std::string s_og1, s_og2;
        if (!session_two_gens(sess_ov, s_og1, s_og2, err)) {
            std::fprintf(stderr, "session overlap run failed: %s\n", err.c_str());
            return 2;
        }
        fails += check("S2a session+overlap generate #1 == resident", s_res, s_og1);
        fails += check("S2b session+overlap generate #2 (warm cache) == resident", s_res, s_og2);
    }

    // G8 — cache-aware expert dropping, plumbing vs policy.
    //
    // Arming the policy moves load_layer() from the topk node to the terminal node of the layer's
    // weight chain, and has the hook learn which node that is. That machinery must be transparent:
    // with a threshold below any weight the router can produce, nothing is dropped and the output
    // must stay byte-identical to the undropped stream. This separates "the deferral is correct"
    // from "the policy is lossy" — only the second is allowed to change bytes, and a regression in
    // the first would otherwise hide behind the expected difference.
    // The policy needs a real LRU cache: with the cache off every expert reads as a miss, so it
    // would degenerate into an unconditional weight cut and the repointing below would never face
    // the reserved-but-uncommitted slot it exists to avoid. The small forced budget is the same one
    // G2 uses to provoke evictions, so misses and hits both occur.
    RunConfig drop_inert = base(model);
    drop_inert.moe.enabled = true;
    drop_inert.moe.cache_mb = 2;
    drop_inert.moe.force_cache = true;
    drop_inert.moe.io_threads = 4;
    drop_inert.moe.drop_cold_frac = 1e-6f;
    std::string s_drop_inert;
    if (!gen(drop_inert, s_drop_inert, err)) {
        std::fprintf(stderr, "drop(inert threshold) run failed: %s\n", err.c_str());
        return 2;
    }
    fails += check("G8a drop(threshold below any weight) == streaming(cached, undropped)", s_sc, s_drop_inert);
    // The identity above only means anything if the policy really was armed and really dropped
    // nothing. Asserting the count separately turns "a weight happened to fall under the threshold"
    // from a mysterious byte mismatch into a legible failure.
    {
        RunResult r = run(drop_inert);
        if (!r || r.summary.experts_dropped != 0 || r.summary.experts_routed <= 0) {
            std::printf("[FAIL] G8a' inert threshold must examine routings and drop none (routed=%lld dropped=%lld)\n",
                        r.summary.experts_routed, r.summary.experts_dropped);
            ++fails;
        } else {
            std::printf("[PASS] G8a' inert threshold examined %lld routings, dropped none\n", r.summary.experts_routed);
        }
    }

    // G8b — the same at full strength, against a cache small enough to be evicting constantly, so
    // dropped experts really do land on slots the cache has released. There is no reference output
    // to compare against (it is lossy by design), so the gate is that the engine survives it: a
    // dropped expert's slot is repointed at one that is certainly resident, so the matmul must never
    // read reserved-but-uncommitted memory and generation must still complete.
    RunConfig drop_hard = drop_inert;
    drop_hard.moe.drop_cold_frac = 1.0f;
    drop_hard.moe.drop_prefill = true;
    std::string s_drop_hard;
    if (!gen(drop_hard, s_drop_hard, err)) {
        std::fprintf(stderr, "drop(full strength) run failed: %s\n", err.c_str());
        return 2;
    }
    if (s_drop_hard.empty()) {
        std::printf("[FAIL] G8b drop(full strength) produced no output\n");
        ++fails;
    } else {
        std::printf("[PASS] G8b drop(full strength) generates without touching unloaded experts\n");
    }

    // G8c — the top-weighted expert is pinned, so a routing can never be emptied. Forcing top-k to
    // 1 makes every routed expert the top one, and dropping must then be a no-op at ANY threshold:
    // the output has to match the same k=1 run with the policy off, byte for byte. This also pins
    // down that the threshold is taken against the EFFECTIVE top-k discovered at runtime — a
    // hardcoded width would not survive the override.
    RunConfig k1 = base(model);
    k1.moe.enabled = true;
    k1.moe.cache_mb = 2;
    k1.moe.force_cache = true;
    k1.moe.io_threads = 4;
    k1.n_expert_used = 1;
    RunConfig k1_drop = k1;
    k1_drop.moe.drop_cold_frac = 1.0f;
    k1_drop.moe.drop_prefill = true;
    std::string s_k1, s_k1_drop;
    if (!gen(k1, s_k1, err) || !gen(k1_drop, s_k1_drop, err)) {
        std::fprintf(stderr, "top-k=1 drop run failed: %s\n", err.c_str());
        return 2;
    }
    fails += check("G8c drop(full strength, top-k=1) == top-k=1 undropped (top expert pinned)", s_k1, s_k1_drop);

    // G8d — cache-aware substitution with a margin too small to move any routing must be
    // byte-identical to the same cached run, and must have examined routings while changing none.
    // Like G8a it runs against the small forced budget, so residency is a real mix of hits and
    // misses and the re-ranking has something to prefer — it just may not prefer it at this margin.
    RunConfig sub_inert = base(model);
    sub_inert.moe.enabled = true;
    sub_inert.moe.cache_mb = 2;
    sub_inert.moe.force_cache = true;
    sub_inert.moe.io_threads = 4;
    sub_inert.moe.substitute_lambda = 1e-6f;
    std::string s_sub_inert;
    if (!gen(sub_inert, s_sub_inert, err)) {
        std::fprintf(stderr, "substitute(inert margin) run failed: %s\n", err.c_str());
        return 2;
    }
    fails += check("G8d substitute(margin below any gap) == streaming(cached, unsubstituted)", s_sc, s_sub_inert);
    {
        RunResult r = run(sub_inert);
        if (!r || r.summary.experts_substituted != 0 || r.summary.experts_reranked <= 0) {
            std::printf("[FAIL] G8d' inert margin must examine routings and substitute none (reranked=%lld "
                        "substituted=%lld)\n",
                        r.summary.experts_reranked, r.summary.experts_substituted);
            ++fails;
        } else {
            std::printf("[PASS] G8d' inert margin examined %lld slots, substituted none\n", r.summary.experts_reranked);
        }
    }

    // G8e — at the full margin a resident expert outranks every non-resident one, so against a
    // cache that holds some of the layer the re-ranking MUST fire. There is no reference output (it
    // is lossy by design); the gate is that generation completes and that the policy demonstrably
    // acted: a count of zero here would mean the flag is inert, which is the failure mode that a
    // lossy knob with a plausible-looking output can hide indefinitely.
    RunConfig sub_full = sub_inert;
    sub_full.moe.substitute_lambda = 1.0f;
    {
        RunResult r = run(sub_full);
        if (!r || r.summary.experts_substituted <= 0 || r.generated_text.empty()) {
            std::printf("[FAIL] G8e substitute(full margin) must generate and substitute (reranked=%lld "
                        "substituted=%lld, %zu bytes)\n",
                        r ? r.summary.experts_reranked : 0LL, r ? r.summary.experts_substituted : 0LL,
                        r ? r.generated_text.size() : (size_t) 0);
            ++fails;
        } else {
            std::printf("[PASS] G8e substitute(full margin) generated, %lld/%lld reranked slots went to a resident "
                        "expert\n",
                        r.summary.experts_substituted, r.summary.experts_reranked);
        }
    }

    // G9 — the expert-prediction probe observes and nothing more.
    //
    // It isolates an extra node per layer and reads the router's inputs, which puts it inside the
    // most load-bearing callback in the engine. So the first thing to pin down is that it changes
    // nothing: same prompt, same bytes as the unprobed stream.
    RunConfig probe = base(model);
    probe.moe.enabled = true;
    probe.moe.cache_mb = 0;
    probe.moe.predict_log = true;
    std::string s_probe;
    if (!gen(probe, s_probe, err)) {
        std::fprintf(stderr, "predict-log run failed: %s\n", err.c_str());
        return 2;
    }
    fails += check("G9a predict-log == streaming(cache off) (the probe only observes)", s_s0, s_probe);

    // G9b — and that it measured something rather than reporting an empty run as a clean one.
    //
    // The load-bearing assertion is the CONTROL. It ranks experts from the layer's own gate matrix
    // and its own gate input — the same row read, GEMV and ranking the stale prediction uses, with
    // only the staleness removed — so it has to reproduce the selection llama.cpp computed from
    // those exact two tensors. A transposed matrix, a mis-strided row or a wrong token would leave
    // it near chance while the stale number stayed superficially plausible. It is checked against
    // 0.99 rather than 1.0 because the probe accumulates in scalar float where ggml does not, so a
    // routing whose top-k straddles a near-tie may legitimately order two experts differently.
    {
        RunResult r = run(probe);
        const PredictorStats & self = r.summary.predict_self;
        const PredictorStats & stale = r.summary.predict_stale;
        const PredictorStats & prev = r.summary.predict_prev;
        if (!r || self.rows == 0 || (adjacent_moe && stale.rows == 0) || prev.rows == 0) {
            std::printf("[FAIL] G9b probe scored nothing (self=%lld stale=%lld prev=%lld routings)\n", self.rows,
                        stale.rows, prev.rows);
            ++fails;
        } else if (self.hit_frac() < 0.99) {
            std::printf("[FAIL] G9b zero-staleness control only %.1f%% — the probe's own gate arithmetic disagrees "
                        "with the router it is measuring\n",
                        100.0 * self.hit_frac());
            ++fails;
        } else {
            std::printf("[PASS] G9b control %.1f%% over %lld routings (stale %.1f%%, prev-token %.1f%%)\n",
                        100.0 * self.hit_frac(), self.rows, 100.0 * stale.hit_frac(), 100.0 * prev.hit_frac());
        }
        // The per-layer breakdown is the half of the report conclusions get drawn from, so it must
        // exist and the three predictors must be indexed the same way — a table where one of them
        // is shifted or short would compare a layer against a different layer, legibly but wrongly.
        const size_t nst = r.summary.predict_stale_by_layer.size();
        if (r && (nst == 0 || r.summary.predict_prev_by_layer.size() != nst ||
                  r.summary.predict_self_by_layer.size() != nst)) {
            std::printf("[FAIL] G9b per-layer tables disagree (stale=%d prev=%d self=%d)\n", (int) nst,
                        (int) r.summary.predict_prev_by_layer.size(), (int) r.summary.predict_self_by_layer.size());
            ++fails;
        }
    }

    // G10 — predictive prefetch is speculation and nothing more.
    //
    // Same contract as the temporal prefetch (G5): whatever the predictor speculates, the routed
    // slices a token consumes — and thus its output — must not change. prefetch-sync completes the
    // speculative reads deterministically so the integrate-then-hit path is actually exercised on
    // a fast host, exactly as G5c does; the small forced cache makes hits and evictions both occur.
    RunConfig ppf = base(model);
    ppf.moe.enabled = true;
    ppf.moe.cache_mb = 2;
    ppf.moe.force_cache = true;
    ppf.moe.io_threads = 4;
    ppf.moe.predict_prefetch = true;
    ppf.moe.prefetch_sync = true;
    std::string s_ppf;
    if (!gen(ppf, s_ppf, err)) {
        std::fprintf(stderr, "predict-prefetch run failed: %s\n", err.c_str());
        return 2;
    }
    fails += check("G10a predict-prefetch(sync) == streaming(cache off)", s_s0, s_ppf);
    // The identity is only evidence if something was actually speculated: a predictor that never
    // fired would pass G10a vacuously. spec_experts counts what the speculative path fully read.
    {
        RunResult r = run(ppf);
        if (r && !adjacent_moe) {
            std::printf("[N/A ] G10b predict-prefetch: no two adjacent MoE blocks, nothing to predict forward\n");
        } else if (!r || r.summary.moe_spec_experts <= 0) {
            std::printf("[FAIL] G10b predict-prefetch speculated nothing (spec_experts=%lld)\n",
                        r.summary.moe_spec_experts);
            ++fails;
        } else {
            std::printf("[PASS] G10b predict-prefetch speculated %lld experts, %lld useful (%.0f%%)\n",
                        r.summary.moe_spec_experts, r.summary.moe_spec_useful,
                        r.summary.moe_spec_experts > 0 ? 100.0 * r.summary.moe_spec_useful / r.summary.moe_spec_experts
                                                       : 0.0);
        }
    }

    // G13 — the speculative decode loop, gated for real rather than declared untestable.
    //
    // Speculation is documented as not byte-identical, and for the MTP head that is true: its verify
    // decode evaluates several positions in one batch, and a batched matmul is not bit-identical to
    // that many single-token ones, so a near-tie can flip. The N-GRAM source escapes that on a
    // prompt with nothing to match. It abstains, every step takes the plain one-token path, and the
    // output must therefore equal the unspeculated run EXACTLY. That is a genuine gate over the
    // whole loop: the wider batch is built, the draft source is asked, the accept pass runs, the KV
    // is rewound at the end of the turn. Those are ~240 lines that touch the KV cache and had no
    // runtime coverage at all before this.
    // Abstention is forced rather than assumed. The first draft of this gate left the matcher at its
    // default and expected a synthetic model's output to repeat nothing; it drafted anyway (20
    // decodes for 24 tokens). The identity still held, but a gate must not rest on that: a verify
    // batch evaluates several positions at once, and the docs are explicit that a near-tie can then
    // order differently. Requiring a match longer than the whole generation makes the source unable
    // to fire, so the plain path is taken by construction and the identity is structural.
    RunConfig spec_ngram = base(model);
    spec_ngram.moe.enabled = true;
    spec_ngram.moe.cache_mb = 0;
    spec_ngram.moe.io_threads = 4;
    spec_ngram.spec.source = DraftSource::ngram;
    spec_ngram.spec.draft_max = 3;
    // Both bounds, because validate() rejects a floor above the longest suffix considered. A match
    // this long cannot exist inside a generation this short, so the source can never fire.
    spec_ngram.spec.ngram_max_match = SpecConfig::ngram_match_limit;
    spec_ngram.spec.ngram_min_match = SpecConfig::ngram_match_limit;
    std::string s_spec_ngram;
    if (!gen(spec_ngram, s_spec_ngram, err)) {
        std::fprintf(stderr, "ngram speculative run failed: %s\n", err.c_str());
        return 2;
    }
    fails += check("G13a ngram speculation (forced to abstain) == streaming(cache off)", s_s0, s_spec_ngram);
    // And the loop really ran, rather than the source being disabled somewhere and the identity
    // holding for the boring reason. One verify decode per generated token, and zero drafting steps,
    // is exactly what a source that cannot fire produces.
    {
        RunResult r = run(spec_ngram);
        if (!r || r.summary.mtp_decodes != r.summary.n_generated || r.summary.drafted_steps != 0) {
            std::printf("[FAIL] G13b forced-abstain ngram must cost one decode per token and draft none "
                        "(decodes=%lld tokens=%d drafted=%lld)\n",
                        r ? r.summary.mtp_decodes : -1, r ? r.summary.n_generated : -1,
                        r ? r.summary.drafted_steps : -1);
            ++fails;
        } else {
            std::printf("[PASS] G13b forced-abstain ngram ran the verify loop at one decode per token (%lld)\n",
                        r.summary.mtp_decodes);
        }
    }

    // G13c — and the loop with drafting ACTUALLY ON. There is no reference output here (a batched
    // verify may order a near-tie differently), so the assertion is the one G8b makes for the lossy
    // drop policy: the machinery survives. Drafts are proposed, a wider batch is decoded, a prefix
    // is accepted, the rest is rolled back and the KV is trimmed at the end of the turn. A mistake
    // in any of those corrupts the context rather than the arithmetic, and shows up as empty or
    // truncated output.
    RunConfig spec_live = spec_ngram;
    spec_live.spec.ngram_min_match = 1; // fire on the shortest possible match, so it drafts often
    spec_live.spec.ngram_max_match = 12;
    std::string s_spec_live;
    if (!gen(spec_live, s_spec_live, err)) {
        std::fprintf(stderr, "ngram speculative (drafting) run failed: %s\n", err.c_str());
        return 2;
    }
    {
        RunResult r = run(spec_live);
        if (!r || s_spec_live.empty() || r.summary.drafted_steps <= 0 ||
            r.summary.mtp_decodes >= r.summary.n_generated) {
            std::printf("[FAIL] G13c drafting ngram must draft, amortise decodes and still generate "
                        "(drafted=%lld decodes=%lld tokens=%d empty=%d)\n",
                        r ? r.summary.drafted_steps : -1, r ? r.summary.mtp_decodes : -1,
                        r ? r.summary.n_generated : -1, (int) s_spec_live.empty());
            ++fails;
        } else {
            std::printf("[PASS] G13c drafting ngram: %lld steps drafted, %d tokens in %lld decodes\n",
                        r.summary.drafted_steps, r.summary.n_generated, r.summary.mtp_decodes);
        }
    }

    // G13d — the same loop under a sampling chain. Forced to abstain, the source checks no draft, so
    // every token is drawn as the unspeculated run draws it: the same chain, the same seed, one draw
    // per token, in the same order. The output must equal the sampled run without speculation
    // EXACTLY, which holds the plumbing to the plain path: validate() lets the pair through, the loop
    // draws from the session's chain, and nothing in the scaffolding draws on its own. The sampled
    // reference must also differ from the greedy one, or the chain was never applied and the identity
    // holds for the boring reason.
    RunConfig sampled = stream0;
    sampled.sampling.temp = 1.0f;
    sampled.sampling.seed = 618;
    std::string s_sampled, s_spec_sampled;
    if (!gen(sampled, s_sampled, err)) {
        std::fprintf(stderr, "sampled run failed: %s\n", err.c_str());
        return 2;
    }
    RunConfig spec_sampled = spec_ngram;
    spec_sampled.sampling = sampled.sampling;
    if (!gen(spec_sampled, s_spec_sampled, err)) {
        std::fprintf(stderr, "sampled ngram speculative run failed: %s\n", err.c_str());
        return 2;
    }
    if (s_sampled == s_s0) {
        std::printf("[FAIL] G13d the sampled reference equals the greedy one: the chain was not applied\n");
        ++fails;
    }
    fails += check("G13d sampled ngram speculation (forced to abstain) == sampled streaming(cache off)", s_sampled,
                   s_spec_sampled);

    // G13e — the chain's verify path with drafting on, against a reference it must match exactly. A
    // chain cut to one candidate (top-k 1) draws the argmax, but through everything a sampled verify
    // does: each draft is checked against a draw, the draw that rejects one is carried as the next
    // token, and a draw is never repeated from the same row. Its drafts are then G13c's, so are its
    // verify batches and their logits, and so is every pick: the output must equal G13c's EXACTLY.
    // The batched-verify caveat does not reach this identity, since both sides run the same batches.
    // An exact logit tie could: argmax takes the lowest id, top-k's partial sort need not, so a tie in
    // a verify row would show here as a difference without the verify path being wrong.
    RunConfig spec_chain_live = spec_live;
    spec_chain_live.sampling = sampled.sampling;
    spec_chain_live.sampling.top_k = 1;
    std::string s_spec_chain_live;
    if (!gen(spec_chain_live, s_spec_chain_live, err)) {
        std::fprintf(stderr, "top-k 1 drafting ngram run failed: %s\n", err.c_str());
        return 2;
    }
    fails +=
        check("G13e drafting ngram under a top-k 1 chain == drafting ngram greedy", s_spec_live, s_spec_chain_live);

    // G13f — and a real draw with drafting on. Acceptance is the model's: a draft must now match a
    // draw, and on a synthetic model at temperature 1 most do not, so unlike G13c no amortisation is
    // required. The machinery must survive, drafting and generating. Whether this host's output still
    // matched the unspeculated draw is printed, not gated (G13c's caveat).
    RunConfig spec_sampled_live = spec_live;
    spec_sampled_live.sampling = sampled.sampling;
    {
        RunResult r = run(spec_sampled_live);
        if (!r || r.generated_text.empty() || r.summary.drafted_steps <= 0) {
            std::printf("[FAIL] G13f sampled drafting ngram must draft and still generate (drafted=%lld tokens=%d)\n",
                        r ? r.summary.drafted_steps : -1, r ? r.summary.n_generated : -1);
            ++fails;
        } else {
            std::printf("[PASS] G13f sampled drafting ngram: %lld steps drafted, %lld of %lld drafts accepted, "
                        "%d tokens in %lld decodes; output %s the unspeculated draw\n",
                        r.summary.drafted_steps, r.summary.mtp_accepted, r.summary.mtp_drafted, r.summary.n_generated,
                        r.summary.mtp_decodes, r.generated_text == s_sampled ? "equals" : "differs from");
        }
    }

    // G14 — route-ahead: it is lossy by construction, so there is no reference output to compare
    // against. Two things can still be asserted, and together they are what a gate is for.
    //
    // First, the passthrough path. Layers before the horizon route normally, so with the horizon set
    // to the full layer count NOTHING can be overridden and the run must be byte-identical to the
    // unmodified stream. That covers the plumbing: the hook is attached, the gate matrices are
    // mirrored, the watchdog runs, and none of it perturbs a routing it declined to replace.
    RunConfig ra_all_passthrough = base(model);
    ra_all_passthrough.moe.enabled = true;
    ra_all_passthrough.moe.cache_mb = 0;
    ra_all_passthrough.moe.io_threads = 4;
    ra_all_passthrough.moe.route_ahead = MoeStreamConfig::route_ahead_max;
    std::string s_ra_pass;
    if (!gen(ra_all_passthrough, s_ra_pass, err)) {
        std::fprintf(stderr, "route-ahead passthrough run failed: %s\n", err.c_str());
        return 2;
    }
    fails += check("G14a route-ahead(horizon past every layer) == streaming (all passthrough)", s_s0, s_ra_pass);

    // Second, the committed path survives and actually commits. A horizon of one on a cached run
    // must override real routings and still produce output: the committed ids are handed to the
    // speculative read path and adopted by the demand load, so a mistake there reads an expert slot
    // the cache never filled. Asserting the override COUNT is what stops an inert policy passing
    // this vacuously, the same trap G10b guards for the prefetch.
    //
    // Run once per gate format (--gate-mirror on and off), because which one a machine takes is
    // timed at load: a host that never picks one would otherwise never exercise it. Both rank the
    // same gate, so both must commit; their outputs are not compared, since a near-tie between two
    // experts may resolve differently at an int8 step and route-ahead is lossy either way.
    for (const GateMirror gm : {GateMirror::On, GateMirror::Off}) {
        const char * gm_name = gm == GateMirror::On ? "int8 gates" : "float gates";
        RunConfig ra_live = base(model);
        ra_live.moe.enabled = true;
        ra_live.moe.cache_mb = 2;
        ra_live.moe.force_cache = true;
        ra_live.moe.io_threads = 4;
        ra_live.moe.route_ahead = 1;
        ra_live.moe.gate_mirror = gm;
        std::string s_ra_live;
        if (!gen(ra_live, s_ra_live, err)) {
            std::fprintf(stderr, "route-ahead(1) run on %s failed: %s\n", gm_name, err.c_str());
            return 2;
        }
        RunResult r = run(ra_live);
        if (r && !s_ra_live.empty() && !adjacent_moe) {
            std::printf("[N/A ] G14b route-ahead(1), %s: no two adjacent MoE blocks, nothing to commit ahead\n",
                        gm_name);
        } else if (!r || s_ra_live.empty() || r.summary.route_ahead_overridden <= 0) {
            std::printf("[FAIL] G14b route-ahead(1), %s, must commit routings and generate (committed=%lld, "
                        "empty=%d)\n",
                        gm_name, r ? r.summary.route_ahead_overridden : -1, (int) s_ra_live.empty());
            ++fails;
        } else {
            std::printf("[PASS] G14b route-ahead(1), %s, committed %lld routings (%lld passed through) and "
                        "generated\n",
                        gm_name, r.summary.route_ahead_overridden, r.summary.route_ahead_passthrough);
        }
    }

    // ── G16: prefill on a device, decode on the CPU ──
    // The reference prefills in the same 4-token ubatches, all on the CPU, so the graphs are the same
    // shapes and the only difference is where the wide ones ran. a) one generate: identical, and some
    // prompt tokens must actually have gone to the device, or the gate passes vacuously (the trap G10b
    // and G14b guard). b) two generates in one session: the weights go back to the host for decode and
    // out again for the next prompt, which is where a stale reused graph would read a device buffer
    // from the CPU. c) perplexity, which compares every position's logits instead of one greedy path.
    {
        const std::string dev = loopback_rpc_device();
        if (dev.empty()) {
            std::printf("[SKIP] G16 prefill device: this build has no RPC backend (GGML_RPC=OFF)\n");
        } else {
            RunConfig pref = base(model);
            pref.moe.enabled = false;
            pref.n_ubatch = 4;
            RunConfig pdev = pref;
            pdev.prefill.device = dev;
            pdev.prefill.min_tokens = 4;

            std::string s_pref;
            if (!gen(pref, s_pref, err)) {
                std::fprintf(stderr, "G16 reference run failed: %s\n", err.c_str());
                return 2;
            }
            RunResult r = run(pdev);
            if (!r) {
                std::fprintf(stderr, "G16 prefill-device run failed: %s\n", r.error.c_str());
                return 2;
            }
            fails += check("G16a prefill on device, decode on CPU == all CPU", s_pref, r.generated_text);
            // Tokens say the weights were moved; nodes say the device computed. Both, or the in-process
            // server (whose buffers the CPU could read directly) would let a silent fallback pass.
            if (r.summary.prefill_device_tokens <= 0 || r.summary.prefill_device_nodes <= 0) {
                std::printf("[FAIL] G16a the device did not prefill (%d of %d tokens, %lld nodes)\n",
                            r.summary.prefill_device_tokens, r.summary.n_prompt, r.summary.prefill_device_nodes);
                ++fails;
            } else {
                std::printf("[PASS] G16a the device prefilled %d of %d prompt tokens (%lld nodes)\n",
                            r.summary.prefill_device_tokens, r.summary.n_prompt, r.summary.prefill_device_nodes);
            }

            std::string open_err;
            std::unique_ptr<Session> s = Session::open(session_config_from(pdev), open_err);
            if (!s) {
                std::fprintf(stderr, "G16 session open failed: %s\n", open_err.c_str());
                return 2;
            }
            GenerateRequest req;
            req.prompt = pdev.prompt;
            req.n_predict = pdev.n_predict;
            req.clear_kv = true;
            RunResult g1 = s->generate(req);
            RunResult g2 = s->generate(req);
            if (!g1 || !g2) {
                std::fprintf(stderr, "G16 session generate failed: %s\n", (!g1 ? g1.error : g2.error).c_str());
                return 2;
            }
            fails += check("G16b session generate #1 (device prefill) == all CPU", s_pref, g1.generated_text);
            fails += check("G16b session generate #2 (device prefill again) == all CPU", s_pref, g2.generated_text);

            PplRequest pr;
            pr.text = k_ppl_text;
            pr.skip = 2;
            std::unique_ptr<Session> sc = Session::open(session_config_from(pref), open_err);
            if (!sc) {
                std::fprintf(stderr, "G16 reference session open failed: %s\n", open_err.c_str());
                return 2;
            }
            PplResult p_cpu = sc->perplexity(pr);
            PplResult p_dev = s->perplexity(pr);
            if (!p_cpu.ok || !p_dev.ok) {
                std::fprintf(stderr, "G16 perplexity failed: %s\n", (!p_cpu.ok ? p_cpu.error : p_dev.error).c_str());
                return 2;
            }
            char a[64], b[64];
            std::snprintf(a, sizeof(a), "%.17g/%d", p_cpu.nll, p_cpu.n_top1);
            std::snprintf(b, sizeof(b), "%.17g/%d", p_dev.nll, p_dev.n_top1);
            fails += check("G16c perplexity with device prefill == all CPU (nll/top1, bit for bit)", a, b);

            // G16d: speculation beside the prefill device. The verify batches are host graphs narrower
            // than any piece the device is handed (validate() holds the two apart), so the run is the
            // CPU one, and the n-gram source drafts from a prompt that repeats itself.
            {
                RunConfig ref = pref;
                ref.n_ubatch = 8;
                ref.prompt = "one two three four five six seven eight one two three four five six seven eight one "
                             "two three four five six seven eight one two three four";
                RunConfig dspec = ref;
                dspec.prefill.device = dev;
                dspec.prefill.min_tokens = 8;
                dspec.spec.source = DraftSource::ngram;
                dspec.spec.draft_max = 3;
                std::string s_ref;
                if (!gen(ref, s_ref, err)) {
                    std::fprintf(stderr, "G16d reference run failed: %s\n", err.c_str());
                    return 2;
                }
                const RunResult rd = run(dspec);
                if (!rd) {
                    std::printf("[FAIL] G16d prefill device with speculation failed: %s\n", rd.error.c_str());
                    ++fails;
                } else {
                    fails += check("G16d prefill on device, n-gram speculation on the CPU == all CPU", s_ref,
                                   rd.generated_text);
                    if (rd.summary.prefill_device_tokens <= 0) {
                        std::printf("[FAIL] G16d the device prefilled nothing\n");
                        ++fails;
                    }
                    RunConfig wide = dspec;
                    wide.spec.draft_max = 7;
                    if (validate(wide).ok) {
                        std::printf("[FAIL] G16d a verify as wide as the device's narrowest piece was accepted\n");
                        ++fails;
                    } else {
                        std::printf("[PASS] G16d a verify as wide as the device's narrowest piece is refused\n");
                    }
                }
            }

            // G29d: G29 with the prefill device. The model state lives in the device's buffer from
            // load on, and neither the reservation decode at load nor the drop of the other
            // conversation zeroes it: the new chat, prefilled on the device, reads its stale bytes as
            // the CPU does and must answer as the fresh session (G16b's first generate). The device
            // must have prefilled it, or the gate would only repeat G29a. The control is G29c's.
            {
                std::string s_nc_dev, s_cont_dev;
                int nc_dev_tokens = 0;
                if (!session_after_other(pdev, k_other_conversation, /*new_chat=*/true, s_nc_dev, err,
                                         &nc_dev_tokens) ||
                    !session_after_other(pdev, k_other_conversation, /*new_chat=*/false, s_cont_dev, err)) {
                    std::fprintf(stderr, "G29d session run failed: %s\n", err.c_str());
                    return 2;
                }
                fails += check("G29d prefill device: new chat after another conversation == fresh", g1.generated_text,
                               s_nc_dev);
                if (nc_dev_tokens <= 0) {
                    std::printf("[FAIL] G29d the device did not prefill the new chat\n");
                    ++fails;
                }
                if (s_cont_dev == g1.generated_text) {
                    std::printf("[N/A]  G29d control: this model's greedy output ignores earlier context, so a "
                                "leak would not show here; the runs where the control passes cover it\n");
                } else {
                    std::printf("[PASS] G29d control: continuing the other conversation changes the output\n");
                }
                std::string p_fresh_dev, p_after_dev;
                if (!ppl_after_other(pdev, "", p_fresh_dev, err) ||
                    !ppl_after_other(pdev, k_other_conversation, p_after_dev, err)) {
                    std::fprintf(stderr, "G29e prefill-device perplexity run failed: %s\n", err.c_str());
                    return 2;
                }
                fails += check("G29e prefill device: perplexity after another conversation == fresh (nll/top1, bit "
                               "for bit)",
                               p_fresh_dev, p_after_dev);
            }

            // ── G17: streamed experts through the device arena ──
            // The model streams; the device prefill gets its experts from two slots refilled layer by
            // layer while decode keeps the streamer's cache. Same reference, same pieces. Variants: no
            // cache, a small evicting cache (decode must not see a trace of the arena), and one loader
            // (every layer waits at its barrier, the ordering the slots rely on at its tightest). Each
            // must also show that the arena read experts and the device computed.
            struct Variant {
                const char * name;
                int cache_mb;
                int loaders; // the arena's loader threads (--prefill-loaders), not the decode lanes
                int delay_us;
                bool routed = false;    // read only routed experts (PrefillDeviceConfig::routed)
                bool sabotage = false;  // routed, with the routing-node reads skipped: must be caught
                int slots = 2;          // expert slots on the device (PrefillDeviceConfig::slots)
                bool on_demand = false; // slots built per prefill, their memory the cache's otherwise
            };
            const Variant variants[] = {
                {"G17a arena, cache off, 4 loaders", 0, 4, 0},
                {"G17b arena, small forced cache, 4 loaders", 2, 4, 0},
                // Loads slowed until the graph always reaches a layer first: only the barrier orders them.
                {"G17c arena, cache off, 1 slowed loader", 0, 1, 20000},
                // Routed: every layer after the first graph is read from a prediction plus what the
                // routing adds. The fallback to whole layers is disabled so the tiny model exercises it.
                {"G17f arena routed, 4 loaders", 0, 4, 0, true},
                {"G17f arena routed, 1 slowed loader", 0, 1, 20000, true},
                {"G17g arena routed with its routing-node reads sabotaged", 0, 4, 0, true, true},
                // One slot: every layer goes into the slot the previous one just left, so nothing is
                // read ahead and the barrier is all that stands between a layer and stale experts.
                {"G17h arena, one slot, 4 loaders", 0, 4, 0, false, false, 1},
                {"G17h arena, one slot, 1 slowed loader", 0, 1, 20000, false, false, 1},
                {"G17h arena routed, one slot, 4 loaders", 0, 4, 0, true, false, 1},
                {"G17h arena routed, one slot, sabotaged", 0, 4, 0, true, true, 1},
                // Slots on demand: built before each prefill and given back after it, with the cache
                // yielding to them. Every graph of the generate and of the perplexity pass rebuilds them.
                {"G17i arena, slots on demand, cache off", 0, 4, 0, false, false, 2, true},
                {"G17i arena, slots on demand, small forced cache", 2, 4, 0, false, false, 2, true},
                {"G17i arena routed, one slot on demand, small forced cache", 2, 4, 0, true, false, 1, true},
                {"G17i arena routed, slots on demand, sabotaged", 0, 4, 0, true, true, 2, true},
            };
            // Greedy text alone is a weak witness here: on the tiny model a slot holding the wrong
            // layer's experts can still produce the same few tokens (measured, with the barrier
            // sabotaged). So each variant is also scored for perplexity, bit for bit, and must read the
            // same bytes as the first: a graph that outran its loads reads less, since the drained
            // queue is dropped.
            double arena_mib_ref = -1.0;
            // A model whose graph runs a block more than once comes back to experts the slots held
            // earlier. Two slots still hold them where the loop is as long as the slots are many, and
            // one slot never does: it reads a block again at every return, so there it must read MORE
            // than the reference, and a count equal to it would mean a return computed on what the
            // slot held.
            const ModelProfile arena_mp = probe_model(model.c_str(), probe_engine_layers(model.c_str()));
            const bool revisits = arena_mp.n_layer > arena_mp.n_block;
            for (const Variant & v : variants) {
                RunConfig c = pdev;
                c.moe.enabled = true;
                c.moe.cache_mb = v.cache_mb;
                c.moe.force_cache = v.cache_mb > 0;
                c.prefill.load_threads = v.loaders;
                c.prefill.test_load_delay_us = v.delay_us;
                c.prefill.routed = v.routed;
                c.prefill.routed_full_frac = 1.0f;
                c.prefill.test_routed_skip_demand = v.sabotage;
                c.prefill.slots = v.slots;
                c.prefill.slots_on_demand = v.on_demand;
                std::unique_ptr<Session> vs = Session::open(session_config_from(c), open_err);
                if (!vs && v.sabotage) {
                    // The load's own comparison with the host refused the device: caught, and sooner.
                    std::printf("[PASS] %s: caught at the load (%s)\n", v.name, open_err.c_str());
                    continue;
                }
                if (!vs) {
                    std::fprintf(stderr, "%s open failed: %s\n", v.name, open_err.c_str());
                    return 2;
                }
                RunResult rr = vs->generate(req);
                if (!rr) {
                    std::fprintf(stderr, "%s failed: %s\n", v.name, rr.error.c_str());
                    return 2;
                }
                if (v.sabotage) {
                    // Only the perplexity pass is a reliable witness (see above); it runs after the
                    // generate, so its graphs are all predicted ones.
                    PplResult pv = vs->perplexity(pr);
                    char cv[64];
                    std::snprintf(cv, sizeof(cv), "%.17g/%d", pv.nll, pv.n_top1);
                    if (pv.ok && std::string(cv) == a) {
                        std::printf("[FAIL] %s: the result did not change (%s); the routed gate proves nothing\n",
                                    v.name, cv);
                        ++fails;
                    } else {
                        std::printf("[PASS] %s: caught (%s vs %s)\n", v.name, pv.ok ? cv : "failed", a);
                    }
                    continue;
                }
                fails += check(v.name, s_pref, rr.generated_text);
                // What the arena filled its slots with, from flash or copied from the expert cache
                // (PrefillDeviceConfig::from_cache): the same bytes whichever way they came.
                const double cached = rr.summary.prefill_device_cache_mib;
                const double mib = rr.summary.prefill_device_read_mib + cached;
                if (arena_mib_ref < 0.0) arena_mib_ref = mib;
                const bool again = revisits && v.slots == 1;
                const bool mib_ok = v.routed ? (mib > 0.0 && mib < arena_mib_ref)
                                    : again  ? mib > arena_mib_ref
                                             : mib == arena_mib_ref;
                if (mib <= 0.0 || !mib_ok || rr.summary.prefill_device_nodes <= 0) {
                    std::printf("[FAIL] %s: the arena read %.3f MiB (expected %.3f), the device computed %lld nodes\n",
                                v.name, mib, arena_mib_ref, rr.summary.prefill_device_nodes);
                    ++fails;
                } else {
                    std::printf("[PASS] %s: the arena filled %.3f MiB (%.3f from the cache), the device computed "
                                "%lld nodes\n",
                                v.name, mib, cached, rr.summary.prefill_device_nodes);
                }
                // With a cache held through the prefill, some of what the arena needs is resident (the
                // load's confirmation pass filled it), so the cache path must have run: a copy that
                // never happened would leave the identity above proving nothing about it. Slots on
                // demand take their memory from the cache first, so there it may hold nothing.
                if (v.cache_mb > 0 && !v.on_demand) {
                    if (cached <= 0.0) {
                        std::printf("[FAIL] %s: the arena copied nothing from the expert cache\n", v.name);
                        ++fails;
                    } else {
                        std::printf("[PASS] %s: the arena copied %.3f MiB from the expert cache\n", v.name, cached);
                    }
                }
                PplResult pv = vs->perplexity(pr);
                if (!pv.ok) {
                    std::fprintf(stderr, "%s perplexity failed: %s\n", v.name, pv.error.c_str());
                    return 2;
                }
                char cv[64];
                std::snprintf(cv, sizeof(cv), "%.17g/%d", pv.nll, pv.n_top1);
                fails += check((std::string(v.name) + ": perplexity bit for bit").c_str(), a, cv);
            }

            // Two generates and a perplexity pass through one streamed session: the arena refills per
            // graph and the streamer's cache carries on underneath it.
            RunConfig cs = pdev;
            cs.moe.enabled = true;
            cs.moe.cache_mb = 2;
            cs.moe.force_cache = true;
            cs.moe.io_threads = 4;
            std::unique_ptr<Session> ss = Session::open(session_config_from(cs), open_err);
            if (!ss) {
                std::fprintf(stderr, "G17 session open failed: %s\n", open_err.c_str());
                return 2;
            }
            RunResult h1 = ss->generate(req);
            RunResult h2 = ss->generate(req);
            if (!h1 || !h2) {
                std::fprintf(stderr, "G17 session generate failed: %s\n", (!h1 ? h1.error : h2.error).c_str());
                return 2;
            }
            fails += check("G17d streamed session generate #1 == all CPU", s_pref, h1.generated_text);
            fails += check("G17d streamed session generate #2 == all CPU", s_pref, h2.generated_text);
            PplResult p_arena = ss->perplexity(pr);
            if (!p_arena.ok) {
                std::fprintf(stderr, "G17 perplexity failed: %s\n", p_arena.error.c_str());
                return 2;
            }
            char c3[64];
            std::snprintf(c3, sizeof(c3), "%.17g/%d", p_arena.nll, p_arena.n_top1);
            fails += check("G17e perplexity through the arena == all CPU (nll/top1, bit for bit)", a, c3);
        }
    }

    // G18 — decide(): a choice read from one prefill, with the prefix state kept between calls.
    //
    // a) the kept state is the computed state: a call that restores its prefix scores exactly what
    //    a fresh session computing the same prompt scores (same split, so the same prefill pieces).
    //    The restore count is asserted too, or a cache that never hit would pass vacuously.
    // b) when the next prefix extends the kept one (an agent's history growing), the state stored
    //    after the partial restore answers, restored, exactly as it did when computed.
    // c) decide and perplexity read the same distribution: with the prefix state off (one whole
    //    prefill) the choices score exactly as PplRequest::choices scores them after the same text.
    // d) streamed == resident, cold and warm, with and without an evicting cache.
    {
        const std::string prefix = "Pick the next step. Task: open the settings. History: none. ";
        const std::string grown_prefix = prefix + "Step 1: tapped B. ";
        auto decide_req = [](const std::string & p, const std::string & s, bool reuse) {
            DecideRequest q;
            q.prefix = p;
            q.suffix = s;
            q.choices = {"A", "B", "C"};
            q.reuse_prefix = reuse;
            return q;
        };
        const DecideRequest q1 = decide_req(prefix, "Screen: A) Wi-Fi B) Battery C) Display. Answer:", true);
        const DecideRequest q2 = decide_req(prefix, "Screen: A) Sound B) Storage C) About. Answer:", true);
        const DecideRequest q3 = decide_req(grown_prefix, "Screen: A) Back B) Home C) Search. Answer:", true);

        // Open a session on `c` and run `qs` in order. False (with err) if any call fails.
        auto decide_seq = [&](const RunConfig & c, const std::vector<DecideRequest> & qs,
                              std::vector<DecideResult> & out, int n_batch = 0) {
            SessionConfig sc = session_config_from(c);
            if (n_batch > 0) sc.n_batch = n_batch;
            sc.decide.enabled = true;
            sc.decide.prefix_cache = PrefixCacheMode::On;
            std::unique_ptr<Session> s = Session::open(sc, err);
            if (!s) return false;
            out.clear();
            for (const DecideRequest & q : qs) {
                out.push_back(s->decide(q));
                if (!out.back().ok) {
                    err = out.back().error;
                    return false;
                }
            }
            return true;
        };
        auto logps = [](const DecideResult & r) {
            std::string s;
            char buf[64];
            for (double v : r.choice_logp) {
                std::snprintf(buf, sizeof buf, "%a ", v); // hex float: exact, so equal strings mean equal bits
                s += buf;
            }
            return s;
        };

        std::vector<DecideResult> warm, cold2, grown;
        if (!decide_seq(stream0, {q1, q2}, warm) || !decide_seq(stream0, {q2}, cold2) ||
            !decide_seq(stream0, {q1, q3, q3}, grown)) {
            std::fprintf(stderr, "decide run failed: %s\n", err.c_str());
            return 2;
        }
        if (warm[1].n_reused <= 0) {
            std::printf("[FAIL] G18a decide must restore its prefix (reused %d tokens)\n", warm[1].n_reused);
            ++fails;
        }
        fails += check("G18a decide(prefix restored) == decide(fresh session)", logps(cold2[0]), logps(warm[1]));
        // The grown prefix is compared with itself, not with a fresh session: a fresh session prefills
        // [0, grown) in one piece where the growing one prefilled [0, prefix) and then the growth, and
        // llama.cpp does not round the same across different piece boundaries (the last bit of the
        // log-probs moves, as it does for any change of prefill chunking). What must hold exactly is
        // that the state stored after a partial restore is the state that answered.
        if (grown[1].n_reused <= 0 || grown[2].n_reused <= grown[1].n_reused) {
            std::printf("[FAIL] G18b decide must restore the old prefix, then the grown one (reused %d, then %d)\n",
                        grown[1].n_reused, grown[2].n_reused);
            ++fails;
        }
        fails += check("G18b decide(grown prefix restored) == decide(grown prefix as computed)", logps(grown[1]),
                       logps(grown[2]));

        // A perplexity pass wants every row's logits, so it is fed in pieces no wider than the rows a
        // context reserves (PrefillDeviceConfig::max_outputs), and this text is wider than that. Both
        // sides are opened at that batch so they compute the same pieces: across different piece
        // boundaries llama.cpp rounds differently (see G18b), and that is not what (c) is about.
        const int g18c_batch = PrefillDeviceConfig::max_outputs;
        std::vector<DecideResult> whole;
        DecideRequest q_whole = q1;
        q_whole.reuse_prefix = false;
        if (!decide_seq(stream0, {q_whole}, whole, g18c_batch)) {
            std::fprintf(stderr, "decide(whole) run failed: %s\n", err.c_str());
            return 2;
        }
        {
            SessionConfig sc = session_config_from(stream0);
            sc.n_batch = g18c_batch;
            std::unique_ptr<Session> s = Session::open(sc, err);
            if (!s) {
                std::fprintf(stderr, "perplexity session failed: %s\n", err.c_str());
                return 2;
            }
            PplRequest pq;
            pq.text = q1.prefix + q1.suffix;
            pq.choices = q1.choices;
            PplResult pr = s->perplexity(pq);
            if (!pr.ok) {
                std::fprintf(stderr, "perplexity run failed: %s\n", pr.error.c_str());
                return 2;
            }
            // The choices go through a wide prefill here and one row at a time there (G18 c): the
            // same distribution, to within the kernels' batch-shape rounding. The logits are 32-bit
            // floats, so that rounding is bounded by one float's: two models here agree bit for bit,
            // and the two that do not are 4e-12 and 8e-9 apart, the wider on a graph that runs
            // blocks more than once. A wrong row or a stale state is orders of magnitude outside it.
            fails += check_close("G18c decide(whole prefill) == perplexity(choices)", pr.choice_logp,
                                 whole[0].choice_logp, (double) std::numeric_limits<float>::epsilon());

            // f) off by default: the same session (decide not enabled) refuses, without harm.
            const DecideResult off = s->decide(q1);
            const RunResult after = s->generate(GenerateRequest{stream0.prompt, stream0.n_predict});
            if (off.ok || off.fatal || !after) {
                std::printf("[FAIL] G18f decide off must refuse, not fatally (ok=%d fatal=%d, generate after: %s)\n",
                            (int) off.ok, (int) off.fatal, after ? "ok" : after.error.c_str());
                ++fails;
            } else {
                fails +=
                    check("G18f decide off: refused, and generate after it == generate", s_s0, after.generated_text);
            }
        }

        std::vector<DecideResult> res_seq, cached_seq;
        if (!decide_seq(resident, {q1, q2, q3}, res_seq) || !decide_seq(streamc, {q1, q2, q3}, cached_seq)) {
            std::fprintf(stderr, "decide run failed: %s\n", err.c_str());
            return 2;
        }
        std::vector<DecideResult> s0_seq;
        if (!decide_seq(stream0, {q1, q2, q3}, s0_seq)) {
            std::fprintf(stderr, "decide run failed: %s\n", err.c_str());
            return 2;
        }
        std::string a, b, c;
        for (size_t i = 0; i < res_seq.size(); ++i) {
            a += logps(res_seq[i]) + "| ";
            b += logps(s0_seq[i]) + "| ";
            c += logps(cached_seq[i]) + "| ";
        }
        fails += check("G18d decide: resident == streaming(cache off)", a, b);
        fails += check("G18d decide: resident == streaming(LRU cache)", a, c);

        // e) decide leaves nothing behind: after a decision and a refused one, a generate() that asks
        //    to CONTINUE the conversation (clear_kv=false) must still start from an empty sequence.
        {
            SessionConfig sc = session_config_from(stream0);
            sc.decide.enabled = true;
            std::unique_ptr<Session> s = Session::open(sc, err);
            if (!s) {
                std::fprintf(stderr, "decide+generate session failed: %s\n", err.c_str());
                return 2;
            }
            DecideRequest refused = q1;
            refused.choices = {"Yes", "Yeah"};
            const DecideResult d_ok = s->decide(q1);
            const DecideResult d_refused = s->decide(refused);
            GenerateRequest g;
            g.prompt = stream0.prompt;
            g.n_predict = stream0.n_predict;
            g.clear_kv = false;
            const RunResult gr = s->generate(g);
            if (!d_ok.ok || d_refused.ok || d_refused.fatal || !gr) {
                std::printf("[FAIL] G18e decide then generate (decide ok=%d, refused ok=%d fatal=%d, generate: %s)\n",
                            (int) d_ok.ok, (int) d_refused.ok, (int) d_refused.fatal, gr ? "ok" : gr.error.c_str());
                ++fails;
            } else {
                fails += check("G18e generate after decide == generate", s_s0, gr.generated_text);
            }
        }

        // g) decide with a prefill device (G16's loopback device and 4-token pieces), prefix cache on
        //    auto as the app runs it: auto keeps no state with a device (llama.cpp would save it from
        //    where the model state was before the move), so nothing may be restored, and three
        //    decisions and a generate() after them must equal the same session all on the CPU with
        //    the cache off. The generate fails if a decision left the weights on the device or the
        //    moved state uncleared. Some decision tokens must have gone to the device, or the gate
        //    passes vacuously.
        {
            const std::string dev = loopback_rpc_device();
            if (dev.empty()) {
                std::printf("[SKIP] G18g decide on a prefill device: this build has no RPC backend (GGML_RPC=OFF)\n");
            } else {
                RunConfig pref = base(model);
                pref.moe.enabled = false;
                pref.n_ubatch = 4;
                RunConfig pdev = pref;
                pdev.prefill.device = dev;
                pdev.prefill.min_tokens = 4;
                auto decide_then_generate = [&](const RunConfig & c, PrefixCacheMode mode, std::string & out,
                                                int & dev_tokens, int & reused) {
                    SessionConfig sc = session_config_from(c);
                    sc.decide.enabled = true;
                    sc.decide.prefix_cache = mode;
                    std::unique_ptr<Session> s = Session::open(sc, err);
                    if (!s) return false;
                    out.clear();
                    dev_tokens = 0;
                    reused = 0;
                    for (const DecideRequest & q : {q1, q2, q3}) {
                        const DecideResult d = s->decide(q);
                        if (!d.ok) {
                            err = d.error;
                            return false;
                        }
                        dev_tokens += d.prefill.device_tokens;
                        reused += d.n_reused;
                        out += logps(d) + "| ";
                    }
                    GenerateRequest g;
                    g.prompt = c.prompt;
                    g.n_predict = c.n_predict;
                    g.clear_kv = false;
                    const RunResult gr = s->generate(g);
                    if (!gr) {
                        err = gr.error;
                        return false;
                    }
                    out += gr.generated_text;
                    return true;
                };
                std::string on_cpu, on_dev;
                int cpu_dev_tokens = 0, cpu_reused = 0, dev_tokens = 0, dev_reused = 0;
                if (!decide_then_generate(pref, PrefixCacheMode::Off, on_cpu, cpu_dev_tokens, cpu_reused) ||
                    !decide_then_generate(pdev, PrefixCacheMode::Auto, on_dev, dev_tokens, dev_reused)) {
                    std::fprintf(stderr, "G18g decide run failed: %s\n", err.c_str());
                    return 2;
                }
                if (dev_tokens <= 0 || dev_reused != 0) {
                    std::printf("[FAIL] G18g device decisions: %d tokens on the device (want > 0), %d restored "
                                "(want 0)\n",
                                dev_tokens, dev_reused);
                    ++fails;
                }
                fails += check("G18g decide + generate on a prefill device == all CPU", on_cpu, on_dev);
            }
        }
    }

    // G19: n_predict is a ceiling, cut to the room the context leaves (#138). A budget far past
    // n_ctx must answer, not refuse, and produce exactly what a request for that room produces;
    // only a prompt that fills the context is refused, and the session stays usable after it.
    {
        SessionConfig sc;
        sc.model_path = model;
        sc.n_threads = stream0.n_threads;
        sc.n_ctx = 64;
        sc.n_batch = sc.n_ctx;
        sc.moe = stream0.moe;
        std::string err;
        std::unique_ptr<Session> s = Session::open(sc, err);
        if (!s) {
            std::fprintf(stderr, "G19 session open failed: %s\n", err.c_str());
            return 2;
        }
        const RunResult big = s->generate(GenerateRequest{stream0.prompt, 1 << 20});
        const int room = big ? big.summary.n_predict : 0;
        const RunResult exact = s->generate(GenerateRequest{stream0.prompt, room});
        if (!big || !exact || room < 1 || room >= sc.n_ctx || big.summary.n_generated > room) {
            std::printf("[FAIL] G19 a budget past n_ctx must be cut to the room (ok=%d room=%d generated=%d: %s)\n",
                        (int) (bool) big, room, big.summary.n_generated, big ? "" : big.error.c_str());
            ++fails;
        } else {
            fails += check("G19 budget past n_ctx == budget of the room", exact.generated_text, big.generated_text);
        }
        const RunResult uncapped = s->generate(GenerateRequest{stream0.prompt, 0});
        if (!uncapped || uncapped.summary.n_predict != room) {
            std::printf("[FAIL] G19 no ceiling must be the room (ok=%d budget=%d room=%d)\n", (int) (bool) uncapped,
                        uncapped.summary.n_predict, room);
            ++fails;
        } else {
            fails += check("G19 no ceiling == budget of the room", exact.generated_text, uncapped.generated_text);
        }
        std::string long_prompt;
        for (int i = 0; i < 64; ++i)
            long_prompt += "streaming test words ";
        const RunResult full = s->generate(GenerateRequest{long_prompt, 8});
        const RunResult again = s->generate(GenerateRequest{stream0.prompt, room});
        if (full || full.error_kind != RunError::ContextFull || !run_error_recoverable(full.error_kind) || !again) {
            std::printf("[FAIL] G19 a prompt that fills n_ctx must be refused, recoverably (ok=%d: %s)\n",
                        (int) (bool) full, full.error.c_str());
            ++fails;
        } else {
            fails += check("G19 refused prompt leaves the session usable", exact.generated_text, again.generated_text);
        }
    }

    // ── G20: routing on a device with memory of its own, experts streamed from the host (#321) ──
    // G25h — the device cache on a device whose memory the host writes in place (unified memory: its
    // backend exports "ggml_backend_buffer_get_host_base", a capability, never a device's name), the one
    // path the RPC gate device cannot take: misses read from the file into the slots on fill lanes, the
    // next layer read ahead in the background. Every background fill first sets its slot to ones and is
    // held back (device_cache_fill_delay_us), so a lookup that reads a slot before its fill lands
    // computes garbage; each run must give the bytes of the same cache filled by copies (copied_ref).
    // a) the cache filled in place and read ahead, c) the same lent to a wide prompt.
    {
        // The runs go in a process of their own: on the CI runner's virtual GPU llama.cpp's own path for a
        // model held on the device aborted after the gates before it had run there (GGML_ASSERT(buf_dst)),
        // and passed in a fresh process. A process that ends without a verdict leaves nothing to hold the
        // cache to: that is a skip, said as one; a comparison that fails is a failure.
        const std::string dev_name = host_writable_device();
        if (dev_name.empty()) {
            std::printf("[SKIP] G25h device cache filled in place: no device whose buffers the host writes in place\n");
        } else {
            std::string cmd = "\"" + std::string(argv[0]) + "\" \"" + model + "\" --g25h-on \"" + dev_name + "\"";
#if defined(_WIN32)
            cmd = "\"" + cmd + "\""; // cmd.exe strips the outer quotes
            const int st = std::system(cmd.c_str());
            const bool ended = st >= 0 && st < 128;
            const int code = st;
#else
            const int st = std::system(cmd.c_str());
            const bool ended = st != -1 && WIFEXITED(st);
            const int code = ended ? WEXITSTATUS(st) : -1;
#endif
            if (!ended || code > 100)
                std::printf("[SKIP] G25h device cache filled in place: the runs on %s ended without a verdict here\n",
                            dev_name.c_str());
            else
                fails += code;
        }
    }

    // The placement llama.cpp's capacity fitter writes when a MoE model does not fit: every layer's
    // dense part on the device, the routed experts overridden back to the host, where the streamer
    // serves them. The router's top-k then runs on the device, in a buffer that is not host memory,
    // and the hook must read its ids through a copy (#335). The reference has the same placement with
    // the experts resident, so streaming is the only difference. a) serial, b) under --overlap.
    // The loopback RPC device is one every host has; its buffers report as not host, so this is the
    // path a discrete GPU takes.
    {
        const std::string dev = loopback_rpc_device();
        if (dev.empty()) {
            std::printf("[SKIP] G20 routing on a device: this build has no RPC backend (GGML_RPC=OFF)\n");
        } else {
            RunConfig placed = base(model);
            placed.moe.enabled = false;
            // Every block on the device, as the split states it: the two must name one placement.
            placed.n_gpu_layers = read_gguf_model_info(model.c_str()).n_block;
            placed.device_split = {{dev, placed.n_gpu_layers}};
            placed.buft_overrides = {"\\.ffn_(up|down|gate|gate_up)_(ch|)exps"};

            RunConfig placed_s = placed;
            placed_s.moe = stream0.moe;

            std::string s_placed;
            if (!gen(placed, s_placed, err)) {
                std::fprintf(stderr, "G20 reference run failed: %s\n", err.c_str());
                return 2;
            }
            const RunResult r_s = run(placed_s);
            if (!r_s) {
                std::fprintf(stderr, "G20 run failed: %s\n", r_s.error.c_str());
                return 2;
            }
            fails += check("G20a device routing, streamed experts == device routing, resident experts", s_placed,
                           r_s.generated_text);
            // Identity alone would pass if the overrides had left no expert to stream.
            const double read_mib = r_s.summary.moe_read_mib + r_s.summary.prefill_read_mib;
            if (read_mib <= 0.0) {
                std::printf("[FAIL] G20a no expert was streamed: the placement left nothing on the host\n");
                ++fails;
            } else {
                std::printf("[PASS] G20a the experts streamed from the host (%.3f MiB read)\n", read_mib);
            }
            // G25 — the device tier: the same placement with llama.cpp's device-side expert cache in
            // front of the host's experts, so every routed expert is computed on the device from a
            // slot the cache filled. a) the experts resident on the host, b) streamed to it. Both
            // must give the resident placement's bytes: a slot is the expert's own bytes, computed by
            // the device's own kernel.
            {
                RunConfig cached = placed;
                cached.moe.device_cache_mb = 4;
                cached.moe.device_cache_headroom_mb = k_gate_cache_headroom_mb;
                RunConfig cached_s = placed_s;
                cached_s.moe.device_cache_mb = 4;
                cached_s.moe.device_cache_headroom_mb = k_gate_cache_headroom_mb;
                std::string s_cached, s_cached_s;
                if (!gen(cached, s_cached, err) || !gen(cached_s, s_cached_s, err)) {
                    std::printf("[FAIL] G25 a device cache run failed: %s\n", err.c_str());
                    ++fails;
                } else {
                    fails += check("G25a device cache over resident experts == resident experts", s_placed, s_cached);
                    fails += check("G25b device cache over streamed experts == resident experts", s_placed, s_cached_s);
                    // w) warmed at load with more experts than it holds: the slots the warm uploads are the
                    // experts' own bytes, and the misses after it are filled as before.
                    {
                        RunConfig warm = cached;
                        warm.moe.device_cache_warm = true;
                        warm.moe.device_cache_warm_experts = every_expert(model);
                        std::string s_warm;
                        bool warmed = false;
                        if (!gen_warm(warm, s_warm, warmed, err)) {
                            std::printf("[FAIL] G25w a warmed device cache run failed: %s\n", err.c_str());
                            ++fails;
                        } else {
                            fails += check("G25w device cache warmed at load == resident experts", s_placed, s_warm);
                            if (!warmed) {
                                std::printf("[FAIL] G25w the warm filled no slot\n");
                                ++fails;
                            }
                        }
                    }
                    // s) staged: the loopback device's buffers are not the host's to write in place, so with fill
                    // lanes each miss is read from the file into host staging and uploaded from there (#877),
                    // warmed at load the same way. The slot must hold the bytes the mapping's upload gave it.
                    {
                        RunConfig staged = cached_s;
                        staged.moe.device_cache_fill_lanes = 2;
                        RunConfig staged_warm = staged;
                        staged_warm.moe.device_cache_warm = true;
                        staged_warm.moe.device_cache_warm_experts = every_expert(model);
                        std::string s_staged, s_staged_warm;
                        bool warmed = false;
                        if (!gen(staged, s_staged, err) || !gen_warm(staged_warm, s_staged_warm, warmed, err)) {
                            std::printf("[FAIL] G25s a staged device cache run failed: %s\n", err.c_str());
                            ++fails;
                        } else {
                            fails += check("G25s device cache filled through staging == resident experts", s_placed,
                                           s_staged);
                            fails += check("G25s device cache warmed through staging == resident experts", s_placed,
                                           s_staged_warm);
                            if (!warmed) {
                                std::printf("[FAIL] G25s the staged warm filled no slot\n");
                                ++fails;
                            }
                        }
                    }
                    // d) part of the misses computed on the host from the resident copy instead of
                    // uploaded: llama.cpp builds the layer's experts on both and adds the halves, each
                    // weighted only for the experts it computed. The 4 MiB cache is full within the
                    // first tokens, which is where the share starts to apply.
                    RunConfig cached_cpu = cached;
                    cached_cpu.moe.device_cache_cpu_share = 0.5f;
                    std::string s_cached_cpu;
                    if (!gen(cached_cpu, s_cached_cpu, err)) {
                        std::printf("[FAIL] G25d a device cache run with a host share failed: %s\n", err.c_str());
                        ++fails;
                    } else {
                        fails += check("G25d device cache, half the misses on the host == resident experts", s_placed,
                                       s_cached_cpu);
                    }
                    // c) with speculation: a verify batch is a few positions wide, served by the same
                    // slots, and greedy drafting accepts only what the target would have produced.
                    RunConfig cached_spec = cached_s;
                    cached_spec.spec.source = DraftSource::ngram;
                    std::string s_cached_spec;
                    if (!gen(cached_spec, s_cached_spec, err)) {
                        std::printf("[FAIL] G25c a device cache run with speculation failed: %s\n", err.c_str());
                        ++fails;
                    } else {
                        fails += check("G25c device cache, streamed, n-gram speculation == resident experts", s_placed,
                                       s_cached_spec);
                    }
                    // f) the next layer's experts read ahead, for the verify batches of a draft too: a read-ahead
                    // only fills slots earlier, so the answer stays the resident placement's.
                    RunConfig cached_ra = cached_spec;
                    cached_ra.moe.device_cache_read_ahead = 2;
                    std::string s_cached_ra;
                    if (!gen(cached_ra, s_cached_ra, err)) {
                        std::printf("[FAIL] G25f a device cache run with read-ahead failed: %s\n", err.c_str());
                        ++fails;
                    } else {
                        fails += check("G25f device cache, read-ahead, n-gram speculation == resident experts",
                                       s_placed, s_cached_ra);
                    }
                    // g) the cache lent to a prompt's wide passes: a prompt wider than the small batches the cache
                    // serves empties it before its pass and the decode refills it. Against the resident placement
                    // with the same prompt in passes as wide.
                    {
                        std::string wide_prompt;
                        for (int i = 0; i < 2; ++i)
                            wide_prompt += "the streamed experts fill the slots again ";
                        RunConfig ref_w = placed;
                        ref_w.prompt = wide_prompt;
                        ref_w.n_ubatch = 128;
                        RunConfig lent = cached_s;
                        lent.prompt = wide_prompt;
                        lent.n_ubatch = 128;
                        lent.moe.device_cache_lend = true;
                        std::string s_ref_w, s_lent;
                        if (!gen(ref_w, s_ref_w, err) || !gen(lent, s_lent, err)) {
                            std::printf("[FAIL] G25g a run with the cache lent failed: %s\n", err.c_str());
                            ++fails;
                        } else {
                            fails +=
                                check("G25g device cache lent to a wide prompt == resident experts", s_ref_w, s_lent);
                        }
                    }
                    // e) each side of the device tier timed for a decision across loads
                    // (KnobTrialConfig::device_tier): the rate probe switches nothing, so each answer is
                    // its placement's, and the record must carry the rate, or a plan has nothing to
                    // compare. Long enough for the longest settle the probe makes and its windows.
                    RunConfig ref_t = placed;
                    ref_t.n_predict = 64;
                    std::string s_ref_t;
                    if (!gen(ref_t, s_ref_t, err)) {
                        std::printf("[FAIL] G25e the reference run failed: %s\n", err.c_str());
                        ++fails;
                    } else {
                        for (int side : {1, 0}) {
                            RunConfig timed = side ? cached : placed;
                            timed.n_predict = ref_t.n_predict;
                            timed.trial.device_tier = side;
                            timed.trial.window_tokens = 2;
                            const RunResult rt = run(timed);
                            const double tps = side ? rt.knobs.device_cache_tps : rt.knobs.no_device_cache_tps;
                            const std::string what =
                                std::string("G25e ") + (side ? "with" : "without") + " a device cache, timed";
                            std::string why = rt.error;
                            if (!rt || !cache_as_asked(timed, rt, why)) {
                                std::printf("[FAIL] %s: the run failed: %s\n", what.c_str(), why.c_str());
                                ++fails;
                                continue;
                            }
                            fails += check((what + " == resident experts").c_str(), s_ref_t, rt.generated_text);
                            if (!(tps > 0.0)) {
                                std::printf("[FAIL] %s: no rate in the record\n", what.c_str());
                                ++fails;
                            } else {
                                std::printf("[PASS] %s: %.1f tok/s in the record\n", what.c_str(), tps);
                            }
                        }
                        // The cache's side armed on a load that drafts: what it decodes at is the draft's as
                        // much as the side's, so nothing goes in the record; the answer stays the target's.
                        RunConfig drafting = cached;
                        drafting.n_predict = ref_t.n_predict;
                        drafting.spec.source = DraftSource::ngram;
                        drafting.trial.device_tier = 1;
                        drafting.trial.window_tokens = 2;
                        const RunResult rd = run(drafting);
                        std::string why_d = rd.error;
                        if (!rd || !cache_as_asked(drafting, rd, why_d)) {
                            std::printf("[FAIL] G25e a timed side under a draft: the run failed: %s\n", why_d.c_str());
                            ++fails;
                        } else {
                            fails += check("G25e a side under an n-gram draft == resident experts", s_ref_t,
                                           rd.generated_text);
                            if (rd.knobs.device_cache_tps > 0.0) {
                                std::printf("[FAIL] G25e a side under a draft: %.1f tok/s went in the record\n",
                                            rd.knobs.device_cache_tps);
                                ++fails;
                            } else {
                                std::printf("[PASS] G25e a side under a draft: no rate in the record\n");
                            }
                        }
                    }
                }
            }
            // G28 — the answer check: a model held whole in memory with every block on the device, its
            // answers compared with the cores' before the session serves. a) The loopback device computes
            // what the cores do: the check confirms, the record carries it, and the output is the same
            // placement's without the check. b) The comparison made to see a differing answer: the
            // session reopens on the cores, serves their bytes, and the record says differs.
            {
                RunConfig whole = base(model);
                whole.moe.enabled = false;
                whole.n_gpu_layers = read_gguf_model_info(model.c_str()).n_block;
                whole.device_split = {{dev, whole.n_gpu_layers}};
                RunConfig cores = base(model);
                cores.moe.enabled = false;
                RunConfig checked = whole;
                checked.trial.answer_device = dev;
                RunConfig refused = checked;
                refused.trial.test_answer_differs = true;
                std::string s_whole, s_cores;
                if (!gen(whole, s_whole, err) || !gen(cores, s_cores, err)) {
                    std::fprintf(stderr, "G28 reference run failed: %s\n", err.c_str());
                    return 2;
                }
                const ValidationResult vc = validate(checked);
                const RunResult rc = run(checked), rr = run(refused);
                if (!vc.ok || !rc || !rr) {
                    std::printf("[FAIL] G28 an answer-check run failed: %s\n", !vc.ok ? vc.error.c_str()
                                                                               : !rc  ? rc.error.c_str()
                                                                                      : rr.error.c_str());
                    ++fails;
                } else {
                    fails += check("G28a answers confirmed on the device == the same placement unchecked", s_whole,
                                   rc.generated_text);
                    fails += check("G28b answers that differ: served from the cores == all on the cores", s_cores,
                                   rr.generated_text);
                    // c) The check also asked to keep the faster side: whichever the loopback device
                    // and the cores come to here, the session serves one of the two placements' bytes,
                    // the answers are still confirmed, and both sides' rates are in the record, so the
                    // plan after this load reads a measurement.
                    RunConfig weighed = checked;
                    weighed.trial.answer_prompt_per_token = 0.0f;
                    const ValidationResult vw = validate(weighed);
                    const RunResult rw = vw.ok ? run(weighed) : RunResult{};
                    if (!vw.ok || !rw) {
                        std::printf("[FAIL] G28c the weighed answer check failed: %s\n",
                                    !vw.ok ? vw.error.c_str() : rw.error.c_str());
                        ++fails;
                    } else if ((rw.generated_text == s_whole || rw.generated_text == s_cores) &&
                               rw.knobs.device_answer(dev) == 1 && rw.knobs.shared_device_tps > 0.0 &&
                               rw.knobs.no_shared_device_tps > 0.0) {
                        std::printf("[PASS] G28c both sides timed on the model: %.1f tok/s on %s, %.1f on the cores, "
                                    "and one of the two serves\n",
                                    rw.knobs.shared_device_tps, dev.c_str(), rw.knobs.no_shared_device_tps);
                    } else {
                        std::printf("[FAIL] G28c weighed check: word %d, rates %.2f / %.2f, text matches a placement: "
                                    "%d\n",
                                    rw.knobs.device_answer(dev), rw.knobs.shared_device_tps,
                                    rw.knobs.no_shared_device_tps,
                                    (int) (rw.generated_text == s_whole || rw.generated_text == s_cores));
                        ++fails;
                    }
                    // d) The plan in two parts (RunConfig::fallback): the model held whole on the
                    // device, and the streaming plan behind it. Where the device does not keep the
                    // model, the session reopens as the stream and serves its bytes, which are the
                    // resident model's: where the cores came out faster (the loopback device is the
                    // cores behind a socket, so either side can), and always once its answers were made
                    // to differ.
                    RunConfig stream = base(model);
                    stream.moe.enabled = true;
                    for (const bool differs : {false, true}) {
                        RunConfig two = weighed;
                        two.trial.test_answer_differs = differs;
                        two.fallback = std::make_shared<const RunConfig>(stream);
                        const ValidationResult vt = validate(two);
                        const RunResult rt2 = vt.ok ? run(two) : RunResult{};
                        const char * why = differs ? "answers differ" : "sides weighed";
                        // Which side the load chose is the session's to decide (weigh_sides, held by
                        // its own unit tests), on rates a loopback device and the cores reach close to
                        // each other and that a sanitizer's slowdown can turn round. So the gate reads
                        // the side from what the session did, and holds each side to its bytes: the
                        // device kept the model where no expert was streamed, and only an answer it
                        // confirmed may stay there.
                        const bool on_device =
                            rt2 && rt2.knobs.device_answer(dev) == 1 && !differs && !(rt2.summary.moe_read_mib > 0.0);
                        if (!vt.ok || !rt2) {
                            std::printf("[FAIL] G28d two-part plan (%s) failed: %s\n", why,
                                        !vt.ok ? vt.error.c_str() : rt2.error.c_str());
                            ++fails;
                        } else if (on_device) {
                            // The device kept the model here: nothing to reopen, and that is the rule too.
                            fails += check("G28d two-part plan, the device kept the model == the same placement",
                                           s_whole, rt2.generated_text);
                        } else if (rt2.generated_text == s_cores && rt2.summary.moe_read_mib > 0.0) {
                            std::printf("[PASS] G28d two-part plan, %s: reopened as the stream (%.1f MiB of experts "
                                        "read), the resident model's bytes\n",
                                        why, rt2.summary.moe_read_mib);
                        } else {
                            std::printf("[FAIL] G28d two-part plan, %s: %.1f MiB of experts read, text matches the "
                                        "resident model: %d\n",
                                        why, rt2.summary.moe_read_mib, (int) (rt2.generated_text == s_cores));
                            ++fails;
                        }
                    }
                    const int wa = rc.knobs.device_answer(dev), wb = rr.knobs.device_answer(dev);
                    if (wa == 1 && wb == -1 && rc.knobs.verdicts() > 0) {
                        std::printf("[PASS] G28 the record says confirmed, then differs, for %s\n", dev.c_str());
                    } else {
                        std::printf("[FAIL] G28 the record's word for %s: %d after a match, %d after a difference\n",
                                    dev.c_str(), wa, wb);
                        ++fails;
                    }
                }
            }
            if (!have_hook) {
                std::printf("[SKIP] G20b (the CPU backend here has no expert-ready hook)\n");
            } else {
                RunConfig placed_ov = placed_s;
                placed_ov.moe.overlap = true;
                std::string s_placed_ov;
                if (!gen(placed_ov, s_placed_ov, err)) {
                    std::fprintf(stderr, "G20b run failed: %s\n", err.c_str());
                    return 2;
                }
                fails +=
                    check("G20b device routing, streamed experts, overlap == resident experts", s_placed, s_placed_ov);
            }
        }
    }

    // ── G24: the knob trial (docs/measured-planning.md, Step 2) switches the decode thread count and
    // overlap between windows of the answer it is decoding: the answer must be the resident one. ──
    {
        RunConfig ref = resident;
        ref.n_predict = 120; // long enough for both knobs' rounds at a two-token window
        std::string s_ref;
        if (!gen(ref, s_ref, err)) {
            std::fprintf(stderr, "G24 reference run failed: %s\n", err.c_str());
            return 2;
        }
        RunConfig trial = streamc; // the cache settles, then the windows alternate
        trial.n_predict = ref.n_predict;
        trial.trial.threads = {1, 4};
        trial.trial.overlap = have_hook; // without the hook the session leaves overlap out, and says so
        trial.trial.window_tokens = 2;
        const RunResult r = run(trial);
        if (!r) {
            std::fprintf(stderr, "G24 run failed: %s\n", r.error.c_str());
            return 2;
        }
        fails += check("G24a knob trial (threads 2 vs 1 vs 4, then overlap) == resident", s_ref, r.generated_text);
        // Identity alone would pass a trial that never switched anything.
        const MeasuredKnobs & mk = r.knobs;
        const bool threads_ok = mk.threads > 0 && mk.threads_tried == std::vector<int>({2, 1, 4}) && mk.rounds > 0;
        const bool overlap_ok = !have_hook || (mk.overlap >= 0 && mk.overlap_incumbent == 0);
        if (!threads_ok || !overlap_ok) {
            std::printf("[FAIL] G24a the trial did not reach its verdicts: threads %d (%zu tried), overlap %d, "
                        "%d rounds\n",
                        mk.threads, mk.threads_tried.size(), mk.overlap, mk.rounds);
            ++fails;
        } else {
            std::printf("[PASS] G24a the trial reached its verdicts: %d threads (x%.2f), overlap %s, %d rounds\n",
                        mk.threads, mk.threads_gain,
                        mk.overlap < 0 ? "not measured"
                        : mk.overlap   ? "on"
                                       : "off",
                        mk.rounds);
        }

        // G24b: the trial spans turns. A request that ends inside a window drops it and the next one
        // takes up the trial where it stood; every answer is still the resident one.
        RunConfig ref_b = resident;
        ref_b.n_predict = 40;
        std::string s_ref_b;
        if (!gen(ref_b, s_ref_b, err)) {
            std::fprintf(stderr, "G24b reference run failed: %s\n", err.c_str());
            return 2;
        }
        RunConfig turns = trial;
        turns.n_predict = ref_b.n_predict;
        std::unique_ptr<Session> s = Session::open(session_config_from(turns), err);
        if (!s) {
            std::fprintf(stderr, "G24b open failed: %s\n", err.c_str());
            return 2;
        }
        GenerateRequest req;
        req.prompt = turns.prompt;
        req.n_predict = turns.n_predict;
        req.clear_kv = true;
        bool same = true;
        std::string differ;
        for (int t = 0; t < 4; ++t) {
            const RunResult rt = s->generate(req);
            if (!rt) {
                std::fprintf(stderr, "G24b turn %d failed: %s\n", t, rt.error.c_str());
                return 2;
            }
            if (rt.generated_text != s_ref_b) {
                same = false;
                differ = rt.generated_text;
            }
        }
        fails += check("G24b knob trial across four turns == resident, every turn", s_ref_b, same ? s_ref_b : differ);
        const MeasuredKnobs mt = s->measured_knobs();
        if (mt.threads <= 0) {
            std::printf("[FAIL] G24b the trial reached no verdict across the turns\n");
            ++fails;
        } else {
            std::printf("[PASS] G24b the trial reached its verdict across the turns: %d threads, overlap %s\n",
                        mt.threads,
                        mt.overlap < 0 ? "not measured"
                        : mt.overlap   ? "on"
                                       : "off");
        }

        // G24c: the graph width's side timed for a decision across loads (KnobTrialConfig::width_side).
        // It switches nothing, so the answer is the resident one; the record must carry the decode, the
        // prefill of the prompt (longer than the narrow width here) and the request it served.
        RunConfig wref = resident;
        wref.n_predict = 64;
        std::string s_wref;
        if (!gen(wref, s_wref, err)) {
            std::fprintf(stderr, "G24c reference run failed: %s\n", err.c_str());
            return 2;
        }
        RunConfig wt = wref;
        wt.trial.width_side = 1;
        wt.trial.width_narrow = 2;
        wt.trial.window_tokens = 2;
        const RunResult rw = run(wt);
        if (!rw) {
            std::fprintf(stderr, "G24c run failed: %s\n", rw.error.c_str());
            return 2;
        }
        fails += check("G24c graph width timed == resident", s_wref, rw.generated_text);
        const MeasuredKnobs & mw = rw.knobs;
        if (!(mw.wide_decode_tps > 0.0) || !(mw.wide_prefill_tps > 0.0) || mw.usage_requests != 1 ||
            mw.width_narrow != 2) {
            std::printf("[FAIL] G24c the record lacks the width's side: decode %.1f, prefill %.1f, %d requests, "
                        "narrow %d\n",
                        mw.wide_decode_tps, mw.wide_prefill_tps, mw.usage_requests, mw.width_narrow);
            ++fails;
        } else {
            std::printf("[PASS] G24c the record holds the width's side: decode %.1f tok/s, prefill %.1f tok/s, "
                        "%.0f tokens a request\n",
                        mw.wide_decode_tps, mw.wide_prefill_tps, mw.usage_gen_tokens);
        }

        // G24g: a load whose plan has the width's trade and times no side (a width already decided)
        // records its requests against the narrow width all the same, and no rate: a width decided on
        // the decode alone is weighed again once the requests are seen.
        {
            RunConfig wu = wref;
            wu.trial.width_narrow = 2;
            const RunResult ru = run(wu);
            if (!ru) {
                std::fprintf(stderr, "G24g run failed: %s\n", ru.error.c_str());
                return 2;
            }
            fails += check("G24g width recorded, no side timed == resident", s_wref, ru.generated_text);
            const MeasuredKnobs & mu = ru.knobs;
            if (mu.usage_requests != 1 || mu.width_narrow != 2 || mu.wide_decode_tps > 0.0 ||
                mu.wide_prefill_tps > 0.0 || mu.narrow_prefill_tps > 0.0) {
                std::printf("[FAIL] G24g the record lacks the requests, or times a side: %d requests, narrow %d\n",
                            mu.usage_requests, mu.width_narrow);
                ++fails;
            } else {
                std::printf("[PASS] G24g the requests recorded with no side timed: %.0f tokens a request\n",
                            mu.usage_gen_tokens);
            }
        }

        // G24d: the decode's own cost (MeasuredKnobs::decode_*), timed on a load that arms no trial at
        // all. It switches nothing, so the answer is the resident one; the record must carry the
        // compute, the thread count, and the cache's hits at the budget they were measured at.
        RunConfig cref = resident;
        cref.n_predict = 64;
        std::string s_cref;
        if (!gen(cref, s_cref, err)) {
            std::fprintf(stderr, "G24d reference run failed: %s\n", err.c_str());
            return 2;
        }
        RunConfig ct = streamc;
        ct.n_predict = cref.n_predict;
        ct.trial.window_tokens = 2;
        const RunResult rc = run(ct);
        if (!rc) {
            std::fprintf(stderr, "G24d run failed: %s\n", rc.error.c_str());
            return 2;
        }
        fails += check("G24d decode cost timed == resident", s_cref, rc.generated_text);
        const MeasuredKnobs & mc = rc.knobs;
        if (!(mc.decode_compute_s > 0.0) || mc.decode_threads != ct.n_threads || !(mc.decode_hit >= 0.0) ||
            mc.decode_hit > 1.0 || !(mc.decode_cache_mib > 0.0) || mc.decode_gpu_layers != 0 ||
            mc.verdicts() != 2 + mc.mix_requests + (mc.host_prefill_tps > 0.0) + (mc.no_device_cache_prompt_tps > 0.0) +
                                 (mc.device_cache_prompt_tps > 0.0) + (mc.no_spec_prompt_tps > 0.0)) {
            std::printf("[FAIL] G24d the record lacks the decode's cost: %.3f ms/token at %d threads, hits %.2f at "
                        "%.0f MiB\n",
                        1e3 * mc.decode_compute_s, mc.decode_threads, mc.decode_hit, mc.decode_cache_mib);
            ++fails;
        } else {
            std::printf("[PASS] G24d the record holds the decode's cost: %.3f ms/token at %d threads, %.0f%% hits "
                        "at %.0f MiB\n",
                        1e3 * mc.decode_compute_s, mc.decode_threads, 100.0 * mc.decode_hit, mc.decode_cache_mib);
        }

        // G24e: the request mix (MeasuredKnobs::mix_*), recorded on the same load, which arms no trial:
        // the one request, its tokens decoded, its prompt as the part a device would take (or none, under
        // the narrowest graph a device is handed), and the host's prefill rate over it.
        const RunSummary & sc = rc.summary;
        const bool wide_prompt = sc.n_prompt >= ct.prefill.min_tokens;
        if (mc.mix_requests != 1 || mc.mix_gen_tokens != (double) sc.n_generated ||
            mc.mix_wide_prompt_tokens != (wide_prompt ? (double) sc.n_prompt : 0.0) ||
            (mc.host_prefill_tps > 0.0) != wide_prompt) {
            std::printf("[FAIL] G24e the record lacks the request mix: %d requests, %.0f decoded, %.0f prompt tokens, "
                        "host prefill %.1f tok/s (the run: %d decoded, %d prompt tokens)\n",
                        mc.mix_requests, mc.mix_gen_tokens, mc.mix_wide_prompt_tokens, mc.host_prefill_tps,
                        sc.n_generated, sc.n_prompt);
            ++fails;
        } else {
            std::printf("[PASS] G24e the record holds the request mix: %d request, %.0f decoded, %.0f prompt tokens, "
                        "host prefill %.1f tok/s\n",
                        mc.mix_requests, mc.mix_gen_tokens, mc.mix_wide_prompt_tokens, mc.host_prefill_tps);
        }
    }

    // G22 — context checkpoints (context_checkpoints.h). Turn 1 answers u1; turn 2 resends a
    // different answer in its place, so the prompt diverges inside it. A memory that cuts anywhere just cuts there; one
    // that refuses (a recurrent state, a sliding window) goes back to the checkpoint taken at the end
    // of turn 1's prompt. The reference reaches the same pieces with no restore: turn 1 generates
    // nothing, so turn 2 only extends it. Comparing with a one-piece prefill instead would compare
    // llama.cpp's rounding across piece boundaries, which it does not promise (G18b).
    {
        auto msgs = [](std::initializer_list<std::pair<const char *, std::string>> l) {
            std::vector<ChatMessage> v;
            for (const auto & m : l)
                v.push_back(ChatMessage{m.first, m.second});
            return v;
        };
        const std::string u1 = "Name a colour.";
        const std::string u2 = "And a fruit?";
        // false (with err) on a failed open or turn. prefilled = tokens turn 2 prefilled.
        auto two_turns = [&](int checkpoints, int n_predict1, std::string & out, int & prefilled, int & n_prompt2) {
            RunConfig c = stream0;
            c.chatml = true;
            c.ctx_checkpoints = checkpoints;
            std::unique_ptr<Session> s = Session::open(session_config_from(c), err);
            if (!s) return false;
            GenerateRequest q;
            q.messages = msgs({{"user", u1}});
            q.n_predict = n_predict1;
            RunResult r1 = s->generate(q);
            if (!r1) {
                err = r1.error;
                return false;
            }
            q.messages = msgs({{"user", u1}, {"assistant", "Blue, I would say."}, {"user", u2}});
            q.n_predict = 8;
            q.clear_kv = false;
            RunResult r2 = s->generate(q);
            if (!r2) {
                err = r2.error;
                return false;
            }
            out = r2.generated_text;
            prefilled = r2.summary.n_prompt;
            n_prompt2 = r2.summary.n_past - r2.summary.n_generated;
            return true;
        };
        std::string out_ck, out_ref, out_off;
        int pf_ck = 0, pf_ref = 0, pf_off = 0, np_ck = 0, np_ref = 0, np_off = 0;
        if (!two_turns(32, 8, out_ck, pf_ck, np_ck) || !two_turns(32, 0, out_ref, pf_ref, np_ref) ||
            !two_turns(0, 8, out_off, pf_off, np_off)) {
            std::fprintf(stderr, "G22 run failed: %s\n", err.c_str());
            return 2;
        }
        if (pf_off < np_off) {
            // This memory cut at the divergence by itself: checkpoints had nothing to add.
            std::printf("[PASS] G22 this model's context cuts anywhere (turn 2 prefilled %d of %d without "
                        "checkpoints): nothing to restore\n",
                        pf_off, np_off);
            if (pf_ck >= np_ck) {
                std::printf("[FAIL] G22 with checkpoints turn 2 prefilled all %d tokens\n", np_ck);
                ++fails;
            }
        } else {
            std::printf("[PASS] G22b without checkpoints this model's context refuses the cut (turn 2 prefilled "
                        "all %d tokens)\n",
                        np_off);
            if (pf_ck != pf_ref || pf_ck >= np_ck) {
                std::printf("[FAIL] G22a the restore must land at the end of turn 1's prompt (prefilled %d, the "
                            "reference %d, of %d)\n",
                            pf_ck, pf_ref, np_ck);
                ++fails;
            }
            fails += check("G22a turn 2 restored from a checkpoint == the same pieces prefilled", out_ref, out_ck);
        }
    }

    // G22c — a cut further back than a sliding window. llama.cpp's sliding-window cache accepts any cut
    // and keeps only its window (and the cells a ubatch needs), so a follow-up that diverges near the
    // start of a long conversation must not reuse the window's memory: the first token after the cut
    // would read cells already gone, and nothing would fail. It has to start again from a checkpoint
    // that reaches back far enough, or from nothing, and answer what a fresh session answers.
    {
        int n_swa = 0;
        {
            gguf_init_params gp{/*no_alloc*/ true, /*ctx*/ nullptr};
            if (gguf_context * g = gguf_init_from_file(model.c_str(), gp)) {
                const int64_t ka = gguf_find_key(g, "general.architecture");
                if (ka >= 0) {
                    const int64_t kw =
                        gguf_find_key(g, (std::string(gguf_get_val_str(g, ka)) + ".attention.sliding_window").c_str());
                    if (kw >= 0) n_swa = (int) gguf_get_val_u32(g, kw);
                }
                gguf_free(g);
            }
        }
        // A window the context outgrows: the cache keeps at least 256 cells, so the conversation is
        // made longer than that and the window, and the follow-up diverges near its start.
        const int n_ctx = 1024;
        if (n_swa <= 0 || n_swa >= 256) {
            std::printf("[PASS] G22c this model has no sliding window shorter than its cache (%d): nothing to cut\n",
                        n_swa);
        } else {
            auto msgs = [](std::initializer_list<std::pair<const char *, std::string>> l) {
                std::vector<ChatMessage> v;
                for (const auto & m : l)
                    v.push_back(ChatMessage{m.first, m.second});
                return v;
            };
            std::string long1;
            while (long1.size() < 600)
                long1 += "Tell me about the river, the hills and the old town by the sea. ";
            std::string long2 = long1;
            long2[8] = 'X'; // the divergence, a few tokens into the conversation
            // With checkpoints, a restore may still land before the divergence (at the start of the
            // user message, where the prefill stops for one); without, the window's memory is all
            // there is, and it must not be reused.
            auto config = [&](int checkpoints = 32) {
                RunConfig c = stream0;
                c.chatml = true;
                c.ctx_checkpoints = checkpoints;
                c.n_ctx = n_ctx;
                c.n_ubatch = 64; // the window's cache is the window and one ubatch, padded
                return c;
            };
            std::string out_cut, out_cut_off, out_ref;
            int prefilled = 0, n_prompt2 = 0;
            for (const int checkpoints : {0, 32}) {
                std::unique_ptr<Session> s = Session::open(session_config_from(config(checkpoints)), err);
                if (!s) {
                    std::fprintf(stderr, "G22c open failed: %s\n", err.c_str());
                    return 2;
                }
                GenerateRequest q;
                q.messages = msgs({{"user", long1}});
                q.n_predict = 4;
                RunResult r1 = s->generate(q);
                q.messages = msgs({{"user", long2}});
                q.n_predict = 8;
                q.clear_kv = false;
                RunResult r2 = s->generate(q);
                if (!r1 || !r2) {
                    std::fprintf(stderr, "G22c run failed: %s\n", (!r1 ? r1.error : r2.error).c_str());
                    return 2;
                }
                if (checkpoints > 0) {
                    out_cut = r2.generated_text;
                    continue;
                }
                out_cut_off = r2.generated_text;
                prefilled = r2.summary.n_prompt;
                n_prompt2 = r2.summary.n_past - r2.summary.n_generated;
            }
            {
                std::unique_ptr<Session> s = Session::open(session_config_from(config()), err);
                GenerateRequest q;
                q.messages = msgs({{"user", long2}});
                q.n_predict = 8;
                RunResult r = s ? s->generate(q) : RunResult{};
                if (!s || !r) {
                    std::fprintf(stderr, "G22c reference failed: %s\n", err.c_str());
                    return 2;
                }
                out_ref = r.generated_text;
            }
            if (prefilled != n_prompt2) {
                std::printf("[FAIL] G22c without checkpoints a cut %d tokens past a window of %d reused the window's "
                            "memory (prefilled "
                            "%d of %d)\n",
                            n_prompt2 - prefilled, n_swa, prefilled, n_prompt2);
                ++fails;
            } else {
                std::printf("[PASS] G22c a cut past the window of %d starts again (prefilled all %d)\n", n_swa,
                            n_prompt2);
            }
            fails += check("G22c the follow-up past the window == a fresh session", out_ref, out_cut_off);
            fails += check("G22c the same with checkpoints == a fresh session", out_ref, out_cut);
        }
    }

    // G27 — checkpoints at the start of a user message and a few tokens before a prompt's end
    // (ContextCheckpoints::next_stop), the way llama.cpp's server places them. A new conversation
    // with the same system message diverges right after the start of its user message; a follow-up
    // diverges where the template renders the previous answer again. The reference for the new
    // conversation is a fresh session: its prefill stops at the same places, so both decode the
    // same pieces and the restored state is the one those pieces computed.
    {
        auto msgs = [](std::initializer_list<std::pair<const char *, std::string>> l) {
            std::vector<ChatMessage> v;
            for (const auto & m : l)
                v.push_back(ChatMessage{m.first, m.second});
            return v;
        };
        std::string sys;
        while (sys.size() < 2400)
            sys += "You answer briefly and name the river, the hills and the old town by the sea. ";
        const std::string u1 = "Name a colour.";
        const std::string u2 = "And a fruit?";
        auto config = [&](int checkpoints) {
            RunConfig c = stream0;
            c.chatml = true;
            c.n_ctx = 8192;
            c.n_ubatch = 512; // a phone's: the n_ubatch + 4 checkpoint lands inside a long follow-up
            c.ctx_checkpoints = checkpoints;
            return c;
        };
        struct Step {
            std::string out;
            int prefilled = 0, n_prompt = 0;
        };
        // The requests in order, in one session; each a whole conversation. False (with err) on failure.
        auto run = [&](int checkpoints, const std::vector<std::vector<ChatMessage>> & reqs, std::vector<Step> & steps) {
            std::unique_ptr<Session> s = Session::open(session_config_from(config(checkpoints)), err);
            if (!s) return false;
            for (const auto & m : reqs) {
                GenerateRequest q;
                q.messages = m;
                q.n_predict = 8;
                q.clear_kv = false;
                RunResult r = s->generate(q);
                if (!r) {
                    err = r.error;
                    return false;
                }
                steps.push_back(Step{r.generated_text, r.summary.n_prompt, r.summary.n_past - r.summary.n_generated});
            }
            return true;
        };
        const auto first = msgs({{"system", sys}, {"user", u1}});
        const auto fresh = msgs({{"system", sys}, {"user", u2}});
        std::vector<Step> off, on, ref;
        if (!run(0, {first, fresh}, off) || !run(8, {first, fresh}, on) || !run(8, {fresh}, ref)) {
            std::fprintf(stderr, "G27 run failed: %s\n", err.c_str());
            return 2;
        }
        // The follow-up: the first conversation, its answer sent back as text, and a second question.
        std::vector<Step> follow;
        {
            std::vector<Step> t1;
            if (!run(8, {first}, t1)) {
                std::fprintf(stderr, "G27 run failed: %s\n", err.c_str());
                return 2;
            }
            auto next = first;
            next.push_back(ChatMessage{"assistant", t1[0].out});
            next.push_back(ChatMessage{"user", u2});
            if (!run(8, {first, next}, follow)) {
                std::fprintf(stderr, "G27 run failed: %s\n", err.c_str());
                return 2;
            }
        }
        const int floor = 256; // the system message alone is longer than this
        if (off[1].prefilled < off[1].n_prompt) {
            std::printf("[PASS] G27 this model's context cuts anywhere (a new conversation prefilled %d of %d without "
                        "checkpoints): nothing to place\n",
                        off[1].prefilled, off[1].n_prompt);
        } else {
            const bool restored = on[1].prefilled <= on[1].n_prompt - floor;
            std::printf("[%s] G27a a new conversation restored the checkpoint at its user message (prefilled %d of "
                        "%d; %d of %d without checkpoints)\n",
                        restored ? "PASS" : "FAIL", on[1].prefilled, on[1].n_prompt, off[1].prefilled, off[1].n_prompt);
            fails += restored ? 0 : 1;
            fails += check("G27a a restored conversation == a fresh session", ref[0].out, on[1].out);
            const bool reused = follow[1].prefilled <= follow[1].n_prompt - floor;
            std::printf("[%s] G27b a follow-up reused at least the preamble (prefilled %d of %d)\n",
                        reused ? "PASS" : "FAIL", follow[1].prefilled, follow[1].n_prompt);
            fails += reused ? 0 : 1;
            // G27c — the preamble's checkpoint outlives a conversation that fills the list: with 4
            // kept, a follow-up longer than a ubatch takes 4 of its own (its user message, n_ubatch + 4
            // and 4 before its end, its end), and the oldest-first rule dropped the preamble's, so a new
            // conversation after it prefilled the system message again.
            std::string long_u;
            while (long_u.size() < 1200)
                long_u += "Now list the towns along the river, from the hills down to the sea. ";
            auto next = msgs({{"system", sys}, {"user", u1}});
            std::vector<std::vector<ChatMessage>> reqs{next};
            std::vector<Step> prev;
            for (const std::string & u : {long_u, std::string("And a bird?")}) {
                prev.clear();
                if (!run(4, reqs, prev)) {
                    std::fprintf(stderr, "G27c run failed: %s\n", err.c_str());
                    return 2;
                }
                next.push_back(ChatMessage{"assistant", prev.back().out});
                next.push_back(ChatMessage{"user", u});
                reqs.push_back(next);
            }
            reqs.push_back(fresh);
            std::vector<Step> held;
            if (!run(4, reqs, held)) {
                std::fprintf(stderr, "G27c run failed: %s\n", err.c_str());
                return 2;
            }
            const Step & last = held.back();
            const bool kept = last.prefilled <= last.n_prompt - floor;
            std::printf("[%s] G27c a new conversation after %zu turns with 4 checkpoints kept its preamble "
                        "(prefilled %d of %d)\n",
                        kept ? "PASS" : "FAIL", reqs.size() - 1, last.prefilled, last.n_prompt);
            fails += kept ? 0 : 1;
            fails += check("G27c a restored conversation == a fresh session", ref[0].out, last.out);
        }
    }

    // G23 — the KV cache's element type is orthogonal to streaming: with f16 keys and values, the
    // streamed run and the resident one must still agree to the byte, as they do at the q8_0 default.
    {
        RunConfig res_q = resident, str_q = stream0;
        for (RunConfig * c : {&res_q, &str_q}) {
            c->cache_type_k = KvCacheType::F16;
            c->cache_type_v = KvCacheType::F16;
        }
        std::string r_q, s_q;
        if (!gen(res_q, r_q, err) || !gen(str_q, s_q, err)) {
            std::fprintf(stderr, "G23 run failed: %s\n", err.c_str());
            return 2;
        }
        fails += check("G23 f16 KV cache: streaming == resident", r_q, s_q);
    }

    // ── G26: the real-layer probe (docs/measured-planning.md, Step 3) ─────────────────────────────
    // The planner's compute probe on this model's own layer: built from the file's tensors, run on
    // the host and on every device this build has - the loopback RPC device among them, whose buffers
    // are not host memory - with the results compared to the host's, and the crossing timed. Not an
    // identity gate on output: it holds that every device that runs the layer agrees with the host,
    // and that every fact the rules read was filled. Its time is printed, not gated: the samples are
    // bounded by duration, and what a sanitized build adds around them is the build's, not the probe's.
    {
        const std::string rpc = loopback_rpc_device(); // registered once per process; "" without RPC
        HardwareProfile hw = probe_hardware(model.c_str());
        const ModelProfile mp = probe_model(model.c_str());
        // A model with an MTP head: what drafting with it loads is its whole block, every tensor of it,
        // read from the file, not only the tensors that mark it.
        if (mp.has_mtp) {
            const GgufOffsets off = read_gguf_offsets(model.c_str());
            std::set<int> heads;
            for (const auto & kv : off.size_by_name)
                if (tensor_names::is_mtp_tensor(kv.first.c_str()))
                    heads.insert(tensor_names::block_layer(kv.first.c_str()));
            uint64_t block = 0, marks = 0;
            for (const auto & kv : off.size_by_name) {
                if (heads.count(tensor_names::block_layer(kv.first.c_str()))) block += kv.second;
                if (tensor_names::is_mtp_tensor(kv.first.c_str())) marks += kv.second;
            }
            if (mp.mtp_block_bytes != block || block <= marks) {
                std::printf("[FAIL] G26 MTP head bytes: %llu, its block holds %llu (%llu in its marked tensors)\n",
                            (unsigned long long) mp.mtp_block_bytes, (unsigned long long) block,
                            (unsigned long long) marks);
                ++fails;
            } else {
                std::printf("[PASS] G26 MTP head bytes are its whole block (%llu, %llu marked)\n",
                            (unsigned long long) block, (unsigned long long) marks);
            }
        }
        {
            // Each block's dense bytes, by llama.cpp's layer index: one per layer, the largest the one
            // the bound reads (a plan that moves layers between devices charges these).
            const uint64_t top = mp.layer_dense_bytes.empty()
                                     ? 0
                                     : *std::max_element(mp.layer_dense_bytes.begin(), mp.layer_dense_bytes.end());
            if (mp.layer_dense_bytes.size() != mp.n_layer || top != mp.largest_layer_dense_bytes || top == 0) {
                std::printf("[FAIL] G26 per-layer dense bytes: %zu for %u layers, largest %llu against %llu\n",
                            mp.layer_dense_bytes.size(), mp.n_layer, (unsigned long long) top,
                            (unsigned long long) mp.largest_layer_dense_bytes);
                ++fails;
            } else {
                std::printf("[PASS] G26 per-layer dense bytes: one per layer, the largest the bound's\n");
            }
        }
        probe_device_memory(hw); // the plan's order: the device opened and asked before the measures
        probe_device_support(hw, mp);
        const auto t0 = std::chrono::steady_clock::now();
        probe_bandwidth(hw, mp);
        const double t_layer = std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count();
        probe_device_costs(hw, mp);
        const double t_all = std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count();
        bool ok = hw.host_expert_gibs > 0.0 && hw.host_dense_gibs > 0.0 && hw.host_wide_matmul_gibs > 0.0;
        std::printf("       G26 host: experts %.2f GiB/s, dense %.2f GiB/s, %u wide %.2f GiB/s (GEMV %.2f)\n",
                    hw.host_expert_gibs, hw.host_dense_gibs, hw.wide_batch, hw.host_wide_matmul_gibs,
                    hw.host_bandwidth_gibs);
        bool saw_rpc = rpc.empty();
        for (const ComputeDevice & d : hw.devices) {
            if (d.is_cpu) continue;
            std::printf("       G26 %s: experts %.2f, dense %.2f, wide %.2f GiB/s, identity %s/%s, crossing %.1f us\n",
                        d.name.c_str(), d.expert_gibs, d.dense_gibs, d.wide_matmul_gibs,
                        d.identity_ok == Tri::Yes  ? "same"
                        : d.identity_ok == Tri::No ? "WRONG"
                                                   : "unknown",
                        d.wide_identity_ok == Tri::Yes  ? "same"
                        : d.wide_identity_ok == Tri::No ? "WRONG"
                                                        : "unknown",
                        1e6 * d.split_seconds);
            if (d.identity_ok == Tri::No || d.wide_identity_ok == Tri::No) ok = false;
            if (d.name == rpc) {
                saw_rpc = true;
                ok = ok && d.expert_gibs > 0.0 && d.dense_gibs > 0.0 && d.wide_matmul_gibs > 0.0 &&
                     d.identity_ok == Tri::Yes && d.wide_identity_ok == Tri::Yes && d.split_seconds > 0.0;
            }
        }
        if (!ok || !saw_rpc) {
            std::printf("[FAIL] G26 the real-layer probe left a fact unfilled or disagreed (%.2f s)\n", t_all);
            ++fails;
        } else {
            std::printf("[PASS] G26 real-layer probe: every device agrees with the host (%.2f s compute, %.2f s "
                        "with the device costs)\n",
                        t_layer, t_all);
        }
    }

    if (fails == 0) std::printf("\nall MoE byte-identity gates passed\n");
    return fails == 0 ? 0 : 1;
}
