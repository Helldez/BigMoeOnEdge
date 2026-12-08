#include "model_pick.h"

#include <cmath>

namespace bmoe::server {

bool good_here(const VariantCheck & v) {
    return v.runs && v.priced && v.tok_s >= kReadingTokS;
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
