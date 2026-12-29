#pragma once

// Whether a backend buffer type lays out a 3-D routed expert tensor so the prefill arena can place
// and write one expert at a time at `e * (whole_alloc / n_expert)`, or accepts nb[2]-aligned
// partial set_tensor writes directly into the whole slot tensor.
//
// Shared by DeviceExpertArena::size_slots and probe_device_support so the planner refuses at plan
// time exactly the layouts the arena would refuse at load. Pure geometry over ggml's public buffer
// type query — no backend names, no architecture or format lists.

#include "../util/backend_procs.h"

#include "ggml-backend.h"
#include "ggml.h"

#include <cstddef>
#include <cstdint>

namespace bmoe {

using SliceSetCheckFn = bool (*)(ggml_backend_buffer_type_t, const ggml_tensor *);

inline SliceSetCheckFn device_slice_set_fn(ggml_backend_dev_t dev) {
    if (!dev) return nullptr;
    ggml_backend_reg_t reg = ggml_backend_dev_backend_reg(dev);
    if (!reg) return nullptr;
    return reinterpret_cast<SliceSetCheckFn>(ggml_backend_reg_get_proc_address(reg, procs::k_buft_supports_slice_set));
}

struct ExpertSlotLayout {
    enum class Failure { None, BadArgs, UnevenOrSmall, SingleExceedsShare };
    bool ok = false;
    bool slice_set = false;
    size_t whole_bytes = 0;
    size_t share_bytes = 0;
    size_t one_bytes = 0;
    Failure failure = Failure::None;
};

inline ExpertSlotLayout check_expert_slot_layout(ggml_backend_buffer_type_t buft,
                                                 ggml_type type,
                                                 int64_t ne0,
                                                 int64_t ne1,
                                                 int64_t n_expert,
                                                 SliceSetCheckFn slice_set_fn = nullptr,
                                                 const char * tensor_name = nullptr) {
    ExpertSlotLayout out;
    if (!buft || ne0 <= 0 || ne1 <= 0 || n_expert <= 0) {
        out.failure = ExpertSlotLayout::Failure::BadArgs;
        return out;
    }
    const int64_t blk = ggml_blck_size(type);
    if (blk <= 0 || ne0 % blk != 0) {
        out.failure = ExpertSlotLayout::Failure::BadArgs;
        return out;
    }
    ggml_init_params sp{};
    sp.mem_size = ggml_tensor_overhead() * 4;
    sp.no_alloc = true;
    ggml_context * c = ggml_init(sp);
    if (!c) {
        out.failure = ExpertSlotLayout::Failure::BadArgs;
        return out;
    }
    ggml_tensor * whole = ggml_new_tensor_3d(c, type, ne0, ne1, n_expert);
    ggml_tensor * one = ggml_new_tensor_3d(c, type, ne0, ne1, 1);
    if (!whole || !one) {
        ggml_free(c);
        out.failure = ExpertSlotLayout::Failure::BadArgs;
        return out;
    }
    if (tensor_name && tensor_name[0]) ggml_set_name(whole, tensor_name);
    const size_t whole_bytes = ggml_backend_buft_get_alloc_size(buft, whole);
    const size_t one_bytes = ggml_backend_buft_get_alloc_size(buft, one);
    const size_t whole_nbytes = ggml_nbytes(whole);
    const size_t nb2 = (size_t) whole->nb[2];
    const bool can_slice_set = (n_expert > 1 && slice_set_fn && slice_set_fn(buft, whole));
    ggml_free(c);

    out.whole_bytes = whole_bytes;
    out.one_bytes = one_bytes;
    if (can_slice_set) {
        if (whole_bytes < whole_nbytes) {
            out.failure = ExpertSlotLayout::Failure::UnevenOrSmall;
            return out;
        }
        out.slice_set = true;
        out.share_bytes = nb2;
        out.one_bytes = nb2;
        out.ok = true;
        return out;
    }
    if (whole_bytes % (size_t) n_expert != 0 || whole_bytes / (size_t) n_expert < nb2) {
        out.failure = ExpertSlotLayout::Failure::UnevenOrSmall;
        return out;
    }
    out.share_bytes = whole_bytes / (size_t) n_expert;
    // A single expert is placed at `e * share_bytes` and must fit inside that share. A backend that
    // pads every tensor by a fixed slack makes one expert's allocation exceed its share, and the
    // last expert would reach past the slot (where ggml aborts rather than returning).
    if (one_bytes > out.share_bytes) {
        out.failure = ExpertSlotLayout::Failure::SingleExceedsShare;
        return out;
    }
    out.ok = true;
    return out;
}

} // namespace bmoe
