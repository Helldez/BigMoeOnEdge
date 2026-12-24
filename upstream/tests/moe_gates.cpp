// Byte-identity gates for MoE expert streaming.
//
// Greedy generation is a deterministic function of the graph, so streaming only the
// routed experts must produce output identical to running with every expert resident.
// These gates assert exactly that on the tiny synthetic model (scripts/make-tiny-moe.py),
// which the test harness generates first. Pass the model path as argv[1].
//
//   G1  resident (no streaming)        == streaming, cache off
//   G2  streaming, cache off           == streaming, small LRU cache (forces evictions)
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
//       abstains, so every step takes the plain path and the output must be identical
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
//   G23 the KV cache at f16, llama.cpp's type: streaming == resident. q8_0 is the default, so every
//       other gate runs on a quantized cache; this one keeps the lossless type covered. The cache
//       type changes the output, never what streaming the experts produces.
//   G20 the fitter's placement for a model larger than the device: dense parts on a device with
//       memory of its own, experts streamed from the host, == the same placement resident, serial
//       (a) and under --overlap (b). The router's ids are then read through a host copy.
//   G24 the knob trial switches the decode thread count and overlap between timed windows of the
//       answer it decodes: == resident over one long answer (a) and over four turns that each end
//       inside a window (b), and the trial must have reached its verdicts.
//   G25 the device tier: llama.cpp's device-side expert cache over resident experts (a), over
//       streamed experts (b) and streamed under n-gram speculation (c), each == the resident
//       placement.
//   G26 the real-layer probe fills every device's facts and agrees with the host on the layer's
//       matmuls; it is timed, not gated, on the tiny models.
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
#include "expert_stream_source.h"

#include "ggml-backend.h"
#include "ggml.h"

#include <chrono>
#include <cmath>
#include <cstdio>
#include <memory>
#include <string>
#include <thread>
#include <vector>

#ifdef BMOE_TEST_SEAMS
#include "async_io.h" // AsyncIOReader: the injected completion ring of G27

#include <condition_variable>
#include <cstdlib>
#include <cstring>
#include <functional>
#include <mutex>
#include <atomic>
#endif

#if defined(_WIN32)
#include <winsock2.h>
#include <ws2tcpip.h>
#else
#include <arpa/inet.h>
#include <netinet/in.h>
#include <sys/socket.h>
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
    auto start = (start_fn) ggml_backend_reg_get_proc_address(rpc, "ggml_backend_rpc_start_server");
    auto add = (add_fn) ggml_backend_reg_get_proc_address(rpc, "ggml_backend_rpc_add_server");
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
    for (int i = 0; i < 200 && !port_accepts(port); ++i)
        std::this_thread::sleep_for(std::chrono::milliseconds(25));
    if (!port_accepts(port)) return "";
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

