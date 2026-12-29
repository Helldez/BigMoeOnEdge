// Unit tests for check_expert_slot_layout (core/src/moe/expert_slot_layout.h), the geometric
// invariant shared by DeviceExpertArena::size_slots and probe_device_support.
#include "expert_slot_layout.h"

#include "ggml-backend-impl.h"

#include <cstdio>
#include <cstring>
#include <string>

namespace {

int failures = 0;

void check(bool cond, const char * what) {
    if (!cond) {
        std::fprintf(stderr, "FAIL: %s\n", what);
        ++failures;
    }
}

size_t alloc_plain(ggml_backend_buffer_type_t, const ggml_tensor * t) {
    return ggml_nbytes(t);
}

size_t alloc_fixed_pad_512(ggml_backend_buffer_type_t, const ggml_tensor * t) {
    return ggml_nbytes(t) + 512;
}

size_t alloc_uneven_64(ggml_backend_buffer_type_t, const ggml_tensor * t) {
    return ggml_nbytes(t) + 64;
}

size_t alloc_undersized(ggml_backend_buffer_type_t, const ggml_tensor * t) {
    return ggml_nbytes(t) / 2;
}

size_t alloc_per_expert_expand(ggml_backend_buffer_type_t, const ggml_tensor * t) {
    return (size_t) t->ne[2] * (t->nb[2] + 256);
}

ggml_backend_buffer_type make_buft(size_t (*fn)(ggml_backend_buffer_type_t, const ggml_tensor *)) {
    ggml_backend_buffer_type b{};
    b.iface.get_alloc_size = fn;
    return b;
}

std::string last_slice_tensor_name;

bool slice_set_yes(ggml_backend_buffer_type_t, const ggml_tensor * t) {
    last_slice_tensor_name = t && t->name[0] ? t->name : "";
    return true;
}

bool slice_set_no(ggml_backend_buffer_type_t, const ggml_tensor * t) {
    last_slice_tensor_name = t && t->name[0] ? t->name : "";
    return false;
}

} // namespace

