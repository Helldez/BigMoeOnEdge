// The Hexagon backend keeps its weights tiled, and tiles a write of whole 2-D slices as it lands: a
// weight written one expert at a time must end up as the same bytes as the weight written whole.
// The formats are the backend's own list, so one that joins it is covered without this file changing:
// six that joined after the write took a position wrote every expert over the first one (#904).
// The backend needs a Snapdragon to run and these rules do not, so they are checked on the host.
#include "htp-common.h"

#include <cstdint>
#include <cstdio>
#include <random>
#include <vector>

int opt_rt_repack = 1; // the backend's switch for tiling, which htp-common.h reads

static int failures = 0;
#define CHECK(cond, what)                                                                                              \
    do {                                                                                                               \
        if (!(cond)) {                                                                                                 \
            std::fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, what);                                        \
            ++failures;                                                                                                \
        }                                                                                                              \
    } while (0)

namespace {
constexpr int64_t k_cols = 512; // whole blocks of every format
constexpr int64_t k_rows = 48;  // one tile and a half: the padded rows are part of the layout
constexpr int64_t k_experts = 5;

size_t tiled_bytes(const ggml_tensor * t) {
    const size_t tiled = htp_tiled_row_size(t->type, t->ne[0]) * (size_t) GGML_PAD(t->ne[1], 32) * (size_t) t->ne[2];
    return tiled > ggml_nbytes(t) ? tiled : ggml_nbytes(t);
}

void check_slice_writes(ggml_context * ctx, ggml_type type) {
    ggml_tensor * t = ggml_new_tensor_3d(ctx, type, k_cols, k_rows, k_experts);
    std::mt19937 rng(904);
    std::vector<uint8_t> flat(ggml_nbytes(t));
    for (uint8_t & b : flat)
        b = (uint8_t) rng();

    std::vector<uint8_t> whole(tiled_bytes(t)), sliced(tiled_bytes(t));
    t->data = whole.data();
    htp_repack_tensor_tiled(t, flat.data(), flat.size());
    t->data = sliced.data();
    const size_t slice = flat.size() / (size_t) k_experts;
    for (int64_t e = k_experts - 1; e >= 0; --e) // in no order the layout could lean on
        htp_repack_tensor_tiled_range(t, flat.data() + (size_t) e * slice, (size_t) e * slice, slice);
    CHECK(whole == sliced, ggml_type_name(type));
    t->data = nullptr;
}

// How a cache binds its slots: a view of the leading experts of a larger weight reads that weight's
// layout, whichever of the two was asked, and any other view does not.
void check_views(ggml_context * ctx, ggml_type type) {
    ggml_tensor * bank = ggml_new_tensor_3d(ctx, type, k_cols, k_rows, k_experts);
    ggml_tensor * slots = ggml_view_3d(ctx, bank, k_cols, k_rows, k_experts - 1, bank->nb[1], bank->nb[2], 0);
    ggml_tensor * later = ggml_view_3d(ctx, bank, k_cols, k_rows, 2, bank->nb[1], bank->nb[2], bank->nb[2]);
    ggml_tensor * fewer_rows = ggml_view_3d(ctx, bank, k_cols, 32, k_experts, bank->nb[1], bank->nb[2], 0);

    CHECK(htp_weight_storage(bank) == bank && !htp_is_partial_view(bank), "a weight is its own storage");
    CHECK(htp_weight_storage(slots) == bank && !htp_is_partial_view(slots), "the leading experts read the bank");
    CHECK(htp_is_partial_view(later), "experts past the first are a partial view");
    CHECK(htp_is_partial_view(fewer_rows), "fewer rows of each expert are a partial view");
    CHECK(ggml_hexagon_tensor_can_tile(slots), "the bank can be tiled through the view");
    CHECK(!ggml_hexagon_tensor_is_tiled(slots), "not tiled before a write");
    ggml_hexagon_tensor_set_flags(bank, HTP_TENSOR_WEIGHT | HTP_TENSOR_TILED);
    CHECK(ggml_hexagon_tensor_is_tiled(slots), "a bank tiled by a write is tiled for the view");
    CHECK((htp_tensor_storage_flags(slots) & HTP_TENSOR_WEIGHT) != 0, "and a weight for it too");
    CHECK(!ggml_hexagon_tensor_is_tiled(later), "a partial view does not take the bank's layout");
}
} // namespace

int main() {
    ggml_init_params ip{};
    ip.mem_size = 1024 * 1024;
    ip.no_alloc = true;
    ggml_context * ctx = ggml_init(ip);
    int n = 0;
    for (int i = 0; i < GGML_TYPE_COUNT; ++i) {
        const ggml_type type = (ggml_type) i;
        if (ggml_blck_size(type) <= 0 || !htp_is_tiled_weight_type(type)) continue;
        ++n;
        check_slice_writes(ctx, type);
        check_views(ctx, type);
    }
    CHECK(n > 0, "the backend names at least one tiled format");
    ggml_free(ctx);
    if (failures) {
        std::fprintf(stderr, "%d check(s) failed\n", failures);
        return 1;
    }
    std::printf("hexagon_repack: ok (%d formats)\n", n);
    return 0;
}