static bool gen(const RunConfig & c, std::string & out, std::string & err) {
    RunResult r = run(c);
    if (!r) {
        err = r.error;
        return false;
    }
    out = r.generated_text;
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

#ifdef BMOE_TEST_SEAMS
// ── G27 support: an async reader that records, validates and can fail on demand ────────────────
// Issue #13. The production FileReader and ExpertStreamSource run unchanged; only completion ring
// of lane 0 is this fake, handed in through Session's test-only open() overload. It serves each op
// from the engine's own fd, checks the bytes against the model file read independently, and
// returns EIO for every op once armed.
struct AsyncInjection {
    std::mutex mu;
    std::condition_variable cv;
    long long submits = 0; // submit() calls that reached the fake
    long long ops = 0;     // ops served with their full length
    long long bytes = 0;   // bytes served
    bool armed = false;    // return EIO from now on
    bool partial_then_fail = false; // with armed: report half of the first op, then fail the rest
    bool failed = false;   // at least one EIO was returned
    bool bad_fd_size = false; // the read fd was not the model file
    bool bad_range = false;  // an op ran past the end of the model file
    bool bad_bytes = false;  // served bytes differ from the model file's at that offset
    std::string detail;      // first anomaly, for the verdict line
};

class InjectingAsyncReader final : public AsyncIOReader {
public:
    InjectingAsyncReader(std::shared_ptr<AsyncInjection> in, const std::string & path)
        : in_(std::move(in)), ref_(pio::open_read(path.c_str(), false)),
          size_(ref_ == pio::fd_invalid ? 0 : pio::file_size(ref_)) {}
    ~InjectingAsyncReader() override {
        if (ref_ != pio::fd_invalid) pio::close_fd(ref_);
    }
    bool available() const override { return true; }
    bool submit(pio::fd_t fd, const AsyncReadOp * ops, int n,
                const std::function<void(int, long long)> & done) override {
        bool fail = false, partial = false;
        {
            std::lock_guard<std::mutex> lk(in_->mu);
            ++in_->submits;
            fail = in_->armed;
            partial = fail && in_->partial_then_fail;
            if (fail) in_->failed = true;
            in_->cv.notify_all();
        }
        if (pio::file_size(fd) != size_) {
            std::lock_guard<std::mutex> lk(in_->mu);
            in_->bad_fd_size = true;
            in_->detail = "the read fd's file size is not the model file's";
        }
        for (int i = 0; i < n; ++i) {
            if (fail) {
                if (partial && i == 0 && ops[i].len > 1) {
                    // A short completion first: FileReader copies what arrived, then the next op
                    // fails - the destination is left half new, half stale.
                    const size_t half = (size_t) (ops[i].len / 2);
                    const long long got = pio::pread_at(fd, ops[i].buf, half, ops[i].off);
                    done(i, got == (long long) half ? (long long) half : -1);
                } else {
                    std::memset(ops[i].buf, 0xA5, ops[i].len); // poison: consumed bytes would be visible
                    done(i, -1);
                }
                continue;
            }
            if (size_ && (ops[i].off > size_ || ops[i].len > size_ - ops[i].off)) {
                std::lock_guard<std::mutex> lk(in_->mu);
                in_->bad_range = true;
                in_->detail = "an op runs past the end of the model file";
                done(i, -1);
                continue;
            }
            const long long got = pio::pread_at(fd, ops[i].buf, ops[i].len, ops[i].off);
            if (got != (long long) ops[i].len) {
                done(i, -1);
                continue;
            }
            want_.resize(ops[i].len);
            const long long ref = pio::pread_at(ref_, want_.data(), want_.size(), ops[i].off);
            if (ref != (long long) want_.size() || std::memcmp(want_.data(), ops[i].buf, want_.size()) != 0) {
                std::lock_guard<std::mutex> lk(in_->mu);
                in_->bad_bytes = true;
                in_->detail = "served bytes differ from the model file's";
            }
            {
                std::lock_guard<std::mutex> lk(in_->mu);
                ++in_->ops;
                in_->bytes += (long long) ops[i].len;
                in_->cv.notify_all();
            }
            done(i, (long long) ops[i].len);
        }
        return true;
    }

private:
    std::shared_ptr<AsyncInjection> in_;
    pio::fd_t ref_ = pio::fd_invalid;
    uint64_t size_ = 0;
    std::vector<unsigned char> want_;
};

// One generate on its own thread, waited for with a bound: a deadlock is a FAIL with a timeout,
// not a hung test. On timeout the process exits, because the session cannot be torn down under a
// thread that still uses it.
static bool run_bounded(Session & s, const GenerateRequest & q, int seconds, RunResult & out,
                        const std::function<void(const TokenMetrics &)> & on_token = {}) {
    struct Fin {
        std::mutex mu;
        std::condition_variable cv;
        bool done = false;
        RunResult r;
    };
    auto fin = std::make_shared<Fin>();
    std::thread th([&s, q, fin, on_token] {
        RunResult r = s.generate(q, on_token);
        {
            std::lock_guard<std::mutex> lk(fin->mu);
            fin->r = std::move(r);
            fin->done = true;
        }
        fin->cv.notify_all();
    });
    bool ok = false;
    {
        std::unique_lock<std::mutex> lk(fin->mu);
        ok = fin->cv.wait_for(lk, std::chrono::seconds(seconds), [&] { return fin->done; });
        if (ok) out = fin->r;
    }
    if (ok) {
        th.join();
        return true;
    }
    std::printf("[FAIL] a generate did not return within %d s (deadlock)\n", seconds);
    std::fflush(stdout);
    std::_Exit(2);
}
#endif // BMOE_TEST_SEAMS

// ── shard guard integration (no model) ─────────────────────────────────────────────────
// The shard-level bound in ExpertStreamSource::init is the last thing between a gguf offset and
// the first pread, so this drives the REAL init over a scratch shard this test writes: a shard
// that cannot hold every expert slice is refused before any read is issued, one that holds them
// exactly is accepted, and the ownership path (readers closed, no I/O thread, no read counter)
// is checked on both ends. Tensors come from a ggml context - nothing is loaded from a file.
#ifndef _WIN32
#include <dirent.h>
#endif

static int open_fds() {
#ifdef _WIN32
    return -1; // NOT VERIFIED: no /proc on Windows
#else
    DIR * d = opendir("/proc/self/fd");
    if (!d) return -1;
    int n = 0;
    while (readdir(d)) ++n;
    closedir(d);
    return n - 3; // ".", ".." and the directory's own fd
#endif
}

static int thread_count() {
    std::FILE * f = std::fopen("/proc/self/status", "rb");
    if (!f) return -1;
    char line[256];
    int n = -1;
    while (std::fgets(line, sizeof(line), f))
        if (std::sscanf(line, "Threads: %d", &n) == 1) break;
    std::fclose(f);
    return n;
}

// Read syscall counter of this process: an OS-level witness that the refused init issued no
// read at all. Reading this file is itself one read, hence the <= 1 allowance.
static long long io_syscr() {
    std::FILE * f = std::fopen("/proc/self/io", "rb");
    if (!f) return -1;
    char line[256];
    long long n = -1;
    while (std::fgets(line, sizeof(line), f))
        if (std::sscanf(line, "syscr: %lld", &n) == 1) break;
    std::fclose(f);
    return n;
}

static bool write_scratch(const char * path, uint64_t bytes) {
    std::FILE * f = std::fopen(path, "wb");
    if (!f) return false;
    char buf[4096];
    std::memset(buf, 0x5a, sizeof(buf));
    uint64_t left = bytes;
    while (left) {
        const size_t n = left < sizeof(buf) ? (size_t) left : sizeof(buf);
        if (std::fwrite(buf, 1, n, f) != n) {
            std::fclose(f);
            return false;
        }
        left -= n;
    }
    std::fclose(f);
    return true;
}

static int shard_guard_failures = 0;
static void shard_check(bool ok, const std::string & what, const std::string & detail = "") {
    std::printf("[%s] shard-guard: %s%s%s\n", ok ? "PASS" : "FAIL", what.c_str(), detail.empty() ? "" : " - ",
                detail.c_str());
    if (!ok) ++shard_guard_failures;
}

static bool shard_guard_checks() {
    const char * path = "shard-guard-scratch.bin";
    const ggml_init_params ip{ 8u << 20, nullptr, false };
    ggml_context * gctx = ggml_init(ip);
    if (!gctx) {
        shard_check(false, "a ggml context for the fixture tensors");
        return false;
    }
    const int n_expert = 4;
    ggml_tensor * gate = ggml_new_tensor_3d(gctx, GGML_TYPE_Q8_0, 64, 32, n_expert);
    ggml_tensor * up = ggml_new_tensor_3d(gctx, GGML_TYPE_Q8_0, 64, 32, n_expert);
    ggml_tensor * down = ggml_new_tensor_3d(gctx, GGML_TYPE_Q8_0, 32, 64, n_expert);
    ggml_tensor * shexp = ggml_new_tensor_2d(gctx, GGML_TYPE_Q8_0, 64, 32);
    ggml_tensor * gate8 = ggml_new_tensor_3d(gctx, GGML_TYPE_Q8_0, 64, 32, 8);
    ggml_set_name(gate, "blk.0.ffn_gate_exps.weight");
    ggml_set_name(up, "blk.0.ffn_up_exps.weight");
    ggml_set_name(down, "blk.0.ffn_down_exps.weight");
    ggml_set_name(shexp, "blk.0.ffn_gate_shexp.weight");
    ggml_set_name(gate8, "blk.0.ffn_gate_exps.weight");
    const uint64_t nb2 = (uint64_t) gate->nb[2];
    const uint64_t one = (uint64_t) ggml_nbytes(gate);
    shard_check(nb2 * (uint64_t) n_expert == one, "the fixture tensor splits evenly over its experts",
                std::to_string(nb2) + " x " + std::to_string(n_expert) + " == " + std::to_string(one));

    MoeStreamConfig cfg;
    cfg.enabled = true;
    cfg.cache_mb = 0; // shared-slot path: no LRU, no pin
    cfg.io_threads = 2;
    cfg.o_direct = false;
    // Auto is the engine's own decision: posix in a build without liburing, io_uring where it
    // exists. The same test source then exercises whichever reader this build really has.
    cfg.io_backend = IoBackend::Auto;
    cfg.overlap = false;

    // One run of the real init over a freshly written shard. `expect_ok` decides what is checked;
    // on refusal the observables (no read, no thread, no fd, no fatal) are asserted too.
    auto run = [&](const char * what, uint64_t shard_bytes, uint64_t off0, uint64_t nb, uint64_t tb, bool expect_ok) {
        if (!write_scratch(path, shard_bytes)) {
            shard_check(false, std::string(what) + ": scratch shard written");
            return;
        }
        std::vector<LayerExperts> ls(1);
        ls[0].bound = true;
        ls[0].proj[0].tensor = gate;
        ls[0].proj[0].file_off = off0;
        ls[0].proj[0].nb2 = nb;
        ls[0].proj[0].tensor_bytes = tb;
        ls[0].proj[0].file_idx = 0;
        const int fds0 = open_fds();
        const int thr0 = thread_count();
        const long long syscr0 = io_syscr();
        bool ok = false;
        uint64_t reads = 0;
        long long lookups = 0;
        bool fatal = false;
        {
            ExpertStreamSource src;
            ok = src.init({path}, n_expert, ls, cfg);
            reads = src.stats().read_bytes;
            lookups = src.stats().cache_lookups;
            fatal = src.fatal();
            if (ok) src.shutdown();
        }
        const long long syscr1 = io_syscr();
        const int fds1 = open_fds();
        const int thr1 = thread_count();
        if (expect_ok) {
            shard_check(ok, std::string(what) + ": accepted");
        } else {
            shard_check(!ok, std::string(what) + ": refused");
            shard_check(reads == 0 && lookups == 0, std::string(what) + ": zero expert reads before the refusal",
                        "read_bytes=" + std::to_string(reads) + " lookups=" + std::to_string(lookups));
            shard_check(syscr0 >= 0 && syscr1 >= 0 && syscr1 - syscr0 <= 1,
                        std::string(what) + ": no read syscall issued by the refused init",
                        "syscr delta=" + std::to_string(syscr1 - syscr0));
            shard_check(!fatal, std::string(what) + ": no failed I/O (fatal is unset)");
            shard_check(thr0 == thr1, std::string(what) + ": no I/O thread left behind",
                        std::to_string(thr0) + " -> " + std::to_string(thr1));
        }
        shard_check(fds0 == fds1, std::string(what) + ": no fd leaked or double-closed",
                    std::to_string(fds0) + " -> " + std::to_string(fds1));
    };

    // Test 1: a shard with slack past the last slice.
    run("valid shard with slack", 26500, 0, nb2, one, true);
    // Test 6: the last slice ends exactly at the end of the shard (3 x one = 26,112).
    run("exact boundary", 3 * one, 2 * one, nb2, one, true);
    // Test 2: one byte short of the last slice.
    run("shard one byte too small", 3 * one - 1, 2 * one, nb2, one, false);
    // Test 3: the tensor's offset is past the shard.
    run("offset past the shard", 26500, 26501, nb2, one, false);
    // Test 4: the offset is inside but the slice ends past the shard.
    run("slice end past the shard", 26500, 24000, nb2, one, false);
    // Test 5: values near the 64-bit limit must be refused without wrapping.
    run("offset near UINT64_MAX", 26500, UINT64_MAX - 10, nb2, one, false);
    run("stride near UINT64_MAX", 26500, 0, UINT64_MAX / 4, UINT64_MAX, false);
    // Test 7: the same guard with an 8-expert layout.
    {
        std::vector<LayerExperts> ls(1);
        ls[0].bound = true;
        ls[0].proj[0].tensor = gate8;
        ls[0].proj[0].file_off = 0;
        ls[0].proj[0].nb2 = (uint64_t) gate8->nb[2];
        ls[0].proj[0].tensor_bytes = (uint64_t) ggml_nbytes(gate8);
        ls[0].proj[0].file_idx = 0;
        if (!write_scratch(path, (uint64_t) ggml_nbytes(gate8))) {
            shard_check(false, "multi-expert: scratch shard written");
        } else {
            ExpertStreamSource src;
            const bool ok = src.init({path}, 8, ls, cfg);
            shard_check(ok, "multi-expert layout: accepted");
            if (ok) src.shutdown();
        }
    }
    // Test 8: the shared expert is not a routed expert, by the same discovery the engine runs.
    {
        std::vector<TensorExtent> exts = {{"blk.0.ffn_gate_exps.weight", (uint64_t) gate->ne[2]},
                                          {"blk.0.ffn_up_exps.weight", (uint64_t) up->ne[2]},
                                          {"blk.0.ffn_down_exps.weight", (uint64_t) down->ne[2]},
                                          {"blk.0.ffn_gate_shexp.weight", 0}};
        const ExpertLayout L = discover_expert_layout(exts, n_expert);
        int il = -1;
        shard_check(L.ok && L.n_slots == 3, "shared expert: the routed layout still has three slots");
        shard_check(L.slot_of("blk.0.ffn_gate_shexp.weight", il) == -1, "shared expert: never a routed slot");
    }

    std::remove(path);
    ggml_free(gctx);
    const bool ok = shard_guard_failures == 0;
    std::printf("[%s] shard-guard: %d check(s) failed\n", ok ? "PASS" : "FAIL", shard_guard_failures);
    return ok;
}

// ── aligned O_DIRECT fixture: the io_uring path, where this build has one ──────────────
// The buffered fixture above never creates a ring: FileReader only admits asynchronous reads
// when the open is a direct one (async_allowed = aligned_reads_). This block therefore uses a
// tensor whose per-expert stride is a whole number of pages - Q8_0 2048 x 32 rows = 69,632 B,
// 17 pages - and a shard whose tensor offsets are page multiples too. The ring is observed
// through the project's own test seam: a factory wrapping the REAL io_uring reader, counting
// submissions and completions and forwarding the reader's depth counters.

struct CountingAsync final : AsyncIOReader {
    std::unique_ptr<AsyncIOReader> inner;
    long long submits = 0;
    long long ops = 0;
    long long dones = 0;
    bool available() const override { return inner && inner->available(); }
    bool poisoned() const override { return inner && inner->poisoned(); }
    bool submit(pio::fd_t fd, const AsyncReadOp * o, int n,
                const std::function<void(int, long long)> & done) override {
        ++submits;
        ops += n;
        return inner->submit(fd, o, n, [this, done](int i, long long got) {
            ++dones;
            done(i, got);
        });
    }
    size_t ring_mapping_bytes() const override { return inner ? inner->ring_mapping_bytes() : 0; }
    std::unique_ptr<Ring> take_ring_for_quarantine() override { return inner->take_ring_for_quarantine(); }
    bool pending_snapshot(PendingLedger & out) const override { return inner ? inner->pending_snapshot(out) : false; }
    DepthStats test_depth() const override { return inner ? inner->test_depth() : DepthStats{}; }
};

static std::vector<CountingAsync *> g_counting;

static std::unique_ptr<AsyncIOReader> counting_uring_factory() {
    std::unique_ptr<AsyncIOReader> inner = make_async_io_reader(IoBackend::IoUring);
    if (!inner) return nullptr; // this build has no io_uring reader
    std::unique_ptr<CountingAsync> c(new CountingAsync());
    c->inner = std::move(inner);
    g_counting.push_back(c.get());
    return c;
}

static unsigned char shard_pattern(uint64_t i) { return (unsigned char) ((i * 131u + 7u) & 0xffu); }

static bool write_pattern(const char * path, uint64_t bytes) {
    std::FILE * f = std::fopen(path, "wb");
    if (!f) return false;
    for (uint64_t i = 0; i < bytes; ++i) {
        if (std::fputc(shard_pattern(i), f) == EOF) {
            std::fclose(f);
            return false;
        }
    }
    std::fclose(f);
    return true;
}

static bool odirect_ring_checks() {
    const char * path = "shard-guard-odirect.bin";
    const ggml_init_params ip{ 16u << 20, nullptr, false };
    ggml_context * gctx = ggml_init(ip);
    if (!gctx) {
        shard_check(false, "a ggml context for the aligned tensors");
        return false;
    }
    const int n_expert = 4;
    ggml_tensor * gate = ggml_new_tensor_3d(gctx, GGML_TYPE_Q8_0, 2048, 32, n_expert);
    ggml_tensor * up = ggml_new_tensor_3d(gctx, GGML_TYPE_Q8_0, 2048, 32, n_expert);
    ggml_tensor * down = ggml_new_tensor_3d(gctx, GGML_TYPE_Q8_0, 2048, 32, n_expert);
    ggml_set_name(gate, "blk.0.ffn_gate_exps.weight");
    ggml_set_name(up, "blk.0.ffn_up_exps.weight");
    ggml_set_name(down, "blk.0.ffn_down_exps.weight");
    const uint64_t nb2 = (uint64_t) gate->nb[2];
    const uint64_t one = (uint64_t) ggml_nbytes(gate);

    if (!write_pattern(path, 3 * one)) {
        shard_check(false, "the aligned scratch shard is written");
        return false;
    }

    // 1. O_DIRECT is really in effect on this file, and the stride fits its alignment.
    {
        FileReader r;
        const bool ok = r.open(path, 1, true, (size_t) nb2, IoBackend::Auto);
        shard_check(ok, "the aligned scratch file opens");
        shard_check(ok && r.direct(), "O_DIRECT is in effect on the scratch file (not just requested)");
        shard_check(ok && nb2 % r.align() == 0, "one expert slice is a whole number of direct-alignment units",
                    ok ? std::to_string(nb2) + " % " + std::to_string(r.align()) : "");
        if (ok) {
            std::vector<char> buf(one);
            const long long got = r.read(0, buf.data(), 0, one);
            shard_check(got >= (long long) one, "a direct read of one expert tensor returns its bytes",
                        std::to_string(got));
            bool same = got >= (long long) one;
            for (uint64_t i = 0; same && i < one; ++i) same = (unsigned char) buf[i] == shard_pattern(i);
            shard_check(same, "the direct read's bytes are the file's");
            r.close();
        }
    }

    MoeStreamConfig cfg;
    cfg.enabled = true;
    cfg.cache_mb = 0;
    cfg.io_threads = 1; // lane 0 reads inline: one counter, deterministic
    cfg.o_direct = true;
    cfg.io_backend = IoBackend::Auto;
    cfg.overlap = false;

    auto make_layers = [&]() {
        std::vector<LayerExperts> ls(1);
        ls[0].bound = true;
        ls[0].proj[0] = {gate, 0, nb2, one, 0};
        ls[0].proj[1] = {up, one, nb2, one, 0};
        ls[0].proj[2] = {down, 2 * one, nb2, one, 0};
        return ls;
    };

    FileReader::set_async_io_factory_for_test(&counting_uring_factory);
    g_counting.clear();
    {
        ExpertStreamSource src;
        const bool ok = src.init({path}, n_expert, make_layers(), cfg);
        shard_check(ok, "aligned shard with O_DIRECT: accepted");
        if (ok) {
            const CountingAsync * c = g_counting.empty() ? nullptr : g_counting[0];
            const bool ring = c && c->ring_mapping_bytes() > 0;
            const AsyncIOReader::DepthStats d0 = c ? c->test_depth() : AsyncIOReader::DepthStats{};
            const long long sub0 = c ? c->submits : 0;
            const int32_t ids[1] = {1};
            const bool loaded = src.load_layer(0, ids, 1);
            const AsyncIOReader::DepthStats d1 = c ? c->test_depth() : AsyncIOReader::DepthStats{};
            shard_check(loaded, "one routed expert is loaded through the real source");
            shard_check(src.stats().read_bytes == 3 * nb2, "the read bytes are the three projections' slices",
                        std::to_string(src.stats().read_bytes) + " / " + std::to_string(3 * nb2));
            shard_check(!src.fatal(), "no read error");
            if (ring) {
                shard_check(c->submits > sub0, "the io_uring lane received submissions", std::to_string(c->submits - sub0));
                shard_check(d1.submitted > d0.submitted, "the ring reports submitted requests",
                            std::to_string(d1.submitted - d0.submitted));
                shard_check(d1.completed > d0.completed, "the ring reports completions",
                            std::to_string(d1.completed - d0.completed));
                shard_check(c->dones >= 4, "every submitted op completed", std::to_string(c->dones));
            } else {
                shard_check(true, "ring path NOT RUN in this build (no io_uring reader): valid shard still accepted");
            }
            // The bytes in the rebound tensor are the shard's bytes for expert 1.
            ggml_tensor * projs[3] = {gate, up, down};
            bool same = true;
            for (int p = 0; p < 3 && same; ++p) {
                const char * dst = (const char *) projs[p]->data;
                const uint64_t off = one * (uint64_t) p + nb2; // expert 1 of projection p
                for (uint64_t i = 0; i < nb2 && same; ++i) same = (unsigned char) dst[nb2 + i] == shard_pattern(off + i);
            }
            shard_check(same, "the expert slice in RAM is the shard's bytes at file_off + e*nb2");
            src.shutdown();
        }
    }

    // 2. Refused shards over the same O_DIRECT path: the guard must stop them before any
    //    ring submission, and the ring fd must not leak.
    auto refused = [&](const char * what, uint64_t shard_bytes, uint64_t off) {
        if (!write_pattern(path, shard_bytes)) {
            shard_check(false, std::string(what) + ": scratch shard written");
            return;
        }
        std::vector<LayerExperts> ls(1);
        ls[0].bound = true;
        ls[0].proj[0] = {gate, off, nb2, one, 0};
        g_counting.clear();
        const int fds0 = open_fds();
        bool ok = true;
        uint64_t rb = 0;
        bool fat = false;
        {
            ExpertStreamSource s;
            ok = s.init({path}, n_expert, ls, cfg);
            rb = s.stats().read_bytes;
            fat = s.fatal();
        }
        const int fds1 = open_fds();
        long long subs = 0;
        for (const CountingAsync * c : g_counting) subs += c->submits;
        shard_check(!ok, std::string(what) + ": refused");
        shard_check(rb == 0, std::string(what) + ": zero expert reads before the refusal");
        shard_check(subs == 0, std::string(what) + ": no ring submission for a refused shard",
                    std::to_string(subs));
        shard_check(!fat, std::string(what) + ": no failed I/O");
        shard_check(fds0 == fds1, std::string(what) + ": ring and file fds all closed", std::to_string(fds0) + " -> " +
                                                                                    std::to_string(fds1));
    };
    refused("O_DIRECT shard too small", 64 * 4096, 0);
    refused("O_DIRECT offset past the shard", 3 * one, 3 * one + 4096);
    refused("O_DIRECT slice end past the shard", 3 * one, 3 * one - 4096);
    refused("O_DIRECT offset near UINT64_MAX", 3 * one, UINT64_MAX - 10);

    // 3. Exact boundary again, now aligned: the last slice ends exactly at the shard's end.
    {
        std::vector<LayerExperts> ls(1);
        ls[0].bound = true;
        ls[0].proj[0] = {gate, 0, nb2, one, 0};
        if (!write_pattern(path, one)) {
            shard_check(false, "exact aligned boundary: scratch shard written");
        } else {
            ExpertStreamSource s;
            const bool ok = s.init({path}, n_expert, ls, cfg);
            shard_check(ok, "exact aligned boundary: accepted");
            if (ok) s.shutdown();
        }
    }

    FileReader::set_async_io_factory_for_test(nullptr);
    std::remove(path);
    ggml_free(gctx);
    return true;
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
    for (int i = 2; i < argc; ++i)
        if (std::string(argv[i]) == "--require-hook") require_hook = true;
    // The self-contained shard-guard integration checks need no model and no backend, and run
    // before the model is opened so a refused shard can never be masked by a later gate.
    if (!shard_guard_checks()) return 1;
    if (!odirect_ring_checks()) return 1;
    // The backends come from beside this executable, loaded the way the engine loads them, and the
    // hook is judged on what loaded: asked before any backend is registered, the registry has no
    // CPU device and the answer would be "absent" on every build.
    register_backends();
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

    // G2r — the routing record the planner prices the cache from is the engine's own: replayed
    // through the planner's LRU (bmoe/routing.h) at the run's budget, it must give the hit rate the
    // engine's cache measured, prompt included and decode alone. Bounded by the record's own limit.
    {
        RunResult r = run(streamc);
        const RoutingTrace & rec = r.routing;
        const ReplayCounts rp = replay_lru(rec, (uint64_t) streamc.moe.cache_mb << 20);
        RoutingTrace back;
        std::string perr;
        const bool round = parse_routing_trace(format_routing_trace(rec), back, perr) &&
                           replay_lru(back, (uint64_t) streamc.moe.cache_mb << 20).hits == rp.hits;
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
            pr.text = "The quick brown fox jumps over the lazy dog, and then it runs back home to sleep.";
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
                const double mib = rr.summary.prefill_device_read_mib;
                if (arena_mib_ref < 0.0) arena_mib_ref = mib;
                const bool mib_ok = v.routed ? (mib > 0.0 && mib < arena_mib_ref) : mib == arena_mib_ref;
                if (mib <= 0.0 || !mib_ok || rr.summary.prefill_device_nodes <= 0) {
                    std::printf("[FAIL] %s: the arena read %.3f MiB (expected %.3f), the device computed %lld nodes\n",
                                v.name, mib, arena_mib_ref, rr.summary.prefill_device_nodes);
                    ++fails;
                } else {
                    std::printf("[PASS] %s: the arena read %.3f MiB, the device computed %lld nodes\n", v.name, mib,
                                rr.summary.prefill_device_nodes);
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
            // same distribution, to within the kernels' batch-shape rounding.
            fails += check_close("G18c decide(whole prefill) == perplexity(choices)", pr.choice_logp,
                                 whole[0].choice_logp, 1e-9);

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
                RunConfig cached_s = placed_s;
                cached_s.moe.device_cache_mb = 4;
                std::string s_cached, s_cached_s;
                if (!gen(cached, s_cached, err) || !gen(cached_s, s_cached_s, err)) {
                    std::printf("[FAIL] G25 a device cache run failed: %s\n", err.c_str());
                    ++fails;
                } else {
                    fails += check("G25a device cache over resident experts == resident experts", s_placed, s_cached);
                    fails += check("G25b device cache over streamed experts == resident experts", s_placed, s_cached_s);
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

#ifdef BMOE_TEST_SEAMS
    // ── G27: failure injection through Session's test-only async-reader seam (Issue #13) ─────────
    // The real FileReader and ExpertStreamSource run; only the completion ring of lane 0 is the
    // fake above. a) serves every read and the answer must be the plain run's. b) returns EIO on
    // the first read of a decode under --overlap, where a compute thread is waiting on that
    // expert, and the decode must come back as a clear error, bounded, with no token committed.
    {
        const GgufOffsets off = read_gguf_offsets(model.c_str());
        const bool qwen3moe_layout = off.ok && off.off_by_name.count("blk.0.ffn_gate_exps.weight") &&
                                    !off.off_by_name.count("blk.0.ffn_gate_up_exps.weight");
        // The seam hands the fake to shard 0's lane 0 (expert_stream_source.cpp init). A split
        // model whose first shard carries no expert data would never reach it, so this gate runs
        // on the single-file fixture only; the shard-0 limit is recorded in the delivery report.
        const bool single_shard = off.ok && off.shard_paths.size() == 1;
        if (!qwen3moe_layout || !single_shard) {
            std::printf("[SKIP] G27 async-reader injection: %s\n",
                        !qwen3moe_layout ? "this fixture is not the qwen3moe expert layout"
                                         : "this fixture is split across shards, and the seam injects shard 0's lane 0 only");
        } else {
            RunConfig inj = stream0;
            inj.moe.io_threads = 1; // every read on lane 0, the injected one
            inj.n_predict = 8;     // the reference run and the injected request decode the same width
            std::string ref_out;
            if (!gen(inj, ref_out, err)) {
                std::fprintf(stderr, "G27 reference run failed: %s\n", err.c_str());
                return 2;
            }
            auto seen = std::make_shared<AsyncInjection>();
            std::string open_err;
            std::unique_ptr<Session> s =
                Session::open(session_config_from(inj), open_err, nullptr, nullptr, nullptr,
                              std::unique_ptr<AsyncIOReader>(new InjectingAsyncReader(seen, model)));
            if (!s) {
                std::printf("[FAIL] G27a session open with the injected reader: %s\n", open_err.c_str());
                ++fails;
            } else {
                GenerateRequest q;
                q.prompt = inj.prompt;
                q.n_predict = inj.n_predict;
                q.clear_kv = true;
                RunResult r;
                const bool bounded = run_bounded(*s, q, 120, r);
                long long submits = 0, ops = 0, bytes = 0;
                bool bad_fd = false, bad_range = false, bad_bytes = false;
                std::string detail;
                {
                    std::lock_guard<std::mutex> lk(seen->mu);
                    submits = seen->submits;
                    ops = seen->ops;
                    bytes = seen->bytes;
                    bad_fd = seen->bad_fd_size;
                    bad_range = seen->bad_range;
                    bad_bytes = seen->bad_bytes;
                    detail = seen->detail;
                }
                const bool used = submits > 0 && ops > 0 && bytes > 0;
                if (!bounded || !r.ok || !used || bad_fd || bad_range || bad_bytes || r.generated_text != ref_out) {
                    std::printf("[FAIL] G27a injected reader: run %s, fake used %s (%lld submits, %lld ops, %lld bytes), "
                                "range %s, bytes %s, fd %s, output %s%s%s\n",
                                r.ok ? "ok" : "failed", used ? "yes" : "NO", submits, ops, bytes,
                                bad_range ? "BAD" : "ok", bad_bytes ? "BAD" : "ok", bad_fd ? "BAD" : "ok",
                                r.generated_text == ref_out ? "identical" : "DIFFERS", detail.empty() ? "" : ", ",
                                detail.c_str());
                    if (!r.ok) std::printf("       the run's error: %s\n", r.error.c_str());
                    ++fails;
                } else {
                    std::printf("[PASS] G27a injected reader served the expert reads (%lld submits, %lld ops, %lld bytes) "
                                "and the answer is the plain run's\n",
                                submits, ops, bytes);
                }
                s.reset();
                if (seen.use_count() != 1) {
                    std::printf("[FAIL] G27a the session did not release the injected reader (use_count %ld)\n",
                                (long) seen.use_count());
                    ++fails;
                }
            }

            if (!have_hook) {
                std::printf("[SKIP] G27b EIO injection (the CPU backend here has no expert-ready hook)\n");
            } else {
                RunConfig over = stream0;
                over.moe.overlap = true;
                over.moe.io_threads = 1; // the injected lane is the only lane
                over.moe.cache_mb = 0;
                auto fail_seen = std::make_shared<AsyncInjection>();
                std::string fail_err;
                std::unique_ptr<Session> fs =
                    Session::open(session_config_from(over), fail_err, nullptr, nullptr, nullptr,
                                  std::unique_ptr<AsyncIOReader>(new InjectingAsyncReader(fail_seen, model)));
                if (!fs) {
                    std::printf("[FAIL] G27b session open under --overlap: %s\n", fail_err.c_str());
                    ++fails;
                } else {
                    GenerateRequest q;
                    q.prompt = over.prompt;
                    q.n_predict = 16;
                    q.clear_kv = true;
                    // Arm EIO from the first emitted token: the reads that follow belong to a
                    // decode, where --overlap leaves a compute thread waiting on the expert.
                    // Arming earlier would fail the prefill instead, a different path.
                    auto emitted = std::make_shared<std::atomic<int>>(0);
                    const auto arm = [fail_seen, emitted](const TokenMetrics &) {
                        emitted->fetch_add(1);
                        std::lock_guard<std::mutex> lk(fail_seen->mu);
                        fail_seen->armed = true;
                        fail_seen->cv.notify_all();
                    };
                    {
                        struct Fin {
                            std::mutex mu;
                            std::condition_variable cv;
                            bool done = false;
                            RunResult r;
                        };
                        auto fin = std::make_shared<Fin>();
                        std::thread th([&fs, q, fin, arm] {
                            RunResult r = fs->generate(q, arm);
                            {
                                std::lock_guard<std::mutex> lk(fin->mu);
                                fin->r = std::move(r);
                                fin->done = true;
                            }
                            fin->cv.notify_all();
                        });
                        bool saw_failure = false;
                        {
                            std::unique_lock<std::mutex> lk(fail_seen->mu);
                            saw_failure =
                                fail_seen->cv.wait_for(lk, std::chrono::seconds(60), [&] { return fail_seen->failed; });
                        }
                        bool finished = false;
                        RunResult rf;
                        {
                            std::unique_lock<std::mutex> lk(fin->mu);
                            finished = fin->cv.wait_for(lk, std::chrono::seconds(60), [&] { return fin->done; });
                            if (finished) rf = fin->r;
                        }
                        if (!finished) {
                            std::printf("[FAIL] G27b the decode did not return within 60 s of the injected EIO\n");
                            std::fflush(stdout);
                            std::_Exit(2);
                        }
                        th.join();
                        const bool named = rf.error.find("expert stream I/O failed during overlap decode") != std::string::npos;
                        const int committed = emitted->load();
                        const bool clean = !rf.ok && committed == 1; // only the token whose callback armed it
                        if (!saw_failure || !named || !clean) {
                            std::printf("[FAIL] G27b EIO: fake failed %s, decode error %s (\"%s\"), %d token(s) committed\n",
                                        saw_failure ? "yes" : "NO", named ? "named" : "NOT named",
                                        rf.error.c_str(), committed);
                            ++fails;
                        } else {
                            std::printf("[PASS] G27b EIO reached ExpertStreamSource, the waiting decode returned \"%s\" "
                                        "in bounded time, and no token was committed after the failure\n",
                                        rf.error.c_str());
                        }
                        // fatal_ is a member of the source, not of one request: a session that hit a
                        // fatal stream error must not serve the next generate as if nothing happened.
                        RunResult r2;
                        const bool second = run_bounded(*fs, q, 120, r2);
                        if (!second || r2.ok) {
                            std::printf("[FAIL] G27b the session served another request after a fatal stream error\n");
                            ++fails;
                        } else {
                            std::printf("[PASS] G27b the next request on the same session fails too (\"%s\"): fatal_ is "
                                        "the source's, not a request's\n",
                                        r2.error.c_str());
                        }
                        // Ready State and fatal_ are internal. What the public surface shows is the
                        // error above and the one token committed before the failure; the source
                        // study is in the report.
                        std::printf("[NOTE] G27b Ready State is not observable from the public API; the consumer-visible "
                                    "result is checked instead (error + no token after the failure).\n");
                    }
                }
            }

            // G27c - EIO before the consumer waits: armed before the request, so the first expert
            // read of the prefill fails. The prefill path must name it and commit no token.
            if (!have_hook) {
                std::printf("[SKIP] G27c EIO during prefill (the CPU backend here has no expert-ready hook)\n");
            } else {
                RunConfig over = stream0;
                over.moe.overlap = true;
                over.moe.io_threads = 1;
                over.moe.cache_mb = 0;
                auto in = std::make_shared<AsyncInjection>();
                {
                    std::lock_guard<std::mutex> lk(in->mu);
                    in->armed = true;
                }
                std::string e;
                std::unique_ptr<Session> s =
                    Session::open(session_config_from(over), e, nullptr, nullptr, nullptr,
                                  std::unique_ptr<AsyncIOReader>(new InjectingAsyncReader(in, model)));
                if (!s) {
                    std::printf("[FAIL] G27c session open: %s\n", e.c_str());
                    ++fails;
                } else {
                    GenerateRequest q;
                    q.prompt = over.prompt;
                    q.n_predict = 8;
                    q.clear_kv = true;
                    std::atomic<int> emitted{0};
                    RunResult r;
                    const bool bounded = run_bounded(*s, q, 120, r, [&](const TokenMetrics &) { emitted.fetch_add(1); });
                    const bool named = r.error.find("expert stream I/O failed during overlap prefill") != std::string::npos;
                    if (!bounded || r.ok || !named || emitted.load() != 0) {
                        std::printf("[FAIL] G27c prefill EIO: run %s, error \"%s\", %d token(s)\n", r.ok ? "ok" : "failed",
                                    r.error.c_str(), emitted.load());
                        ++fails;
                    } else {
                        std::printf("[PASS] G27c prefill EIO returned \"%s\" and committed no token\n", r.error.c_str());
                    }
                }
            }

            // G27d - EIO after partial data: the first op completes short (FileReader copies what
            // arrived), the second fails. The half-written expert must not become a token.
            if (!have_hook) {
                std::printf("[SKIP] G27d partial-then-EIO (the CPU backend here has no expert-ready hook)\n");
            } else {
                RunConfig over = stream0;
                over.moe.overlap = true;
                over.moe.io_threads = 1;
                over.moe.cache_mb = 0;
                auto in = std::make_shared<AsyncInjection>();
                in->partial_then_fail = true;
                std::string e;
                std::unique_ptr<Session> s =
                    Session::open(session_config_from(over), e, nullptr, nullptr, nullptr,
                                  std::unique_ptr<AsyncIOReader>(new InjectingAsyncReader(in, model)));
                if (!s) {
                    std::printf("[FAIL] G27d session open: %s\n", e.c_str());
                    ++fails;
                } else {
                    GenerateRequest q;
                    q.prompt = over.prompt;
                    q.n_predict = 16;
                    q.clear_kv = true;
                    std::atomic<int> emitted{0};
                    const auto on_token = [in, &emitted](const TokenMetrics &) {
                        emitted.fetch_add(1);
                        std::lock_guard<std::mutex> lk(in->mu);
                        in->armed = true;
                    };
                    RunResult r;
                    const bool bounded = run_bounded(*s, q, 120, r, on_token);
                    const bool named = r.error.find("overlap decode") != std::string::npos;
                    const bool clean = !r.ok && emitted.load() == 1; // only the token whose callback armed it
                    if (!bounded || !named || !clean) {
                        std::printf("[FAIL] G27d partial-then-EIO: run %s, error \"%s\", %d token(s)\n", r.ok ? "ok" : "failed",
                                    r.error.c_str(), emitted.load());
                        ++fails;
                    } else {
                        std::printf("[PASS] G27d a short completion followed by EIO returned \"%s\" and committed no "
                                    "token after it\n",
                                    r.error.c_str());
                    }
                }
            }

            // G27e - a new session after a failed one: fatal_ is per source, not process-global.
            {
                std::string e;
                std::unique_ptr<Session> s = Session::open(session_config_from(inj), e);
                if (!s) {
                    std::printf("[FAIL] G27e session open after a failed one: %s\n", e.c_str());
                    ++fails;
                } else {
                    GenerateRequest q;
                    q.prompt = inj.prompt;
                    q.n_predict = inj.n_predict;
                    q.clear_kv = true;
                    RunResult r;
                    const bool bounded = run_bounded(*s, q, 120, r);
                    if (!bounded || !r.ok || r.generated_text != ref_out) {
                        std::printf("[FAIL] G27e a new session after a failed one: run %s%s\n", r.ok ? "ok" : "failed",
                                    r.ok ? ", output DIFFERS" : "");
                        ++fails;
                    } else {
                        std::printf("[PASS] G27e a new session after a failed one decodes normally\n");
                    }
                }
            }
        }
    }
#endif // BMOE_TEST_SEAMS

    if (fails == 0) std::printf("\nall MoE byte-identity gates passed\n");
    return fails == 0 ? 0 : 1;
}
