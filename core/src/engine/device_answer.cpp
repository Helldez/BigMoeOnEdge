#include "device_answer.h"

#include "context_close.h"
#include "knob_trial.h"
#include "prefill_support.h"
#include "../util/clock.h"
#include "../util/stats.h"

#include "common.h"

#include <algorithm>
#include <chrono>
#include <cstring>
#include <functional>
#include <limits>
#include <memory>
#include <utility>

namespace bmoe::detail {

namespace {

constexpr const char * k_probe_text =
    "The river runs past the old mill and under the stone bridge before it reaches the town. In the "
    "morning the market opens on the square, and people come from the villages to sell bread, cheese "
    "and vegetables. Children walk to school along the canal, and the baker has been awake since four. "
    "By noon the square is full, the church bell rings twelve times, and the cafes put their chairs "
    "out in the sun. In the afternoon the farmers drive home, the stalls are folded away, and the town "
    "becomes quiet again until the evening, when the lights come on along the water.";

// Decode `probe` on `c` from an empty memory as the pieces `widths` name, in order, and copy out the
// rows compared: of each piece `rows_of(width)` positions spread over it, its last included. False
// where a decode failed.
bool decode_probe(llama_context * c,
                  const std::vector<llama_token> & probe,
                  const std::vector<int> & widths,
                  int n_vocab,
                  std::vector<float> & rows) {
    rows.clear();
    int widest = 1;
    for (int w : widths)
        widest = std::max(widest, w);
    llama_memory_clear(llama_get_memory(c), true);
    llama_batch b = llama_batch_init(widest, 0, 1);
    bool ok = true;
    int pos = 0;
    for (size_t p = 0; ok && p < widths.size(); ++p) {
        const int w = widths[p];
        const int n_rows = answer_rows_of(w);
        batch_fill(b, probe.data() + pos, w, pos, /*all_logits*/ false);
        b.logits[w - 1] = 0;
        std::vector<int> at((size_t) n_rows);
        for (int r = 0; r < n_rows; ++r) {
            at[(size_t) r] = (int) ((int64_t) (r + 1) * w / n_rows) - 1;
            b.logits[at[(size_t) r]] = 1;
        }
        ok = llama_decode(c, b) == 0;
        for (size_t r = 0; ok && r < at.size(); ++r) {
            const float * row = llama_get_logits_ith(c, at[r]);
            ok = row != nullptr;
            if (ok) rows.insert(rows.end(), row, row + n_vocab);
        }
        pos += w;
    }
    llama_synchronize(c);
    llama_batch_free(b);
    llama_memory_clear(llama_get_memory(c), true);
    return ok;
}

// The median seconds `c` takes to decode one token alone, over k_answer_timed_tokens of `probe` after
// a short prefix: an answer's own graph, on a memory that already holds a context. 0 where the context
// has no room for them or a decode failed. Leaves the memory empty.
double time_tokens(llama_context * c, const std::vector<llama_token> & probe) {
    const int prefix = k_answer_timed_prefix, n = k_answer_timed_tokens;
    if ((int) probe.size() < prefix + n || (int) llama_n_ctx(c) < prefix + n || (int) llama_n_batch(c) < prefix)
        return 0.0;
    llama_memory_clear(llama_get_memory(c), true);
    llama_batch b = llama_batch_init(prefix, 0, 1);
    batch_fill(b, probe.data(), prefix, 0, /*all_logits*/ false);
    bool ok = llama_decode(c, b) == 0;
    llama_synchronize(c);
    std::vector<double> step;
    for (int i = 0; ok && i < n; ++i) {
        batch_fill(b, probe.data() + prefix + i, 1, prefix + i, /*all_logits*/ true);
        const auto t0 = std::chrono::steady_clock::now();
        ok = llama_decode(c, b) == 0;
        llama_synchronize(c);
        if (ok) step.push_back(clock::seconds_since(t0));
    }
    llama_batch_free(b);
    llama_memory_clear(llama_get_memory(c), true);
    if (!ok || step.empty()) return 0.0;
    return stats::upper_median(std::move(step));
}

// The seconds `c` takes to compute one graph `width` tokens of `probe` wide from an empty memory, as a
// prompt's graph is computed: only its last row's logits asked for. A device's decode returns once the
// graph is queued, so what was queued before it is waited for first, and the graph itself to its end.
// 0 where the context cannot take that width or the decode failed. Leaves the memory empty.
double time_prompt(llama_context * c, const std::vector<llama_token> & probe, int width) {
    if (width <= 0 || (int) probe.size() < width || (int) llama_n_ctx(c) < width || (int) llama_n_batch(c) < width ||
        (int) llama_n_ubatch(c) < width)
        return 0.0;
    llama_memory_clear(llama_get_memory(c), true);
    llama_batch b = llama_batch_init(width, 0, 1);
    batch_fill(b, probe.data(), width, 0, /*all_logits*/ false);
    llama_synchronize(c);
    const auto t0 = std::chrono::steady_clock::now();
    const bool ok = llama_decode(c, b) == 0;
    llama_synchronize(c);
    const double s = clock::seconds_since(t0);
    llama_batch_free(b);
    llama_memory_clear(llama_get_memory(c), true);
    return ok ? s : 0.0;
}

// The prompt side's climb (answer_prompt_widths): each width timed on the cores and then on the
// device, the widest reached kept in `a`, until one more width cannot change which side is ahead
// (prompt_ranking_settled, by the margin the two sides are weighed with). The reference is made as
// wide as each width needs (AnswerReference::open); where that or a timing fails the climb ends on the
// last width both sides were timed at.
void time_prompt_climb(DeviceAnswer & a,
                       llama_context * placed,
                       AnswerReference & ref,
                       int n_ctx,
                       const std::vector<llama_token> & probe,
                       const std::vector<int> & widths) {
    const double margin = KnobTrialPolicy{}.min_win;
    double previous = 0.0;
    for (int w : widths) {
        llama_context * host = ref.open(std::max(n_ctx, w), w);
        if (!host) return;
        const double host_s = time_prompt(host, probe, w);
        const double device_s = host_s > 0.0 ? time_prompt(placed, probe, w) : 0.0;
        if (!(host_s > 0.0) || !(device_s > 0.0)) return;
        a.prompt_width = w;
        a.host_prompt_s = host_s;
        a.device_prompt_s = device_s;
        ++a.prompt_steps;
        const double ratio = device_s / host_s;
        if (prompt_ranking_settled(previous, ratio, margin)) return;
        previous = ratio;
    }
}

SideRates rates_of(double token_s, double prompt_s, int prompt_width) {
    SideRates r;
    if (token_s > 0.0) r.decode_tps = 1.0 / token_s;
    if (prompt_s > 0.0 && prompt_width > 0) r.prompt_tps = (double) prompt_width / prompt_s;
    return r;
}

} // namespace

SideRates answer_device_rates(const DeviceAnswer & a) {
    return rates_of(a.device_token_s, a.device_prompt_s, a.prompt_width);
}

SideRates answer_host_rates(const DeviceAnswer & a) {
    return rates_of(a.host_token_s, a.host_prompt_s, a.prompt_width);
}

AnswerWeighing weigh_answer_sides(const DeviceAnswer & a, double prompt_per_token, double margin) {
    const SideWeighing s = weigh_sides(answer_device_rates(a), answer_host_rates(a), prompt_per_token, margin);
    AnswerWeighing w;
    if (!s.weighed) return w;
    w.device_request_s = s.device_s;
    w.cores_request_s = s.cores_s;
    // dt:open.answer.weigh
    w.side = s.cores_sooner ? AnswerSide::Cores : AnswerSide::Device;
    return w;
}

std::vector<int> answer_prompt_widths(int n_ctx, int n_ubatch) {
    const int widest = std::min(n_ctx, n_ubatch);
    std::vector<int> widths;
    if (widest <= k_answer_narrow_max) return widths;
    for (int w = std::min(k_answer_wide_tokens, widest); w < widest; w *= 2)
        widths.push_back(w);
    widths.push_back(widest);
    return widths;
}

bool prompt_ranking_settled(double previous, double ratio, double margin) {
    if (!(previous > 0.0) || !(ratio > 0.0)) return false;
    const double m = 1.0 + std::max(margin, 0.0);
    // ratio > 1: the cores are ahead, and the device gains where the ratio falls; ratio <= 1 the
    // other way round. Settled unless the side behind gained by more than the margin.
    return ratio > 1.0 ? !(ratio * m < previous) : !(ratio > previous * m);
}

std::vector<llama_token> answer_probe_tokens(const llama_vocab * vocab, int want) {
    const std::vector<llama_token> toks = common_tokenize(vocab, k_probe_text, /*add_special*/ true,
                                                          /*parse_special*/ false);
    const int nt = (int) toks.size();
    if (nt <= 1 || want < 1) return {};
    // Repeat the text (without its leading special token) until the probe is as wide as asked.
    const int body = toks[0] == llama_vocab_bos(vocab) ? 1 : 0;
    std::vector<llama_token> probe(toks.begin(), toks.begin() + nt);
    while ((int) probe.size() < want)
        probe.insert(probe.end(), toks.begin() + body, toks.begin() + nt);
    probe.resize((size_t) want);
    return probe;
}

int answer_rows_of(int width) {
    return width <= k_answer_narrow_max ? 1 : std::min(width, k_answer_rows);
}

std::vector<int> answer_piece_widths(int n_ctx, int n_batch) {
    std::vector<int> widths;
    int used = 0;
    for (int w = 1; w <= k_answer_narrow_max && used + w <= n_ctx && w <= n_batch; ++w) {
        widths.push_back(w);
        used += w;
    }
    const int wide = std::min({k_answer_wide_tokens, n_ctx - used, n_batch});
    if (wide > k_answer_narrow_max) widths.push_back(wide);
    return widths;
}

AnswerReference held_answer_reference(std::function<llama_model *()> load_model,
                                      std::function<void(llama_context *)> on_context,
                                      ggml_type type_k,
                                      ggml_type type_v,
                                      int n_threads,
                                      int n_threads_batch) {
    struct Held {
        std::function<llama_model *()> load;
        llama_model * model = nullptr;
        llama_context * ctx = nullptr;
    };
    auto h = std::make_shared<Held>();
    h->load = std::move(load_model);
    AnswerReference ref;
    ref.open = [h, on_context, type_k, type_v, n_threads, n_threads_batch](int n_ctx, int width) -> llama_context * {
        if (h->ctx && (int) llama_n_ctx(h->ctx) >= n_ctx && (int) llama_n_ubatch(h->ctx) >= width) return h->ctx;
        close_contexts({h->ctx});
        h->ctx = nullptr;
        if (!h->model) h->model = h->load ? h->load() : nullptr;
        if (!h->model) return nullptr;
        llama_context_params cp = llama_context_default_params();
        cp.n_ctx = (uint32_t) n_ctx;
        cp.n_batch = (uint32_t) width;
        cp.n_ubatch = cp.n_batch;
        cp.type_k = type_k;
        cp.type_v = type_v;
        cp.swa_full = false;
        cp.op_offload = false;
        cp.n_outputs_max = (uint32_t) k_answer_rows;
        h->ctx = llama_init_from_model(h->model, cp);
        if (h->ctx) llama_set_n_threads(h->ctx, n_threads, n_threads_batch);
        if (h->ctx && on_context) on_context(h->ctx);
        return h->ctx;
    };
    ref.close = [h] {
        close_contexts({h->ctx});
        if (h->model) llama_model_free(h->model);
        h->ctx = nullptr;
        h->model = nullptr;
    };
    return ref;
}

DeviceAnswer check_device_answer(llama_context * placed, AnswerReference & ref, bool test_differs, bool timed) {
    DeviceAnswer a;
    const llama_model * model = llama_get_model(placed);
    const llama_vocab * vocab = llama_model_get_vocab(model);
    const int n_vocab = llama_vocab_n_tokens(vocab);

    const std::vector<int> widths = answer_piece_widths((int) llama_n_ctx(placed), (int) llama_n_batch(placed));
    int n = 0;
    for (int w : widths)
        n += w;
    // Without the wide piece the way a prompt runs was not compared, and that is half the question.
    if (widths.empty() || widths.back() <= k_answer_narrow_max) {
        a.unchecked = "the context is too narrow for a sequence to compare";
        return a;
    }
    // The widths the prompt side may be timed at, up to the session's own; the probe is as long as the
    // widest of them, and the reference is widened only as the climb reaches a width.
    const std::vector<int> prompt_widths =
        timed ? answer_prompt_widths((int) llama_n_ctx(placed), (int) llama_n_ubatch(placed)) : std::vector<int>{};
    const int prompt_widest = prompt_widths.empty() ? 0 : prompt_widths.back();
    const std::vector<llama_token> probe =
        answer_probe_tokens(vocab, std::max({n, prompt_widest, k_answer_timed_prefix + k_answer_timed_tokens}));
    if (probe.empty()) {
        a.unchecked = "the sequence it is compared on does not tokenize";
        return a;
    }
    a.tokens = n;
    a.pieces = (int) widths.size();
    a.wide = widths.back();

    // The placement first: where it cannot even decode, no reference is opened to say so.
    std::vector<float> dev_rows, host_rows;
    auto t0 = std::chrono::steady_clock::now();
    const bool dev_ok = decode_probe(placed, probe, widths, n_vocab, dev_rows);
    a.device_s = clock::seconds_since(t0);
    if (!dev_ok) {
        a.unchecked = "the sequence could not be decoded on the device";
        return a;
    }

    // Graphs as wide as the wide piece, over a context that holds the sequence and the timed tokens:
    // the reference is a few graphs and is gone before the session serves.
    const int ref_ctx = std::max(n, k_answer_timed_prefix + k_answer_timed_tokens);
    t0 = std::chrono::steady_clock::now();
    const int open_width = ref.open_widest_first ? std::max(a.wide, prompt_widest) : a.wide;
    llama_context * hc = ref.open(std::max(ref_ctx, ref.open_widest_first ? prompt_widest : 0), open_width);
    bool host_ok = hc != nullptr;
    if (hc) host_ok = decode_probe(hc, probe, widths, n_vocab, host_rows);
    a.host_s = clock::seconds_since(t0);
    if (!host_ok || host_rows.size() != dev_rows.size()) {
        if (ref.close) ref.close();
        a.reference_failed = true;
        a.unchecked = hc ? "the sequence could not be decoded on the cores for the reference"
                         : "the reference could not be opened on the cores";
        return a;
    }

    const int rows = (int) (dev_rows.size() / (size_t) n_vocab);
    for (int r = 0; r < rows; ++r) {
        float * d = dev_rows.data() + (size_t) r * (size_t) n_vocab;
        if (test_differs && n_vocab > 1) std::rotate(d, d + 1, d + n_vocab);
        a.agreement.add(host_rows.data() + (size_t) r * (size_t) n_vocab, d, n_vocab);
    }
    // dt:open.answer.verdict
    a.verdict = a.agreement.matches() ? DeviceAnswer::Verdict::Confirmed : DeviceAnswer::Verdict::Differs;
    // A device lost on the last piece leaves rows nobody computed, and its next graph is what fails: a word
    // kept against a device is about its answers, not about one it was lost under.
    // dt:open.answer.lost
    if (a.verdict == DeviceAnswer::Verdict::Differs && !decode_probe(placed, probe, widths, n_vocab, dev_rows)) {
        a.verdict = DeviceAnswer::Verdict::Unchecked;
        a.unchecked = "the device failed while the sequence was decoded on it";
    }
    // Timed once the answers matched, while the reference is still open: a device that does not
    // compute the model is not a side, and its speed is nobody's question. The cores first, so the
    // device's turn is the one nearer the moment the session starts serving from it.
    // The pieces before it already ran every narrow width and a wide one on both sides, so the
    // kernels are loaded and the weights read when the clock starts.
    if (timed && a.verdict == DeviceAnswer::Verdict::Confirmed) {
        a.host_token_s = time_tokens(hc, probe);
        a.device_token_s = time_tokens(placed, probe);
        time_prompt_climb(a, placed, ref, ref_ctx, probe, prompt_widths);
    }
    if (ref.close) ref.close();
    return a;
}

SessionConfig
answer_reference_config(SessionConfig host, int n_ctx, int width, KvCacheType type_k, KvCacheType type_v) {
    SessionConfig c = std::move(host);
    c.fallback.reset();
    c.mmproj.clear();
    c.spec = SpecConfig{};
    c.prefill = PrefillDeviceConfig{};
    c.trial = KnobTrialConfig{};
    c.decide = DecideConfig{};
    c.n_ctx = n_ctx;
    c.n_batch = width;
    c.n_ubatch = width;
    c.ctx_checkpoints = 0;
    c.cache_type_k = type_k;
    c.cache_type_v = type_v;
    c.moe.cache_mb = 0;
    c.moe.cache_auto = false;
    c.moe.dense_weights = DenseWeightsMode::Mmap;
    return c;
}

SessionConfig on_cores(SessionConfig cfg) {
    return held_on_cores(std::move(cfg));
}

} // namespace bmoe::detail
