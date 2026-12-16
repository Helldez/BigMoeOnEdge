// Does a model open on devices answer as the same file does on the cores?
//
// A plan lets a device through on probes that each compute a part of a model in isolation: a
// synthetic matmul, one layer's matrices. None of them is the model's output, and a device can pass
// every one and still not compute a given model (KnobTrialConfig::answer_device has the measurement).
// The only instrument that sees the whole model is the model: this decodes one short fixed sequence
// on the placement as it was opened and on a host-only instance of the same file, and compares the
// next-token rows with the criterion a prefill device is confirmed by (logit_agreement.h).
//
// Both of a backend's paths are in the sequence: most of it goes through as one graph, the way a
// prompt does, and the last tokens one at a time, the way an answer is decoded. A backend's batched
// kernel is not its one-token path, and a model served from a device runs both there.
//
// Nothing here knows which device, backend, architecture or quantization it is looking at: it takes a
// context whose model has layers on devices, and a way to open the same file with none.
#pragma once

#include "bmoe/config.h"
#include "bmoe/serving_side.h"
#include "bmoe/session.h"
#include "logit_agreement.h"

#include "ggml.h"
#include "llama.h"

#include <functional>
#include <string>
#include <vector>

namespace bmoe::detail {

// What is decoded, and how much of it is compared. A backend picks its kernels by a graph's width, and
// where it changes kernel is its own business (one for a single token, others for a few, another for
// many), so the sequence goes through at every width from one token to `k_answer_narrow_max` and then
// once as wide as the prefill device's confirmation: the widths a session's own graphs take, from an
// answer's tokens and a short prompt's to a long prompt's. The narrow pieces come first, so a width
// that computes wrongly also leaves its wrong state in the cache every later piece reads. Of each
// piece the rows a session's graph of that width returns are compared: the last of a narrow one, and
// of the wide one as many as the output head's bound allows (PrefillDeviceConfig::verify_rows).
constexpr int k_answer_narrow_max = 8;
constexpr int k_answer_wide_tokens = PrefillDeviceConfig::verify_tokens;
constexpr int k_answer_rows = PrefillDeviceConfig::verify_rows;
// The tokens each side is then timed on, one at a time, as an answer is decoded: enough for a median
// that the first steps' warm-up (a backend's kernels compiled, pages read) does not decide.
constexpr int k_answer_timed_tokens = 16;
// The tokens in memory before the timed ones, so they attend to a context and not to nothing.
constexpr int k_answer_timed_prefix = 8;
// The pieces' widths in order, for a context of `n_ctx` tokens taking `n_batch` a call.
std::vector<int> answer_piece_widths(int n_ctx, int n_batch);
// Rows compared of a piece `width` tokens wide.
int answer_rows_of(int width);

// The prompt side is timed apart from the pieces, because a side's prompt rate depends on the width a
// graph is computed at and the two sides' rates move apart with it: a processor with wide parallel
// units pays a graph's fixed cost (dispatch, a pass over the weights) once per graph, so its cost per
// token keeps falling as the graph widens, while the cores reach their rate a few dozen tokens wide.
// Timed at the confirmation's width, one integrated GPU ran a prompt at 0.56x its cores' rate and the
// model was sent to them; as wide as its prompts ran (468 to 2048 tokens) it ran them at 1.4x to 1.7x.
//
// A request's prompt is computed in graphs as wide as the session's (llama_n_ubatch), so that is the
// widest width that speaks for it, and timing it there outright costs a first load a whole graph of
// it on each side: 19 s on the cores alone for a 4B dense model 512 wide. So the widths are climbed
// instead (answer_prompt_widths), from the confirmation's, doubling, and the climb stops once one more
// step cannot change which side is ahead (prompt_ranking_settled): where the side ahead is also the
// side the widening favours, a wider graph only widens its lead. Only where the side behind is
// catching up by more than the margin is the next width timed, up to the session's own.
//
// The widths a session whose context holds `n_ctx` tokens and whose graphs take `n_ubatch` a call may
// be timed at: the confirmation's width (k_answer_wide_tokens), doubling, the last one the session's
// own; empty where that is no wider than the narrow pieces, which time no prompt.
std::vector<int> answer_prompt_widths(int n_ctx, int n_ubatch);
// Whether the climb stops after a width at which the device took `ratio` times the cores' seconds per
// prompt token, the width before it having taken `previous` (0 at the first width, which says nothing
// about where the ranking is going). It goes on only where the side behind gained on the side ahead
// by more than `margin` (a fraction) over that step.
bool prompt_ranking_settled(double previous, double ratio, double margin);

// The fixed sequence a device is checked on, `want` tokens of it: ordinary prose through the model's
// own tokenizer, repeated to the width asked. Prose, so the model's next-token choices are confident
// in most rows and a device that computes the same model agrees with the host on them; a device whose
// numerics break the model agrees on almost none. Empty where the text does not tokenize.
std::vector<llama_token> answer_probe_tokens(const llama_vocab * vocab, int want);

struct DeviceAnswer {
    enum class Verdict { Unchecked, Differs, Confirmed };
    Verdict verdict = Verdict::Unchecked;
    std::string unchecked; // why nothing was compared, where nothing was
    LogitAgreement agreement;
    int tokens = 0;        // the sequence decoded on each side
    int pieces = 0;        // the graphs it went through as
    int wide = 0;          // the widest of them
    double device_s = 0.0; // the sequence on the placement
    double host_s = 0.0;   // the reference: its model opened, the sequence decoded
    // The two sides' speed on this model, where the check was asked to time them (`timed`): the median
    // seconds of a token decoded alone, and the seconds one graph `prompt_width` tokens wide took, the
    // widest the climb reached (answer_prompt_widths) over `prompt_steps` widths. 0 where not timed,
    // or where that side's timed decode failed. The comparison is the model's own, on the memory, the
    // kernels and the threads the session will serve with, which no probe of a part of a model is.
    double device_token_s = 0.0, host_token_s = 0.0;
    // The check could not run because the reference failed (opened or decoded), not the device: the
    // device's side says nothing against it.
    bool reference_failed = false;
    int prompt_width = 0, prompt_steps = 0;
    double device_prompt_s = 0.0, host_prompt_s = 0.0;
};

// Each side's rates as the check timed them (0 where not timed): what the load weighs and what it
// records for the plans after it, so both decide on the same measurement.
SideRates answer_device_rates(const DeviceAnswer & a);
SideRates answer_host_rates(const DeviceAnswer & a);

// Which side serves a request sooner, by the check's own timing: weigh_sides (bmoe/serving_side.h)
// over the two sides' rates, the placement being the side in force. Unweighed where either side's
// decode was not timed; the prompt counts only where both sides' prompt was.
enum class AnswerSide { Unweighed, Device, Cores };
struct AnswerWeighing {
    AnswerSide side = AnswerSide::Unweighed;
    double device_request_s = 0.0, cores_request_s = 0.0; // per decoded token, its share of the prompt included
};
AnswerWeighing weigh_answer_sides(const DeviceAnswer & a, double prompt_per_token, double margin);

// The reference the placement is compared with: the side that would serve this model instead of the
// device (RunConfig::fallback, else the same configuration on the cores), opened the way that side
// serves it, which only the session knows how to spell. `open` returns a context over it that takes
// graphs `width` tokens wide and holds `n_ctx` tokens, opening the reference on first use and making
// it again where a wider graph is asked for than the one it has (a context's compute buffers grow
// with its width, beside the placement's, so it is only as wide as the check has reached); the
// reference owns what it returns, and a later call may free what an earlier one returned. nullptr
// where it cannot be opened. `close` frees everything it opened; the check calls it before it returns.
struct AnswerReference {
    std::function<llama_context *(int n_ctx, int width)> open;
    std::function<void()> close;
    // Widening this reference reopens all of it (a streamed reference is a whole session), so the
    // check opens it once as wide as the prompt climb may reach instead of at each width.
    bool open_widest_first = false;
};

// A reference held on the cores: the same file loaded with no layer on any device (`load_model`,
// which the check owns once it returns a model), and contexts made on it with the placement's cache
// types and threads, so the two sides differ in where they compute and in nothing else. `on_context`
// is handed each context made, for what the session puts on its own (a LoRA adapter).
AnswerReference held_answer_reference(std::function<llama_model *()> load_model,
                                      std::function<void(llama_context *)> on_context,
                                      ggml_type type_k,
                                      ggml_type type_v,
                                      int n_threads,
                                      int n_threads_batch);

// Compare `placed` (a context over a model with layers on devices) with the reference. Leaves
// `placed` with an empty memory and nothing of the reference alive. `test_differs`
// (KnobTrialConfig::test_answer_differs) shifts the placement's rows by one token before comparing.
// `timed`: also time each side (DeviceAnswer::device_token_s and the rest), once its answers matched.
DeviceAnswer check_device_answer(llama_context * placed, AnswerReference & ref, bool test_differs, bool timed = false);

// The configuration a streamed reference is opened with: `host` (the configuration that would serve
// instead of the device) as it reads and computes the model, and nothing of it that would outlive
// the check or take memory the placement holds. The check is a few graphs on a context `n_ctx` tokens
// long and `width` wide, so the reference keeps no expert cache (its graphs read each other's experts
// too seldom for one to pay) and leaves its dense weights mapped (read where the graph asks, in pages
// the system may take back), and it opens no draft, projector, prefill device or trial, has no other
// part to fall back to, and holds the placement's cache types, so the two sides differ in where they
// compute and in nothing else.
SessionConfig answer_reference_config(SessionConfig host, int n_ctx, int width, KvCacheType type_k, KvCacheType type_v);

// The configuration a session reopens with where a device's answers were not confirmed: the same one,
// with no layer on any device and no device in the room, and the load's timed side (if the device was
// one) now the cores'.
SessionConfig on_cores(SessionConfig cfg);

} // namespace bmoe::detail
