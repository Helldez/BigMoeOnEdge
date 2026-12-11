#include "model_pick.h"

#include <cmath>
#include <cstdio>

namespace bmoe::server {

double weight_bits(const ModelProfile & m) {
    if (!m.ok || m.n_params == 0) return 0.0;
    if (m.is_moe && m.expert_bytes > 0 && m.expert_params > 0)
        return 8.0 * (double) m.expert_bytes / (double) m.expert_params;
    return 8.0 * (double) m.file_bytes / (double) m.n_params;
}

Offer offer_here(double bits, bool floor, bool dense, uint64_t bytes, uint64_t budget) {
    Offer o;
    char buf[160];
    if (floor && bits > 0 && bits < k_min_bits_per_weight) {
        std::snprintf(buf, sizeof buf, "%.1f bits a weight: fewer than the %.0f a list offers", bits,
                      k_min_bits_per_weight);
        o = {false, buf};
    } else if (dense && budget > 0 && bytes > budget) {
        o = {false, "a dense model larger than the memory it may hold here: every token would read it whole from "
                    "storage"};
    }
    return o;
}

bool good_here(const VariantCheck & v) {
    return v.runs && v.priced && v.tok_s >= k_reading_tok_s;
}

int pick_variant(const std::vector<VariantCheck> & v) {
    for (size_t i = v.size(); i-- > 0;)
        if (good_here(v[i])) return (int) i;
    // None at a reader's pace: the fastest that runs, where any is priced; else the largest that runs.
    int best = -1;
    for (size_t i = 0; i < v.size(); ++i) {
        if (!v[i].runs) continue;
        if (best < 0) {
            best = (int) i;
            continue;
        }
        const VariantCheck & b = v[(size_t) best];
        if (v[i].priced && (!b.priced || v[i].tok_s > b.tok_s))
            best = (int) i;
        else if (!v[i].priced && !b.priced)
            best = (int) i;
    }
    return best;
}

int pick_confirmed(std::vector<VariantCheck> checks,
                   const std::function<bool(size_t, VariantCheck &)> & confirm,
                   int & confirmed,
                   bool & failed) {
    confirmed = 0;
    failed = false;
    std::vector<bool> real(checks.size(), false);
    for (;;) {
        const int i = pick_variant(checks);
        if (i < 0 || real[(size_t) i]) return i;
        VariantCheck c = checks[(size_t) i];
        if (!confirm((size_t) i, c)) {
            failed = true;
            return -1;
        }
        ++confirmed;
        real[(size_t) i] = true;
        checks[(size_t) i] = c;
    }
}

ModelProfile scaled_profile(const ModelProfile & m, double ratio) {
    ModelProfile s = m;
    const auto sc = [ratio](uint64_t v) { return (uint64_t) std::llround((double) v * ratio); };
    s.file_bytes = sc(m.file_bytes);
    s.expert_bytes = sc(m.expert_bytes);
    s.dense_bytes = sc(m.dense_bytes);
    s.largest_dense_tensor = sc(m.largest_dense_tensor);
    s.mtp_block_bytes = sc(m.mtp_block_bytes);
    s.largest_expert_layer_bytes = sc(m.largest_expert_layer_bytes);
    s.largest_layer_dense_bytes = sc(m.largest_layer_dense_bytes);
    s.expert_slice_bytes = sc(m.expert_slice_bytes);
    s.token_cycle_bytes = sc(m.token_cycle_bytes);
    for (uint64_t & b : s.layer_dense_bytes)
        b = sc(b);
    for (GroupDemand & g : s.groups) {
        g.bytes = sc(g.bytes);
        g.bytes_per_token = sc(g.bytes_per_token);
    }
    for (HitPoint & p : s.hit_curve.points)
        p.cache_bytes = sc(p.cache_bytes);
    return s;
}

} // namespace bmoe::server
