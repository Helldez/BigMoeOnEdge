// Device memory as a tier of the expert cache: the experts used most held on the device that computes
// them fastest, against the capacity fitter's whole layers. See planner.cpp for how the rules are read.

#include "planning.h"

namespace bmoe {
namespace plan_rules {
namespace {

// Whether every device the fitter put layers on can hold a cache of experts and compute them there,
// and the slowest of them at the experts, which bounds the rest. Nullptr, with the reason, where a
// device cannot or its rate is unmeasured.
// The layers' split among the cards and the device cache's budget, decided together. llama.cpp hands
// each card a share of one `moe_cache_size` pro rata to the layers the plan's split gives it, whatever
// the card has free (its MoE cache splits the budget by the tensor split). So a budget summed over the
// cards and a split left as the fitter made it disagree: the fitter fills a card with whole layers'
// experts, and once the cache sends them to the host, the room they leave is on that card while the
// budget follows the layer counts. Two 16 GB cards: the fitter's 6 whole layers on the first and 38
// dense-only ones on the second, the first card's share 6/44 of the budget, 10 GB of it left empty.
//
// Under the cache a card holds its layers' dense part and context and its share of the budget. Its
// room for those is what it had free beyond the fitter's projection, plus the experts the fitter put
// on it, plus the dense part and context of its own layers. Each card's share per layer is then its
// room over its layers less one layer's dense part, and the budget is the tightest card's share times
// the layers: highest when every card has layers in proportion to its room. The fitter's split is
// kept unless the proportional one gives a larger budget. A layer's dense part and context are taken
// as the model's average; the experts the fitter put on the devices are counted exactly in total and
// shared among the cards by how many of those layers each held. One card is its own split: its budget
// is what it had free plus the experts the fitter gave it.
struct TierSplit {
    std::vector<std::pair<std::string, uint32_t>> split; // the split to load with; the fitter's when kept
    uint64_t budget = 0;
    bool resplit = false; // the split differs from the fitter's
};

TierSplit device_tier_split(const Placement & pl, const ModelProfile & m, uint64_t on_devices) {
    TierSplit out;
    out.split = pl.device_split;
    uint64_t spare_sum = 0;
    for (const auto & sp : pl.device_spare)
        spare_sum += sp.second;
    if (pl.device_split.size() <= 1 || m.offload_layers() == 0) {
        out.budget = on_devices + spare_sum;
        return out;
    }
    const LayerSlots ls = layer_slots(pl.n_gpu_layers, m);
    const uint32_t slots = ls.count();
    const uint32_t n_slot = ls.n_layer;
    const auto is_moe = [&](uint32_t il) {
        return m.moe_layers.empty() || std::find(m.moe_layers.begin(), m.moe_layers.end(), il) != m.moe_layers.end();
    };
    const auto experts_home = [&](uint32_t il) {
        return std::find(pl.host_expert_layers.begin(), pl.host_expert_layers.end(), il) != pl.host_expert_layers.end();
    };
    // `tail` is the slots past the blocks a card holds (the head's and the output's): they stay
    // where the fitter put them, so a new split gives them back to the same card.
    struct Card {
        uint32_t layers = 0, whole = 0, tail = 0;
        uint64_t spare = 0;
        double room = 0.0;
    };
    std::vector<Card> cards(pl.device_split.size());
    uint32_t at = ls.first_device_slot(), n_layers = 0, n_whole = 0;
    for (size_t i = 0; i < pl.device_split.size(); ++i) {
        Card & c = cards[i];
        for (const auto & sp : pl.device_spare)
            if (sp.first == pl.device_split[i].first) c.spare = sp.second;
        for (uint32_t k = 0; k < pl.device_split[i].second && at < slots; ++k, ++at) {
            if (at >= n_slot) {
                ++c.tail;
                continue;
            }
            ++c.layers;
            if (is_moe(at) && !experts_home(at)) ++c.whole;
        }
        n_layers += c.layers;
        n_whole += c.whole;
    }
    if (n_layers == 0) {
        out.budget = on_devices + spare_sum;
        return out;
    }
    // A layer's dense part and context. The split is contiguous from the first device slot, so a
    // split names exactly which layers each card holds, and where the file's per-layer bytes are known
    // a card is charged the layers it takes on and credited the ones it gives up, byte for byte: on
    // one 106B MoE model's layer 0 is twice the average. The context is the model's average per layer. Where
    // the per-layer bytes are unknown, a layer a card takes on is charged the file's largest dense
    // layer, since llama.cpp loads it before any cache is made and a load past the card's memory has
    // nothing to fall back on; a layer a card gives up is credited the average, since a cache past a
    // card's memory is made smaller by the session (create_contexts) rather than failing the load.
    const double kv_per_layer = (double) pl.device_context_bytes / (double) n_slot;
    const double dense_per_layer = (double) (m.group(WeightGroup::Attention).bytes +
                                             m.group(WeightGroup::DenseFfn).bytes + m.group(WeightGroup::Other).bytes) /
                                       (double) n_slot +
                                   kv_per_layer;
    const double dense_bound = std::max(dense_per_layer, (double) m.largest_layer_dense_bytes + kv_per_layer);
    const uint32_t first = ls.first_device_slot();
    const bool exact = m.layer_dense_bytes.size() >= n_slot;
    // The dense part and context of layers [from, from + n), the output's slot not among them.
    const auto dense_of = [&](uint32_t from, uint32_t n) {
        double b = 0.0;
        for (uint32_t il = from; il < from + n && il < n_slot; ++il)
            b += (double) m.layer_dense_bytes[il] + kv_per_layer;
        return b;
    };
    // What each card holds for the cache today, beside the layers the fitter gave it.
    for (Card & c : cards)
        c.room = (double) c.spare + (n_whole ? (double) on_devices * c.whole / n_whole : 0.0);
    // The budget a split of the layers lets every card take its share of; 0 where a card cannot hold
    // the layers it takes on.
    const auto budget_of = [&](const std::vector<uint32_t> & n) {
        double b = -1.0;
        uint32_t was = first, now = first; // where each card's layers start, before and after
        for (size_t i = 0; i < cards.size(); ++i) {
            const uint32_t had = cards[i].layers;
            double charge = 0.0;
            if (exact)
                charge = dense_of(now, n[i]) - dense_of(was, had);
            else {
                const double moved = (double) n[i] - (double) had;
                charge = moved > 0 ? moved * dense_bound : moved * dense_per_layer;
            }
            was += had;
            now += n[i];
            if (n[i] == 0) continue;
            const double left = cards[i].room - charge;
            const double share = left <= 0.0 ? 0.0 : left * (double) n_layers / (double) n[i];
            b = b < 0.0 ? share : std::min(b, share);
        }
        return b < 0.0 ? 0.0 : b;
    };
    std::vector<uint32_t> kept(cards.size()), even(cards.size(), 0);
    // Layers in proportion to each card's whole room under the cache (what it holds for the cache and
    // its layers' dense part), the remainder to the largest fractions.
    double room_sum = 0.0;
    std::vector<double> whole_room(cards.size());
    for (size_t i = 0; i < cards.size(); ++i) {
        kept[i] = cards[i].layers;
        whole_room[i] = cards[i].room + dense_per_layer * cards[i].layers;
        room_sum += whole_room[i];
    }
    std::vector<std::pair<double, size_t>> frac;
    uint32_t given = 0;
    for (size_t i = 0; i < cards.size(); ++i) {
        const double want = room_sum > 0.0 ? (double) n_layers * whole_room[i] / room_sum : 0.0;
        even[i] = (uint32_t) std::floor(want);
        given += even[i];
        frac.push_back({want - (double) even[i], i});
    }
    std::sort(frac.begin(), frac.end(), [](const auto & a, const auto & b) { return a.first > b.first; });
    for (size_t k = 0; given < n_layers && k < frac.size(); ++k, ++given)
        ++even[frac[k].second];
    // From the better of the two, one layer at a time between any two cards while the budget grows:
    // the charges are not symmetric, so the proportional split is a start, not the answer.
    const double b_kept = budget_of(kept);
    double b_even = budget_of(even);
    if (b_kept > b_even) {
        even = kept;
        b_even = b_kept;
    }
    for (bool moved = true; moved;) {
        moved = false;
        for (size_t from = 0; from < cards.size() && !moved; ++from)
            for (size_t to = 0; to < cards.size() && !moved; ++to) {
                if (from == to || even[from] == 0) continue;
                std::vector<uint32_t> n = even;
                --n[from];
                ++n[to];
                const double b = budget_of(n);
                if (b > b_even) {
                    even = n;
                    b_even = b;
                    moved = true;
                }
            }
    }
    // Rounded down to a MiB, and never more than the cards had: free beyond the fitter's projection
    // and the experts it gave them.
    const auto cap = [&](double b) {
        return std::min<uint64_t>((uint64_t) b, on_devices + spare_sum) & ~(uint64_t) 0xFFFFF;
    };
    out.budget = cap(b_kept);
    if (b_even > b_kept && even != kept) {
        out.budget = cap(b_even);
        out.resplit = true;
        out.split.clear();
        for (size_t i = 0; i < cards.size(); ++i)
            if (even[i] + cards[i].tail > 0) out.split.emplace_back(pl.device_split[i].first, even[i] + cards[i].tail);
    }
    return out;
}
} // namespace

const ComputeDevice * device_tier_device(const Planning & s, std::string & why) {
    const ComputeDevice * worst = nullptr;
    for (const ComputeDevice & d : s.hw.devices) {
        if (d.is_cpu || d.usable == Tri::No) continue;
        if (!d.has_own_memory()) continue; // a shared pool has no second tier to fill
        if (d.runs_expert_op != Tri::Yes) {
            why = d.name + (d.runs_expert_op == Tri::No
                                ? " does not execute this model's expert matmul on its own layout"
                                : " was not asked whether it executes this model's expert matmul");
            return nullptr;
        }
        if (!d.computes_cached_experts()) {
            why = d.name + " does not execute this model's expert matmul over the slots of a cache";
            return nullptr;
        }
        if (d.identity_ok == Tri::No) {
            why = d.name + " computes this model's expert matmul too far from the exact result";
            return nullptr;
        }
        if (expert_rates(s.hw, d).device <= 0.0) {
            why = "what " + d.name + " computes the experts at is unmeasured";
            return nullptr;
        }
        if (!worst || expert_rates(s.hw, d).device < expert_rates(s.hw, *worst).device) worst = &d;
    }
    if (!worst) why = "no device here has memory of its own";
    return worst;
}

namespace {

// Whether a device cache is the question at all: a fitted placement of an MoE model with every layer's
// dense part on the devices and some experts left on the host, nothing the caller placed, and a name for
// the experts. False, with the note where one is owed, otherwise.
bool device_tier_eligible(Planning & s) {
    const Placement & pl = s.placement;
    const ModelProfile & m = s.model;
    // dt:plan.tier
    if (!pl.fitted || pl.n_gpu_layers <= 0 || !m.is_moe || m.n_moe_layer == 0) return false;
    // the caller placed it; the fitter's or theirs stands
    if (any_pinned(s.req, {"device-cache-mb", "gpu-layers", "tensor-overrides"})) return false;
    // The cache computes the experts on the device, and overlap waits for them inside the CPU's own
    // matmul: a caller who asked for overlap keeps the fitter's placement, and overlap they did not
    // ask for (a front-end's default) is turned off below where the cache is armed.
    if (s.req.is_pinned("overlap") && s.p.config.moe.overlap) return false;
    // The dense part of every layer must already be on the devices: it is read by every token, so it
    // has the first claim on the fast memory, and the fitter gives it that claim before any expert.
    // A layer whose dense part is left on the host would cross to reach a cache on the device.
    // llama.cpp fills its slots (LayerSlots) from the top, the output first, so the first block is
    // the last to reach a device, which is the count choose_graph_width calls short too.
    const LayerSlots every = layer_slots(pl.n_gpu_layers, m);
    if (!every.every_block_on_device()) {
        s.note("device-cache-mb", "0", Source::Derived,
               "Not every layer's dense part fits on the device: no cache of experts there.",
               "the capacity fitter put " + u64s((uint64_t) every.on_device) + " of " + u64s(every.count()) +
                   " layers on the devices, so some dense parts are on the host, and a cache would leave them there");
        return false;
    }
    if (s.host_layers == 0) return false;             // every expert on the devices: the model fits there
    if (pl.all_expert_patterns.empty()) return false; // no adapter said how to name them
    return true;
}

// What a device cache may take: the fitter's experts on the devices and what it left free under one
// more whole layer (device_tier_split), less what is held beside the model, a typed draft and what the device kept
// after a context on an earlier load; and the account of it the rationale quotes.
struct TierBudget {
    TierSplit tier;
    uint64_t on_devices = 0, beside = 0, draft = 0, budget = 0;
    std::string held;
};

// What the run holds beside the model, in the words of a rationale.
std::string beside_name(const ModelProfile & m) {
    return m.adapter_bytes == 0     ? "the projector"
           : m.projector_bytes == 0 ? "the LoRA adapter"
                                    : "the projector and the LoRA adapter";
}

// What the backend of the cards holding the layers takes for itself in a pass as wide as the graph
// (ComputeDevice::pass_work_at), in bytes of the whole cache: each card needs its own, and gives it up
// from its share of the cache. The width is the one the free memory was read beside, held to the widest a
// device is planned at. 0 where no device measured it.
uint64_t pass_work_bytes(const Planning & s) {
    const Placement & pl = s.placement;
    uint32_t width = pl.compute_width > 0 ? pl.compute_width : (uint32_t) s.p.config.graph_width();
    if (s.pol.ubatch_max_device > 0) width = std::min(width, std::max(s.pol.ubatch_max_device, s.pol.ubatch_min));
    uint64_t most = 0;
    for (const ComputeDevice & d : s.hw.devices) {
        if (d.is_cpu || d.usable == Tri::No || !d.has_own_memory()) continue;
        const bool holds =
            pl.device_split.empty() || std::any_of(pl.device_split.begin(), pl.device_split.end(),
                                                   [&](const auto & e) { return e.first == d.name && e.second > 0; });
        if (holds) most = std::max(most, cache_for_one_card(pl, d.name, d.pass_work_at(width)));
    }
    return most;
}

TierBudget device_tier_budget(Planning & s) {
    const Placement & pl = s.placement;
    const ModelProfile & m = s.model;
    const uint64_t on_devices = m.expert_bytes > s.host_expert_bytes ? m.expert_bytes - s.host_expert_bytes : 0;
    // The cache is not bound to the fitter's granularity: it takes the experts' bytes AND what the
    // fitter left free under one more whole layer, which on a small card is everything past the dense
    // part. The same budget as the RAM cache's: what the memory can hold, floored at one token cycle.
    const TierSplit tier = device_tier_split(pl, m, on_devices);
    // What is held beside the model is on this device too (every layer is). The fitter reserved its room before
    // placing layers (Placement::device_beside_bytes, already off the spare and in the device's
    // bytes); whatever it did not reserve - a placement made without the fitter - comes off what the
    // card has before the cache does. Where the card's memory is the host's it is charged there.
    const uint64_t unreserved = m.beside_bytes() - std::min(m.beside_bytes(), pl.device_beside_bytes);
    const uint64_t beside = s.p.config.device_use != DeviceUse::CpuOnly && !devices_share_host_memory(s.hw)
                                ? std::min(tier.budget, unreserved)
                                : 0;
    // A draft typed for this run opens beside the target on this device: charged before the cache is
    // sized, where the device's memory is its own (where it is the host's, the host's ledger holds it).
    const uint64_t draft =
        !devices_share_host_memory(s.hw)
            ? std::min(tier.budget - beside, draft_device_bytes(s.p.config, m, pl, s.p.config.spec.draft_max, 0))
            : 0;
    // What the backend takes for itself, left free too: a later allocation of the run finds it missing
    // otherwise. Two parts, both paid: what a pass as wide as the graph takes while it is computed (the
    // probe's, read with the backend open), and what the device kept after a context was freed on an earlier
    // load (MeasuredKnobs::device_pool_residue_mb), which outlives the first. On a 12 GB card the probe read
    // 190 MiB and the loads 60, and a run grew by 258; a cache that left only the 60 ended the process on the
    // first 8192-token pass of a prompt.
    // The session is told the second alone (device_cache_headroom_mb): it reads that part again on this load
    // and leaves what the plan did not, which is all of it on a first load.
    const uint64_t room = devices_share_host_memory(s.hw) ? 0 : tier.budget - beside - draft;
    const uint64_t kept = std::min(room, (uint64_t) (std::max(0.0, m.knobs.device_pool_residue_mb) * units::kMiBf));
    const uint64_t work = std::min(room - kept, pass_work_bytes(s));
    const uint64_t residue = kept + work;
    const std::string residue_of =
        work > 0 ? " the backend takes there while it computes" : " the device kept after a context on an earlier load";
    if (kept > 0) s.p.config.moe.device_cache_headroom_mb = (int) mib(kept);
    const uint64_t budget = tier.budget - beside - draft - residue;
    // What the budget holds beyond the fitter's experts, for the rationale.
    const uint64_t spare = tier.budget > on_devices ? tier.budget - on_devices : 0;
    const std::string held =
        tier.budget >= on_devices
            ? mib_text(budget) + " (" + u64s(mib(on_devices)) + " the capacity fitter gave " +
                  u64s(s.n_moe_layer - s.host_layers) + " of " + u64s(s.n_moe_layer) + " layers' experts, " +
                  (beside > 0 ? "less " + beside_name(m) + "'s " + mib_text(beside) + ", " : "") +
                  (draft > 0 ? "less the draft's " + mib_text(draft) + ", " : "") +
                  (residue > 0 ? "less the " + mib_text(residue) + residue_of + ", " : "") + u64s(mib(spare)) +
                  " it left free under one more whole layer)"
            : mib_text(budget) + " (what every card can take its share of, by its layers, of the " +
                  u64s(mib(on_devices)) + " the capacity fitter gave " + u64s(s.n_moe_layer - s.host_layers) + " of " +
                  u64s(s.n_moe_layer) + " layers' experts and what it left free" +
                  (beside > 0 ? ", less " + beside_name(m) + "'s " + mib_text(beside) : "") +
                  (draft > 0 ? ", less the draft's " + mib_text(draft) : "") +
                  (residue > 0 ? ", less the " + mib_text(residue) + residue_of : "") + ")";
    return {tier, on_devices, beside, draft, budget, held};
}

// Decided by calculation, and corrected by what the loads served here measured
// (MeasuredKnobs::device_cache_tps). The rule above says the device is the faster processor, which
// is necessary and not sufficient: every miss of the cache crosses the link before the device
// computes it, and where the cache holds a small part of the experts on a slow link that is the
// whole token. Measured on two 24 GB cards over PCIe 3, a 355B model: a cache of a tenth of its
// experts decoded at 1.6 tok/s where the fitter's placement did 3.9; on a 12 GB card over PCIe 4
// the cache won 17.5 to 9.9. So both sides are priced from this machine's probed rates: the cache
// with its misses uploaded at the hit rate its size reaches (device_cache_decode_seconds), the
// fitter's placement from its ceiling, which has no miss to pay (fitter_decode_ceiling), at the
// part of it such a placement reaches (PlannerPolicy::fitter_ceiling_realized). A load
// serves the side priced faster and times its own decode as it serves; a side measured stands at
// its measurement, and the other takes over only where its price, or its own measurement, is past
// that by the margin. No load is opened to try a side: the load-time calibration that did reopened
// the model once per side before the first answer, 609 s to ready against 126 s on two 16 GB cards,
// and a side tried on a served load cost that whole session its rate (37 tok/s against 68).
bool device_tier_priced(Planning & s, const ComputeDevice & dev, uint64_t budget, char (&nums)[1536]) {
    const ModelProfile & m = s.model;
    const MeasuredKnobs & mk = s.model.knobs;
    const std::string margin = margin_pct(s);
    // Where the caller armed a draft, each side is read at what its drafting loads decoded.
    const double cache_timed = tier_side_tps(s.p.config, s.req, mk, true);
    const double fitter_timed = tier_side_tps(s.p.config, s.req, mk, false);
    // Each side's compute, and what its host's experts wait on flash for where they stream. With
    // the cache every expert is the host's; the fitter's placement leaves it the layers it did.
    const double cache_compute = device_cache_decode_seconds(s, dev, budget);
    const double cache_s =
        cache_compute > 0.0 ? cache_compute + host_expert_flash_seconds(s, m.expert_bytes, expert_share_at(m, budget))
                            : 0.0;
    const double cache_priced = cache_s > 0.0 ? 1.0 / cache_s : 0.0;
    // The fitter's placement's compute at the part of its ceiling such a placement was measured to
    // reach; its flash reads are not part of that ceiling and are added whole.
    const double ceiling = fitter_decode_ceiling(s) * (double) s.pol.fitter_ceiling_realized;
    const double fitter_priced =
        ceiling > 0.0 ? 1.0 / (1.0 / ceiling + host_expert_flash_seconds(s, s.host_expert_bytes, 0.0)) : 0.0;
    // Each side at its measurement where a load timed it, at its price otherwise.
    const double cache_at = cache_timed > 0.0 ? cache_timed : cache_priced;
    const double fitter_at = fitter_timed > 0.0 ? fitter_timed : fitter_priced;
    char sides[320];
    std::snprintf(sides, sizeof(sides),
                  "%.2f tok/s with a device cache (%s) against %.2f with the fitter's "
                  "placement (%s)",
                  cache_at, cache_timed > 0.0 ? "measured on a load here" : "priced from the probed rates", fitter_at,
                  fitter_timed > 0.0 ? "measured on a load here" : "priced from its ceiling at the probed rates");
    // The cache is the side in force wherever the device is the faster processor: the fitter's
    // placement takes over only past it by the margin, or where a cache could not be opened here; a
    // price is not a reason to leave it on a few percent, and a side with no price and no
    // measurement decides nothing (challenger_wins). Both are weighed on a request of this
    // machine's mix, its prompt at each side's rate where loads here served prompts on both
    // (MeasuredKnobs::device_cache_prompt_tps): a cache computes a wide pass from the host's
    // experts, so it can decode as fast as the fitter's placement and compute a prompt slower. On a
    // rented 16 GB card with a 35B MoE model the cache decoded 52 tok/s against the fitter's 56.8 and
    // computed a 4612-token prompt at 1252 tok/s, where the fitter's placement had computed it at 1896.
    const RequestMix mix = request_mix(s, 0);
    // The prompt counts only where both sides' prompt rates were measured on prompts alike in
    // length (prompt_lengths_alike); otherwise the decode decides, and no load is opened to time one.
    const RequestCosts rc =
        request_costs(side_rates(cache_at, mk.device_cache_prompt_tps, mk.device_cache_prompt_at),
                      side_rates(fitter_at, mk.no_device_cache_prompt_tps, mk.no_device_cache_prompt_at),
                      mix.prompt_per_token(), mix.prompt);
    const std::string weighed = weighed_words(rc, mix, "from a device cache", mk.device_cache_prompt_tps,
                                              "with the fitter's placement", mk.no_device_cache_prompt_tps);
    const bool fitter_wins =
        challenger_wins({rc.in_force_s, lost(mk.device_cache_unviable)},
                        {rc.challenger_s, lost(mk.no_device_cache_unviable)}, (double) s.pol.min_backend_win);
    // dt:plan.tier.measured
    if (fitter_wins && lost(mk.device_cache_unviable)) {
        s.note("device-cache-mb", "0", Source::Measured,
               "The experts stay where the fitter put them: a device cache could not be opened here.",
               std::string(nums) + "; loads with a device cache failed on this machine, so the fitter's "
                                   "placement stands");
        return false;
    }
    if (fitter_wins) {
        if (fitter_timed <= 0.0) s.p.config.trial.device_tier = 0; // served, and timed as it serves
        const bool measured = fitter_timed > 0.0;
        s.note("device-cache-mb", "0", measured ? Source::Measured : Source::Derived,
               rc.prompts ? "The experts stay where the fitter put them: on this machine that serves a "
                            "request faster than a device cache."
                          : "The experts stay where the fitter put them: on this machine that decodes faster "
                            "than a device cache.",
               std::string(nums) + "; " + sides + weighed + ", past the " + margin + " margin" +
                   (measured ? "" : "; this load times its own decode as it serves"));
        return false;
    }
    if (lost(mk.no_device_cache_unviable))
        std::snprintf(nums + std::strlen(nums), sizeof(nums) - std::strlen(nums),
                      "; loads with the fitter's placement failed on this machine, so the cache stands");
    else if (cache_at > 0.0 && fitter_at > 0.0)
        std::snprintf(nums + std::strlen(nums), sizeof(nums) - std::strlen(nums), "; %s%s, not past the %s margin",
                      sides, weighed.c_str(), margin.c_str());
    if (cache_timed <= 0.0) s.p.config.trial.device_tier = 1; // served, and timed as it serves
    return true;
}

// Every layer's experts back to the host and the device's room to the cache, its split and the
// overlap it leaves nothing to hide.
void arm_device_tier(Planning & s, const ComputeDevice & dev, const TierBudget & b, const char * nums) {
    Placement & pl = s.placement;
    const ModelProfile & m = s.model;
    const TierSplit & tier = b.tier;
    const uint64_t on_devices = b.on_devices, beside = b.beside, draft = b.draft, budget = b.budget;
    // Every layer's experts back to the host, where the streamer or the resident set serves them, and
    // the bytes the fitter gave them, with what it left free, become the cache. The regime and the
    // ledger below see the host holding the whole expert set, which is now what it holds.
    pl.host_expert_layers = m.moe_layers;
    if (pl.host_expert_layers.empty())
        for (uint32_t il = 0; il < m.offload_layers(); ++il)
            pl.host_expert_layers.push_back(il);
    pl.override_patterns = pl.all_expert_patterns;
    // dt:plan.tier.arm
    if (tier.resplit) {
        const auto list = [](const std::vector<std::pair<std::string, uint32_t>> & v) {
            std::string out;
            for (const auto & e : v)
                out += (out.empty() ? "" : ", ") + e.first + " " + u64s(e.second);
            return out;
        };
        s.note("device-split", list(tier.split), Source::Derived,
               "The layers are spread over the cards by the room each has beside the expert cache.",
               "llama.cpp hands each card a share of the cache's budget by its layers, so the split follows each "
               "card's room under the cache (what it had free, the experts the fitter put on it, and its layers' "
               "dense part and context): " +
                   list(tier.split) + " in place of the fitter's " + list(pl.device_split) +
                   ", so every card can take its share of " + mib_text(budget) +
                   "; each layer a card takes on is charged the file's largest dense layer and its "
                   "context, since it is loaded before the cache and a card it overfills cannot fall back");
        pl.device_split = tier.split;
    }
    pl.device_bytes = pl.device_bytes > on_devices ? pl.device_bytes - on_devices : 0;
    pl.device_bytes += beside; // the part the fitter had not reserved is the device's all the same
    pl.device_bytes += draft;  // and the draft's, which opens beside the target
    s.host_layers = s.n_moe_layer;
    s.host_expert_bytes = m.expert_bytes;
    // A draft file the run names (the MTP head's, or a drafter) is placed after the graph's width is
    // settled, on any side (place_draft_file): where it lands on this card its bytes come out of this
    // cache by the price, and the cache's line is rewritten there.
    const uint64_t cache_bytes = budget;
    s.p.config.moe.device_cache_mb = (int) mib(cache_bytes);
    // A front-end's own default overlap (the server arms it wherever the hook is available) waits for
    // the experts inside the CPU's matmul, which no longer computes them: the session refuses the pair,
    // and a server left with both failed every load. A caller who asked for it never reaches here.
    const MoeStreamConfig & moe = s.p.config.moe;
    if (moe.overlap || moe.io_two_wave || s.p.config.trial.overlap) overlap_yields_to_device_cache(s.p, dev.name);
    s.note("device-cache-mb", u64s(mib(cache_bytes)), Source::Measured,
           "A " + size_brief(cache_bytes) + " cache of the most used experts on " + dev.name +
               ", in place of whole layers' experts.",
           std::string("the experts used most live on the processor that computes them fastest, as the RAM "
                       "cache holds what flash would read: ") +
               nums + "; a miss is uploaded from the host");
}

} // namespace

void choose_device_tier(Planning & s) {
    if (!device_tier_eligible(s)) return;
    const TierBudget b = device_tier_budget(s);
    if (b.budget == 0) return;
    const ModelProfile & m = s.model;
    const uint64_t budget = b.budget;
    const std::string & held = b.held;
    std::string why;
    const ComputeDevice * dev = device_tier_device(s, why);
    // The host and the device on the same experiment: the model's own expert block where both were
    // measured on it. The synthetic GEMV overstated a 48-core host's expert rate six times over.
    const RatePair rates = dev ? expert_rates(s.hw, *dev) : RatePair{};
    if (!dev || rates.host <= 0.0) {
        s.note("device-cache-mb", "0", dev ? Source::Unprobed : Source::Derived,
               "The device holds whole layers' experts, not a cache of the most used ones.",
               "a cache of experts on the device could hold " + held + ", but " +
                   (dev ? std::string("the host's own expert rate is unmeasured") : why));
        return;
    }
    // Below one token cycle an LRU evicts an expert before the same token needs it again: the cache
    // costs its memory and returns no hits. The RAM cache's floor, for the same reason.
    if (budget < m.token_cycle_bytes) {
        s.note("device-cache-mb", "0", Source::Derived,
               "The device has less room than one token's experts: it keeps the fitter's whole layers.",
               "a cache of experts on " + dev->name + " could hold " + held + ", under this model's token cycle of " +
                   mib_text(m.token_cycle_bytes) +
                   ", below which a cache evicts an expert before the same token "
                   "needs it again");
        return;
    }
    const double share = expert_share_at(m, budget);
    char nums[1536];
    std::snprintf(nums, sizeof(nums),
                  "%s computes this model's experts at %.0f GiB/s against the host's %.0f%s; a cache of %s "
                  "serves %.0f%% of a token's routed bytes (%s)",
                  dev->name.c_str(), rates.device, rates.host,
                  rates.real_layer ? ", both measured on this model's own expert block" : "", held.c_str(),
                  100.0 * share, expert_share_source(m));
    // dt:plan.tier.rates
    if (rates.device <= rates.host * (1.0 + (double) s.pol.min_backend_win)) {
        s.note("device-cache-mb", "0", Source::Measured,
               "The host computes the experts as fast as the device: they stay where the fitter put them.",
               std::string(nums) + ", inside the " + margin_pct(s) +
                   " margin of each other, so the fastest processor is not the device and nothing moves");
        return;
    }
    if (!device_tier_priced(s, *dev, budget, nums)) return;
    arm_device_tier(s, *dev, b, nums);
}
} // namespace plan_rules

} // namespace bmoe
