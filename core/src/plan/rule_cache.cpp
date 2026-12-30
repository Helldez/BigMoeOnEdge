// The ledger settled: what the cache is given, what it may lock, and the budget lines (KV, context
// checkpoints) said beside it. See planner.cpp for how the rules are read.

#include "planning.h"

namespace bmoe {
namespace plan_rules {

namespace {

// The allocation as it reads with the dense set held as ordinary memory: the same bytes, the same
// compute, no longer locked. The ranking priced a pinned lane and a resident one alike per token.
void unpin_dense(Allocation & a) {
    a.dense_pinned = false;
    for (int i = 0; i < (int) WeightGroup::count; ++i) {
        GroupPlacement & g = a.at((WeightGroup) i);
        if (g.lane != Lane::Pinned) continue;
        g.lane = Lane::Resident;
        const std::string pinned = "pinned";
        if (g.reason.compare(0, pinned.size(), pinned) == 0) g.reason = "resident" + g.reason.substr(pinned.size());
    }
    Ledger & l = a.ledger;
    l.locked = 0;
    for (LedgerRow & r : l.rows) {
        if (r.kind == LedgerKind::Dense) r.locked = false;
        if (r.locked && !r.in_turn) l.locked += r.bytes;
    }
}

} // namespace

// The dense candidate, settled by the ledger.
void settle_dense_pin(Planning & s, bool pin_candidate, const Allocation & alloc, const AllocationInputs & ai) {
    if (!pin_candidate) return;
    const uint64_t dense_pending = s.p.dense_pending_bytes;
    // A plan that holds more than it may has to find the difference somewhere. Ordinary memory can be
    // compressed or reclaimed from this run; pinned memory cannot, so the system takes it from
    // everything else, down to what keeps the phone itself running. On a 12 GB phone a plan held
    // 5.6 GiB with 5.5 free, the dense set pinned among it, and the phone restarted while the model
    // loaded (#927). Past the ceiling, the dense set is held as ordinary memory: slower under pressure,
    // and never a weight the machine cannot give back.
    const Ledger & ledger = s.p.allocation.ledger;
    // dt:plan.dense.over
    if (alloc.dense_pinned && ledger.held > ledger.holdable_cap && !s.req.is_pinned("dense-weights")) {
        unpin_dense(s.p.allocation);
        s.p.config.moe.dense_weights = DenseWeightsMode::Anonymous;
        s.note("dense-weights", dense_weights_mode_name(DenseWeightsMode::Anonymous), Source::Derived,
               "Dense weights are copied into RAM, not pinned: this run is over the memory it may use.",
               "the " + mib_text(dense_pending) + " dense set fits in the " + mib_text(ai.lockable_bytes) +
                   " this process may hold reclaim-exempt, but the run holds " + mib_text(ledger.held) + " of " +
                   mib_text(ledger.holdable_cap) +
                   ": pinned, the difference could only come from the rest of the system, so the set is held as "
                   "ordinary memory the machine can still take back");
        return;
    }
    // dt:plan.dense.settle
    if (alloc.dense_pinned) {
        s.note("dense-weights", dense_weights_mode_name(DenseWeightsMode::Pinned), Source::Derived,
               "Dense weights (" + size_brief(dense_pending) + ") are pinned, so memory pressure cannot take them.",
               "anonymous memory here is " + std::string(overflow_name(s.hw.anon_overflow)) + ", and the " +
                   mib_text(dense_pending) + " dense set fits whole in the " + mib_text(ai.lockable_bytes) +
                   " this process may hold reclaim-exempt (up to " + mib_text(s.hw.reclaim_exempt_max) +
                   " per buffer)");
        return;
    }
    s.p.config.moe.dense_weights = DenseWeightsMode::Anonymous;
    s.note("dense-weights", dense_weights_mode_name(DenseWeightsMode::Anonymous), Source::Derived,
           "Dense weights are copied into RAM: " + size_brief(alloc.pinned_shortfall_bytes) + " too big to pin whole.",
           "anonymous memory here is " + std::string(overflow_name(s.hw.anon_overflow)) +
               " and a reclaim-exempt store exists, but the " + mib_text(dense_pending) + " dense set is " +
               mib_text(alloc.pinned_shortfall_bytes) +
               " more than can still be held that way: pinned part way it would be reclaimed from the "
               "part that was refused, so it is held whole as ordinary memory");
}

// The part of the dense reservation the run will never hold: the embedding tables a copying policy
// is told to leave mapped - by the plan where the ranking did not call them resident
// (settle_mapped_tables), by a list the caller pinned where it names them all. The reservation is the
// dense policy's whole copy, so it carried them; left in, the ledger charges tens of GB nothing holds
// and the cache is sized short by exactly that. Measured on a 96 GB machine: a 27 GB per-layer table
// charged as dense held the cache to 92% of an expert set that fits whole beside what the run really
// holds. The same with a placement, whose host figure carries the tables as llama.cpp puts them
// (host_dense_of). Where the runtime already holds back a tensor too large, it may be one of these
// tables, so it is not taken out twice.
uint64_t unheld_table_bytes(const Planning & s, const Allocation & alloc) {
    const RunConfig & c = s.p.config;
    if (c.moe.dense_weights != DenseWeightsMode::Anonymous && c.moe.dense_weights != DenseWeightsMode::Pinned) return 0;
    const Lane lane = alloc.at(WeightGroup::Embedding).lane;
    if (!s.req.is_pinned("dense-mapped") && (lane == Lane::Resident || lane == Lane::Pinned)) return 0;
    uint64_t bytes = mappable_host_tables(s);
    if (s.model.largest_dense_tensor > s.hw.residency_budget)
        bytes = bytes > s.model.largest_dense_tensor ? bytes - s.model.largest_dense_tensor : 0;
    return std::min(bytes, s.p.dense_pending_bytes);
}

// The plan and the run must agree about the embedding tables too. The allocation prices the
// Embedding group on its own lane, and where that lane is not residency - left mapped or
// row-streamed, because the graph gathers rows from it - the run's dense policy must leave the
// tables where they are: Anonymous and Pinned copy every dense tensor they are handed, and a
// per-layer table of tens of GB that "fits" by the kernel's count was copied beside the cache the
// ledger had sized without it, and the control group ended the run (#424). The names come from
// the file's own grouping; the run holds back exactly those, as it holds back a tensor too large.
void settle_mapped_tables(Planning & s, const Allocation & alloc) {
    RunConfig & c = s.p.config;
    if (s.req.is_pinned("dense-mapped")) return;
    c.moe.dense_mapped.clear();
    const GroupPlacement & emb = alloc.at(WeightGroup::Embedding);
    const bool copies =
        c.moe.dense_weights == DenseWeightsMode::Anonymous || c.moe.dense_weights == DenseWeightsMode::Pinned;
    if (!copies || s.model.embedding_tensors.empty()) return;
    const uint64_t bytes = s.model.group(WeightGroup::Embedding).bytes;
    // The ranking's lane is what residency would be worth; the ledger is what was charged. A table
    // the ranking calls resident is copied by the dense policy all the same, so it may only be
    // copied where its bytes are in the reservation or still fit beside what was charged. Measured
    // where neither held: a 194 GB Engram table ranked resident because a short routing record's
    // flat curve priced the cache past the device's share at nothing, the reservation (the fitter's
    // host-resident 199 MiB) never held it, and the copy ended the run beside a 210 GB cache.
    const bool ranked_resident = emb.lane == Lane::Resident || emb.lane == Lane::Pinned;
    const bool charged = s.p.dense_pending_bytes >= bytes;
    const bool fits_uncharged = alloc.ledger.holdable_cap >= alloc.ledger.held + bytes;
    // dt:plan.tables
    if (ranked_resident && (charged || fits_uncharged)) return;
    c.moe.dense_mapped = s.model.embedding_tensors;
    if (ranked_resident) {
        // The report follows the run: a placement still claiming the bytes would be a plan that
        // contradicts the ledger it prints beside it.
        GroupPlacement & q = s.p.allocation.at(WeightGroup::Embedding);
        q.lane = Lane::Mmap;
        q.resident_bytes = 0;
        q.seconds_per_token = q.seconds_worst_case;
        q.reason = "left mapped: residency was ranked, but the copy is not in the ledger and does not fit beside it";
    }
    s.note("dense-mapped", u64s(c.moe.dense_mapped.size()) + " table(s)", Source::Derived,
           "The embedding tables (" + size_brief(bytes) + ") stay mapped: the graph gathers rows from them.",
           "the allocation priced the embedding group as " + std::string(lane_name(emb.lane)) + " (" + emb.reason +
               "), and the " + dense_weights_mode_name(c.moe.dense_weights) + " policy would otherwise copy its " +
               mib_text(bytes) + " into memory the ledger did not charge");
}

// The plan and the run must agree about the cache's lock. Where the ledger sized it to what can be
// locked, the run is told to keep it there if the platform stops short; where it could not be
// locked at all, the run is told not to try - a lock that is granted for part of an ordinary cache
// protects nothing, and takes from the total the dense set was sized against. Neither is touched
// when the caller set it.
void settle_cache_lock(Planning & s, const Allocation & alloc) {
    RunConfig & c = s.p.config;
    // A cache the machine can offer is not locked at all (ledger_inputs); there is no lock to settle.
    if (c.moe.cache_discard && s.hw.discardable_memory) return;
    const bool cache_by_caller = s.req.is_pinned("cache-mb");
    const bool attempt = alloc.cache_locked_bytes > 0 || alloc.cache_lock_unverified;
    if (!s.req.is_pinned("cache-pin-fit") && !cache_by_caller) c.moe.cache_pin_fit = attempt;
    // dt:plan.cache-lock
    if (!s.req.is_pinned("cache-pin") && c.moe.cache_pin && !attempt && !cache_by_caller) {
        c.moe.cache_pin = false;
        s.note("cache-pin", "off", Source::Derived, "The cache is not locked: not even one token's experts could be.",
               "not even one token cycle of the cache can be locked in place here after what is ahead of it, so "
               "the cache is ordinary memory and no lock is asked for");
    }
}

// A cache the caller sized is the row, whatever the ledger would have chosen: the account is of what
// the run will hold, and a figure the run does not use would make it close on paper only.
void charge_caller_cache(Planning & s) {
    if (!s.req.is_pinned("cache-mb")) return;
    Ledger & l = s.p.allocation.ledger;
    const uint64_t asked = (uint64_t) std::max(0, s.p.config.moe.cache_mb) << 20;
    l.rows.erase(std::remove_if(l.rows.begin(), l.rows.end(),
                                [](const LedgerRow & r) { return r.kind == LedgerKind::ExpertCache; }),
                 l.rows.end());
    if (asked) l.rows.push_back({LedgerKind::ExpertCache, ledger_kind_name(LedgerKind::ExpertCache), asked, false});
    l.held = l.locked = 0;
    for (const LedgerRow & r : l.rows) {
        l.held += r.bytes;
        if (r.locked) l.locked += r.bytes;
    }
    if (l.held > l.holdable_cap)
        s.note("memory-ledger", "over", Source::Operator,
               "Your cache size brings the run to " + size_brief(l.held) + ", over the " + size_brief(l.holdable_cap) +
                   " it may hold.",
               "the cache the caller set takes what is held to " + mib_text(l.held) + ", over the " +
                   mib_text(l.holdable_cap) + " this process may hold: charged as asked");
}

// A cache the caller sized is also what the token is priced with: the allocation the rules ranked holds
// the cache they would have chosen, and a prediction made with it is the speed of a run that does not
// exist. Priced again with that size as the cache's bound; only the prediction moves (the seconds, the
// bound, the hits credited and the cache they are priced at), the ledger stays the one
// charge_caller_cache charged. A size above what the budget can fund is priced at what it funds: the
// ledger then says the run is over what it may hold.
void price_caller_cache(Planning & s, const AllocationInputs & ai) {
    if (!s.req.is_pinned("cache-mb")) return;
    const uint64_t asked = (uint64_t) std::max(0, s.p.config.moe.cache_mb) << 20;
    AllocationInputs at = ai;
    at.cache_ceiling_bytes = std::max<uint64_t>(asked, 1); // 0 is "no bound"; a cache turned off is bound to nothing
    const Allocation priced = allocate(s.hw, s.host_model, at, s.pol);
    Allocation & a = s.p.allocation;
    a.seconds_per_token = priced.seconds_per_token;
    a.seconds_worst_case = priced.seconds_worst_case;
    a.cache_hit_credited = priced.cache_hit_credited;
    a.cache_bytes = priced.cache_bytes;
}

// The ledger's line, the one wording of it: a plan over its ceiling says so in the line a person reads,
// not only in figures they would have to compare.
std::string ledger_brief(const Ledger & l) {
    if (l.held > l.holdable_cap)
        return "This run holds " + size_brief(l.held) + ", over the " + size_brief(l.holdable_cap) + " it may use.";
    return "This run holds " + size_brief(l.held) + " of the " + size_brief(l.holdable_cap) + " it may use.";
}

std::string ledger_reason(const Ledger & l) {
    std::string lines;
    for (const LedgerRow & r : l.rows)
        lines += (lines.empty() ? "" : ", ") + r.name + " " + u64s(mib(r.bytes)) + (r.locked ? " locked" : "");
    const std::string lock_cap = l.lockable_cap_known ? mib_text(l.lockable_cap) : "unmeasured";
    return "held " + u64s(mib(l.held)) + " of " + mib_text(l.holdable_cap) + " holdable, of which locked " +
           mib_text(l.locked) + " of " + lock_cap + " lockable: " + lines;
}

// The ledger as charged, a row at a time, and the cost model's own notes.
void note_ledger(Planning & s, const Allocation & alloc) {
    const Ledger & ledger = s.p.allocation.ledger;
    s.note("memory-ledger", mib_text(ledger.held), Source::Derived, ledger_brief(ledger), ledger_reason(ledger));

    // Each of the cost model's notes under its own name: a column of identical "cost" rows is a list
    // nobody can tell apart.
    for (const AllocationNote & n : alloc.notes)
        s.note(n.topic.c_str(), n.value, Source::Derived, n.brief, n.detail);
}

// Where the cache's credited hit rate came from. With the model's own routing it is a measurement,
// and says so; a trace that was offered and did not fit says why the plan fell back to the linear
// credit. Without a trace there is nothing to say, and the plan is the one it always was.
void note_hit_curve(Planning & s, const Allocation & alloc) {
    const HitCurve & curve = s.model.hit_curve;
    if (curve.measured && alloc.cache_bytes > 0) {
        char value[16];
        std::snprintf(value, sizeof(value), "%.0f%%", 100.0 * alloc.cache_hit_credited);
        const double linear = s.host_expert_bytes
                                  ? std::min(1.0, (double) s.pol.cache_hit_optimism * (double) alloc.cache_bytes /
                                                      (double) s.host_expert_bytes)
                                  : 0.0;
        char linear_pct[16];
        std::snprintf(linear_pct, sizeof(linear_pct), "%.0f%%", 100.0 * linear);
        s.note("cache-hits", value, Source::Measured,
               "Cache hits are priced from this model's own routing: " + std::string(value) + " at " +
                   size_brief(alloc.cache_bytes) + ".",
               "measured on this model: an LRU replay of the routing it recorded on an earlier run (" +
                   u64s(curve.decode_tokens) + " decoded and " + u64s(curve.prefill_tokens) +
                   " prompt tokens) at every cache size up to the whole expert set; at " + mib_text(alloc.cache_bytes) +
                   " it serves " + value + " of the decode lookups, where the linear credit would have said " +
                   linear_pct +
                   (s.hit_scale != 1.0 ? std::string("; scaled to the hits a load measured here (decode-cost)")
                                       : std::string()));
    } else if (curve.prior && alloc.cache_bytes > 0 && s.host_model.token_cycle_bytes > 0) {
        char value[16];
        std::snprintf(value, sizeof(value), "%.0f%%", 100.0 * alloc.cache_hit_credited);
        const double cycles = (double) alloc.cache_bytes / (double) s.host_model.token_cycle_bytes;
        char nums[64];
        std::snprintf(nums, sizeof(nums), "%.1f", cycles);
        s.note("cache-hits", value, Source::Policy,
               "Cache hits are estimated at " + std::string(value) + " until this model's own routing is recorded.",
               "no routing record of this model" +
                   (curve.rejected.empty() ? std::string() : " fits (" + curve.rejected + ")") +
                   ", so the cache is credited the prior every model starts from: hits rise with the cache counted "
                   "in token cycles (the bytes one token routes through), where the measured models agree, toward "
                   "a ceiling the cold misses keep; " +
                   size_brief(alloc.cache_bytes) + " is " + nums + " token cycles here" +
                   (s.hit_scale != 1.0 ? std::string("; scaled to the hits a load measured here (decode-cost)")
                                       : std::string()));
    } else if (!curve.rejected.empty()) {
        s.note("cache-hits", "linear", Source::Policy,
               "Cache hits are credited linearly: the stored routing is not this run's.",
               "a routing trace was offered and not used (" + curve.rejected +
                   "), so the cache is credited linearly in the share of the expert set it holds, as on a first "
                   "load");
    }
}
namespace {

// Name the one lever that closes the gap, and do not pull it. The KV reservation is the cheapest
// memory on this machine to give back, and the first stage shrinks the context only until the model
// FITS - which can stop well short of where streaming becomes possible. Measured: a 26B model with a
// 901 MiB token cycle was left 717 MiB at the context the fitter settled on, and 939 MiB at half of
// it, which is the difference between declining and running. But a context length is a capability
// the caller chose, not a speed knob, so a planner that quietly halved it would be changing what the
// run can DO - the same reason nothing lossy arms itself here. It gets named instead: a sentence to
// append to the reason, or nothing where a shorter context would not close the gap.
std::string context_suggestion(const Placement & placement, uint64_t cycle, uint64_t available) {
    const uint64_t kv = placement.raw_host_context_bytes;
    // From what was available BEFORE the floor zeroed it, or the shortfall is the whole floor.
    const uint64_t shortfall = cycle > available ? cycle - available : 0;
    if (kv == 0 || placement.n_ctx == 0 || shortfall == 0 || shortfall >= kv) return "";
    const double keep = 1.0 - (double) shortfall / (double) kv;
    const uint64_t suggest = (uint64_t) ((double) placement.n_ctx * keep);
    // Down to the next power of two: a context is a number a person types, and one that clears the
    // floor by arithmetic but not in practice would be worse than no suggestion. Nothing is named
    // where the arithmetic asks for less than the smallest context worth suggesting: rounding up to
    // it would name a context that frees less than the cache is short of.
    if (suggest < k_min_suggested_ctx) return "";
    uint64_t pow2 = k_min_suggested_ctx;
    while (pow2 * 2 <= suggest)
        pow2 *= 2;
    if (pow2 >= (uint64_t) placement.n_ctx) return "";
    return ". The context reserves " + mib_text(kv) + " here and the cache is " + mib_text(shortfall) + " short, so " +
           flag_spelling("ctx-size", u64s(pow2)) +
           " would clear the floor and keep a cache: the first stage shrinks the context only until the model fits, "
           "which is not the same as until it runs well";
}
} // namespace

// ── the cache budget, and the floor that is the model's own arithmetic ──────────
// Turns streaming on with the cache the ledger sized, or with none where no cache clears the floor.
// False when the plan has declined instead and is complete.
bool size_cache(Planning & s, const Allocation & alloc) {
    Plan & p = s.p;
    const uint64_t cycle = s.host_model.token_cycle_bytes;
    p.token_cycle_bytes = cycle;

    const uint64_t budget = alloc.cache_bytes;
    p.cache_budget_bytes = budget;

    // dt:plan.cache
    if (cycle == 0) {
        s.decline("the model's expert shapes could not be read, so the cache floor could not be derived");
        price_unstreamed(p.allocation);
        s.note("moe-stream", "off", Source::Unprobed, "Not streamed: the experts' sizes could not be read.",
               "expert slice size unknown");
        return false;
    }
    // Streaming the caller turned off stays off: the run maps the whole file, and the plan prices that
    // run, not the stream it would have chosen.
    if (s.req.is_pinned("moe-stream") && !p.config.moe.enabled) {
        s.decline("you turned streaming off, so the whole file is read through the mapping");
        price_unstreamed(p.allocation);
        return false;
    }
    // A budget under the floor takes the CACHE away, not the stream. The two were one decision here,
    // and the plan fell back to the mapped file whenever the cache could not be afforded - which is
    // the machine where the mapped file is at its worst, since the memory a cache lacks is the
    // memory the page cache lacks too. Measured on a 16 GB machine with a 22 GB model whose cycle is
    // 581 MiB and 536 MiB left for it: declined and mapped, 0.26 tok/s; streamed with no cache, 7.4
    // tok/s. The same model with that 536 MiB cache forced on returned 0.0% hits at 6.3 tok/s against
    // 8.6 with none, so the floor stands and it is the cache alone that it turns off. Whether the
    // uncached stream is worth running is the ledger's own price for it against the mapping, not a
    // rule of this file: where the read rate was never measured there is no such price, and the plan
    // declines as before.
    const GroupPlacement & experts = alloc.at(WeightGroup::Experts);
    bool cache_off = false;
    std::string cache_off_why;
    std::string cache_off_brief;

    if (budget < cycle && s.req.is_pinned("cache-mb")) {
        s.note("cache-floor", mib_text(cycle), Source::Derived,
               "Your cache is under the " + size_brief(cycle) + " one token reads; kept as you set it.",
               "the derived budget (" + mib_text(budget) +
                   ") is under this model's token cycle, but the caller "
                   "pinned cache-mb and a pin is the caller's authority: proceeding with the pinned value");
    } else if (budget < cycle) {
        // Short by the person's own ceiling rather than by the memory: no context would clear it.
        const uint64_t ceiling = (uint64_t) std::max(0, p.config.moe.cache_ceil_mb) << 20;
        const bool by_ceiling = ceiling > 0 && ceiling < cycle;
        std::string why = (by_ceiling ? "the cache ceiling of " + mib_text(ceiling) + " you set"
                                      : "the " + mib_text(alloc.cache_available_bytes) + " left for the expert cache") +
                          " is below this model's worst-case token cycle of " + mib_text(cycle) +
                          ": under that floor the cache evicts what the same token still needs, "
                          "so it costs its memory and returns no hits at all";
        if (!by_ceiling) why += context_suggestion(s.placement, cycle, alloc.cache_available_bytes);
        if (!stream_priced(alloc)) {
            s.decline(why + ". This storage's read rate was not measured, so a stream with no cache has no price "
                            "to set against the mapping and is not chosen on faith");
            price_unstreamed(p.allocation);
            s.note("moe-stream", "off", Source::Derived,
                   "Not streamed: no room for a useful cache, and storage speed is unknown.",
                   "budget below the derived cache floor, and no price to stream by");
            return false;
        }
        cache_off = true;
        cache_off_why = std::move(why);
        cache_off_brief = by_ceiling ? "No cache: your ceiling of " + size_brief(ceiling) + " is under the " +
                                           size_brief(cycle) + " one token reads."
                                     : "No cache: " + size_brief(alloc.cache_available_bytes) + " is left, under the " +
                                           size_brief(cycle) + " one token reads.";
    }

    p.config.moe.enabled = true;
    if (cache_off) {
        char b[160];
        std::snprintf(b, sizeof(b), "%.0f ms/token read as slices against %.0f ms/token left mapped",
                      1e3 * experts.seconds_per_token, 1e3 * experts.seconds_worst_case);
        s.note("moe-stream", "on", Source::Derived,
               "Experts stream with no cache: there is no room for one that would help.",
               "the experts do not fit and no cache clears the floor, so every routed slice is read on every token: " +
                   std::string(std::isfinite(experts.seconds_worst_case)
                                   ? b
                                   : "priced from this storage's measured rate, where the mapping's refault was not "
                                     "measured at all") +
                   ". The cache is what is given up, not the stream");
    } else {
        s.note("moe-stream", "on", Source::Derived,
               p.regime == Regime::ExpertsStream ? "Experts stream from storage; everything else stays in memory."
                                                 : "Experts stream, and the dense weights fit only in part.",
               p.regime == Regime::ExpertsStream
                   ? "the experts do not fit but the dense set does"
                   : "neither set fits, so the experts stream and the dense policy degrades with them "
                     "(a tensor larger than this budget is left mapped rather than made resident)");
    }

    if (cache_off) {
        // Off outright, never left to size itself at load: an automatic budget would land in the band
        // the floor has just refused.
        p.config.moe.cache_auto = false;
        p.config.moe.cache_mb = 0;
        s.note("cache-mb", "0", Source::Derived, cache_off_brief, cache_off_why);
    } else if (!s.pinned("cache-mb", u64s((uint64_t) std::max(0, p.config.moe.cache_mb)))) {
        p.config.moe.cache_auto = false;
        p.config.moe.cache_mb = (int) mib(budget);
        s.note("cache-mb", u64s(mib(budget)), Source::Derived,
               size_brief(budget) + ": what the cache earns most with, after the dense weights.",
               "what the cache is worth out of " + mib_text(s.usable) +
                   " usable, ranked against the resident groups by seconds saved per byte of RAM, with "
                   "what none of them wanted added: " +
                   mib_text(alloc.resident_bytes) + " committed in total, of which " + mib_text(budget) +
                   " is cache, over a floor of " + mib_text(cycle));

        // The generic 1500 MiB guard predates the per-model floor and is the weaker of the two: a
        // budget above this model's own token cycle is not pathological however small it looks.
        if (p.config.moe.cache_mb > 0 && p.config.moe.cache_mb < MoeStreamConfig::cache_min_mb) {
            p.config.moe.force_cache = true;
            s.note("force-cache", "on", Source::Derived,
                   "Allows this cache below the engine's usual " +
                       size_brief((uint64_t) MoeStreamConfig::cache_min_mb << 20) + " minimum: it still helps.",
                   "the budget clears this model's token cycle of " + mib_text(cycle) + " but sits under the generic " +
                       u64s(MoeStreamConfig::cache_min_mb) +
                       " MiB guard, so the derived floor is used as the authority");
        }
    }
    return true;
}

// ── the KV, as a budget line rather than a silent subtraction ───────────────────
// Context memory competes with the expert cache for the same bytes, and until now it only appeared
// inside the placement's rationale. On a long context it is the larger of the two, and a reader
// deciding whether to shorten the prompt deserves to see the trade rather than infer it. Nothing is
// DECIDED here: llama.cpp's own defaults already pick flash attention when the build supports it,
// which costs no quality, and the K/V caches' type is the engine's default or the caller's (lossy
// either way below f16), never a plan's.
void note_kv_budget(Planning & s) {
    const Placement & placement = s.placement;
    if (!placement.fitted || placement.raw_host_context_bytes == 0) return;
    const uint64_t kv = placement.raw_host_context_bytes;
    const uint64_t compute = placement.raw_host_compute_bytes;
    const std::string types =
        std::string(kv_cache_type_name(s.p.config.cache_type_k)) + "/" + kv_cache_type_name(s.p.config.cache_type_v);
    s.note("kv-budget", mib_text(kv), Source::Measured,
           "The context takes " + size_brief(kv) + " (K/V " + types + "); a shorter one would give that to the cache.",
           "the context reserves " + mib_text(kv) + " on the host at K/V " + types +
               " and its compute buffers another " + u64s(mib(compute)) + ", against " +
               mib_text(s.p.cache_budget_bytes) +
               " left for the expert cache: the two come out of the same memory, and a shorter context "
               "is the caller's cheapest way to buy cache. The cache type is set by {cache-type-k} and "
               "{cache-type-v}, never by this plan: f16 is lossless, q8_0 (the default) halves the bytes");
}

// The checkpoints' charge, said where it was taken, so a reader who sees a smaller cache on a chat
// run than on a one-shot one finds why. Measured on a fitted placement and an unfitted one alike: the
// fixed part is read off the fitter's projection either way.
void note_checkpoint_budget(Planning & s) {
    if (s.checkpoint_bytes == 0) return;
    const RunConfig & c = s.p.config;
    s.note("checkpoint-budget", mib_text(s.checkpoint_bytes), Source::Measured,
           "Context checkpoints may take " + size_brief(s.checkpoint_bytes) + "; that is kept out of the cache.",
           std::to_string(c.ctx_checkpoints) + " checkpoints ({ctx-checkpoints}) of " +
               mib_text(s.placement.context_fixed_bytes) + " each, " +
               (s.placement.n_swa && (s.placement.host_window_cell_bytes || s.placement.device_window_cell_bytes)
                    ? "the model's sliding window of " + u64s(s.placement.n_swa) +
                          " positions at what a cell of it costs (measured at two graph widths)"
                    : std::string("the part of the context that does not grow with its length (measured at two "
                                  "lengths)")) +
               ", charged before the cache is sized: a chat run fills them as it goes, and memory the cache had "
               "already taken would have to come out of something else");
}
} // namespace plan_rules

} // namespace bmoe