int main() {
    using bmoe::check_expert_slot_layout;
    using bmoe::ExpertSlotLayout;

    // Plain layout (Q4_K and F16): whole divides evenly and one expert equals its share.
    {
        ggml_backend_buffer_type plain = make_buft(alloc_plain);
        const size_t q4k_nb2 = ggml_row_size(GGML_TYPE_Q4_K, 512) * 256;
        const ExpertSlotLayout q4k = check_expert_slot_layout(&plain, GGML_TYPE_Q4_K, 512, 256, 32);
        check(q4k.ok && q4k.failure == ExpertSlotLayout::Failure::None, "plain Q4_K ok");
        check(q4k.share_bytes == q4k_nb2 && q4k.one_bytes == q4k_nb2, "plain Q4_K sizes match nb2");

        const size_t f16_nb2 = ggml_row_size(GGML_TYPE_F16, 128) * 64;
        const ExpertSlotLayout f16 = check_expert_slot_layout(&plain, GGML_TYPE_F16, 128, 64, 16);
        check(f16.ok && f16.share_bytes == f16_nb2 && f16.one_bytes == f16_nb2, "plain F16 ok");
    }

    // Fixed per-tensor padding (+512 across 512 experts): share grows by 1 byte, single grows by 512.
    {
        ggml_backend_buffer_type padded = make_buft(alloc_fixed_pad_512);
        const size_t nb2 = ggml_row_size(GGML_TYPE_Q4_K, 512) * 512;
        const ExpertSlotLayout sl = check_expert_slot_layout(&padded, GGML_TYPE_Q4_K, 512, 512, 512);
        check(!sl.ok && sl.failure == ExpertSlotLayout::Failure::SingleExceedsShare, "fixed pad rejected");
        check(sl.one_bytes == nb2 + 512 && sl.share_bytes == nb2 + 1, "fixed pad reported exact byte counts");
    }

    // Uneven total allocation (+64 across 16 experts).
    {
        ggml_backend_buffer_type uneven = make_buft(alloc_uneven_64);
        const size_t nb2 = ggml_row_size(GGML_TYPE_Q4_K, 512) * 256;
        // Pick an expert count that does not divide 64 evenly.
        const ExpertSlotLayout sl = check_expert_slot_layout(&uneven, GGML_TYPE_Q4_K, 512, 256, 24);
        check(!sl.ok && sl.failure == ExpertSlotLayout::Failure::UnevenOrSmall, "uneven total rejected");
        check(sl.whole_bytes == nb2 * 24 + 64, "uneven total reported whole bytes");
    }

    // Undersized allocation (smaller than file nb2 per expert).
    {
        ggml_backend_buffer_type small = make_buft(alloc_undersized);
        const ExpertSlotLayout sl = check_expert_slot_layout(&small, GGML_TYPE_Q4_K, 512, 256, 16);
        check(!sl.ok && sl.failure == ExpertSlotLayout::Failure::UnevenOrSmall, "undersized total rejected");
    }

    // Uniform per-expert expansion (+256 bytes per expert): still addressable one expert at a time.
    {
        ggml_backend_buffer_type expanded = make_buft(alloc_per_expert_expand);
        const size_t nb2 = ggml_row_size(GGML_TYPE_Q4_K, 512) * 256;
        const ExpertSlotLayout sl = check_expert_slot_layout(&expanded, GGML_TYPE_Q4_K, 512, 256, 16);
        check(sl.ok && sl.share_bytes == nb2 + 256 && sl.one_bytes == nb2 + 256,
              "uniform per-expert expansion accepted");
    }

    // Slice-set capability: padded/uneven layouts are accepted when the backend accepts nb[2]-aligned
    // partial writes on the whole tensor and whole_bytes covers ggml_nbytes(whole).
    {
        ggml_backend_buffer_type padded = make_buft(alloc_fixed_pad_512);
        const size_t nb2 = ggml_row_size(GGML_TYPE_Q4_K, 512) * 512;

        last_slice_tensor_name.clear();
        const ExpertSlotLayout yes = check_expert_slot_layout(&padded, GGML_TYPE_Q4_K, 512, 512, 512, slice_set_yes,
                                                              "blk.0.ffn_gate_exps.weight");
        check(yes.ok && yes.slice_set && yes.failure == ExpertSlotLayout::Failure::None,
              "fixed pad accepted with slice_set");
        check(yes.share_bytes == nb2 && yes.one_bytes == nb2 && yes.whole_bytes == nb2 * 512 + 512,
              "slice_set reports nb2 share and whole alloc");
        check(last_slice_tensor_name == "blk.0.ffn_gate_exps.weight", "tensor_name forwarded to slice_set probe");

        const ExpertSlotLayout no =
            check_expert_slot_layout(&padded, GGML_TYPE_Q4_K, 512, 512, 512, slice_set_no, "blk.0.ffn_up_exps.weight");
        check(!no.ok && !no.slice_set && no.failure == ExpertSlotLayout::Failure::SingleExceedsShare,
              "fixed pad still rejected when slice_set returns false");
        check(last_slice_tensor_name == "blk.0.ffn_up_exps.weight", "tensor_name forwarded when slice_set declines");

        ggml_backend_buffer_type uneven = make_buft(alloc_uneven_64);
        const size_t uneven_nb2 = ggml_row_size(GGML_TYPE_Q4_K, 512) * 256;
        const ExpertSlotLayout uneven_yes =
            check_expert_slot_layout(&uneven, GGML_TYPE_Q4_K, 512, 256, 24, slice_set_yes);
        check(uneven_yes.ok && uneven_yes.slice_set && uneven_yes.share_bytes == uneven_nb2 &&
                  uneven_yes.whole_bytes == uneven_nb2 * 24 + 64,
              "uneven total accepted with slice_set");

        ggml_backend_buffer_type small = make_buft(alloc_undersized);
        const ExpertSlotLayout small_yes =
            check_expert_slot_layout(&small, GGML_TYPE_Q4_K, 512, 256, 16, slice_set_yes);
        check(!small_yes.ok && !small_yes.slice_set && small_yes.failure == ExpertSlotLayout::Failure::UnevenOrSmall,
              "undersized total still rejected with slice_set");

        const ExpertSlotLayout single_yes =
            check_expert_slot_layout(&padded, GGML_TYPE_Q4_K, 512, 512, 1, slice_set_yes);
        check(single_yes.ok && !single_yes.slice_set, "n_expert == 1 does not take slice_set shortcut");
    }

    // Invalid arguments.
    {
        ggml_backend_buffer_type plain = make_buft(alloc_plain);
        check(!check_expert_slot_layout(nullptr, GGML_TYPE_Q4_K, 512, 256, 16).ok &&
                  check_expert_slot_layout(nullptr, GGML_TYPE_Q4_K, 512, 256, 16).failure ==
                      ExpertSlotLayout::Failure::BadArgs,
              "null buft returns BadArgs");
        check(!check_expert_slot_layout(&plain, GGML_TYPE_Q4_K, 512, 256, 0).ok &&
                  check_expert_slot_layout(&plain, GGML_TYPE_Q4_K, 512, 256, 0).failure ==
                      ExpertSlotLayout::Failure::BadArgs,
              "zero experts returns BadArgs");
        check(!check_expert_slot_layout(&plain, GGML_TYPE_Q4_K, 100, 256, 16).ok &&
                  check_expert_slot_layout(&plain, GGML_TYPE_Q4_K, 100, 256, 16).failure ==
                      ExpertSlotLayout::Failure::BadArgs,
              "misaligned ne0 returns BadArgs");
    }

    if (failures) {
        std::fprintf(stderr, "%d check(s) failed\n", failures);
        return 1;
    }
    std::printf("expert_slot_layout: ok\n");
    return 0;
}
