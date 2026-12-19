#include "header_facts.h"

namespace bmoe::server {

namespace {

json group_json(const GroupDemand & g) {
    return json{
        {"bytes", g.bytes}, {"per_token", g.bytes_per_token}, {"gather", g.row_gatherable}, {"stream", g.streamable}};
}

} // namespace

// Every field the probes fill (bmoe/probe.h's GgufHeaderFacts, probe_model's ModelProfile): a field
// added there is added here, or a kept check answers without it. The engine version in each file
// makes a build that reads a new fact read the header again rather than trust an older file.
json header_facts_json(const RemoteHeader & r) {
    const GgufHeaderFacts & h = r.header;
    const ModelProfile & m = r.model;
    json groups = json::array();
    for (const GroupDemand & g : m.groups)
        groups.push_back(group_json(g));
    return json{
        {"ok", r.ok},
        {"header",
         {{"arch", h.arch},
          {"n_expert", h.n_expert},
          {"n_expert_used", h.n_expert_used},
          {"type", h.type},
          {"n_block", h.n_block},
          {"n_nextn", h.n_nextn},
          {"reads_target", h.reads_target},
          {"n_target_layers", h.n_target_layers},
          {"target_layer_max", h.target_layer_max},
          {"first_block", h.first_block},
          {"n_embd", h.n_embd},
          {"reads_media", h.reads_media},
          {"n_vocab", h.n_vocab},
          {"vocab_hash", h.vocab_hash},
          {"name", h.name},
          {"split_no", h.split_no},
          {"split_count", h.split_count},
          {"split_tensors", h.split_tensors},
          {"ok", h.ok}}},
        {"model",
         {{"arch", m.arch},
          {"is_moe", m.is_moe},
          {"n_layer", m.n_layer},
          {"n_block", m.n_block},
          {"n_moe_layer", m.n_moe_layer},
          {"moe_layers", m.moe_layers},
          {"n_expert", m.n_expert},
          {"n_expert_used", m.n_expert_used},
          {"n_swa", m.n_swa},
          {"n_embd", m.n_embd},
          {"n_vocab", m.n_vocab},
          {"n_expert_projections", m.n_expert_projections},
          {"file_bytes", m.file_bytes},
          {"n_params", m.n_params},
          {"n_params_active", m.n_params_active},
          {"expert_bytes", m.expert_bytes},
          {"expert_params", m.expert_params},
          {"dense_bytes", m.dense_bytes},
          {"largest_dense_tensor", m.largest_dense_tensor},
          {"draft_file_bytes", m.draft_file_bytes},
          {"mtp_block_bytes", m.mtp_block_bytes},
          {"n_mtp_layer", m.n_mtp_layer},
          {"projector_bytes", m.projector_bytes},
          {"adapter_bytes", m.adapter_bytes},
          {"embedding_tensors", m.embedding_tensors},
          {"expert_file", m.expert_file},
          {"largest_expert_layer_bytes", m.largest_expert_layer_bytes},
          {"largest_layer_dense_bytes", m.largest_layer_dense_bytes},
          {"layer_dense_bytes", m.layer_dense_bytes},
          {"groups", groups},
          {"expert_slice_bytes", m.expert_slice_bytes},
          {"token_cycle_bytes", m.token_cycle_bytes},
          {"expert_type_id", m.expert_type_id},
          {"expert_type_ids", m.expert_type_ids},
          {"tied_output_head", m.tied_output_head},
          {"has_mtp", m.has_mtp},
          {"draft_context_bytes", m.draft_context_bytes},
          {"ok", m.ok},
          {"error", m.error}}},
    };
}

bool header_facts_from(const json & j, RemoteHeader & out) {
    try {
        RemoteHeader r;
        r.ok = j.at("ok").get<bool>();
        const json & h = j.at("header");
        GgufHeaderFacts & f = r.header;
        f.arch = h.at("arch").get<std::string>();
        f.n_expert = h.at("n_expert").get<int>();
        f.n_expert_used = h.at("n_expert_used").get<int>();
        f.type = h.at("type").get<std::string>();
        f.n_block = h.at("n_block").get<int>();
        f.n_nextn = h.at("n_nextn").get<int>();
        f.reads_target = h.at("reads_target").get<bool>();
        f.n_target_layers = h.at("n_target_layers").get<int>();
        f.target_layer_max = h.at("target_layer_max").get<int>();
        f.first_block = h.at("first_block").get<int>();
        f.n_embd = h.at("n_embd").get<int>();
        f.reads_media = h.at("reads_media").get<bool>();
        f.n_vocab = h.at("n_vocab").get<int>();
        f.vocab_hash = h.at("vocab_hash").get<uint64_t>();
        f.name = h.at("name").get<std::string>();
        f.split_no = h.at("split_no").get<int>();
        f.split_count = h.at("split_count").get<int>();
        f.split_tensors = h.at("split_tensors").get<int>();
        f.ok = h.at("ok").get<bool>();
        const json & m = j.at("model");
        ModelProfile & p = r.model;
        p.arch = m.at("arch").get<std::string>();
        p.is_moe = m.at("is_moe").get<bool>();
        p.n_layer = m.at("n_layer").get<uint32_t>();
        p.n_block = m.at("n_block").get<uint32_t>();
        p.n_moe_layer = m.at("n_moe_layer").get<uint32_t>();
        p.moe_layers = m.at("moe_layers").get<std::vector<uint32_t>>();
        p.n_expert = m.at("n_expert").get<uint32_t>();
        p.n_expert_used = m.at("n_expert_used").get<uint32_t>();
        p.n_swa = m.at("n_swa").get<uint32_t>();
        p.n_embd = m.at("n_embd").get<uint32_t>();
        p.n_vocab = m.at("n_vocab").get<uint32_t>();
        p.n_expert_projections = m.at("n_expert_projections").get<uint32_t>();
        p.file_bytes = m.at("file_bytes").get<uint64_t>();
        p.n_params = m.at("n_params").get<uint64_t>();
        p.n_params_active = m.at("n_params_active").get<uint64_t>();
        p.expert_bytes = m.at("expert_bytes").get<uint64_t>();
        p.expert_params = m.at("expert_params").get<uint64_t>();
        p.dense_bytes = m.at("dense_bytes").get<uint64_t>();
        p.largest_dense_tensor = m.at("largest_dense_tensor").get<uint64_t>();
        p.draft_file_bytes = m.at("draft_file_bytes").get<uint64_t>();
        p.mtp_block_bytes = m.at("mtp_block_bytes").get<uint64_t>();
        p.n_mtp_layer = m.at("n_mtp_layer").get<uint32_t>();
        p.projector_bytes = m.at("projector_bytes").get<uint64_t>();
        p.adapter_bytes = m.at("adapter_bytes").get<uint64_t>();
        p.embedding_tensors = m.at("embedding_tensors").get<std::vector<std::string>>();
        p.expert_file = m.at("expert_file").get<std::string>();
        p.largest_expert_layer_bytes = m.at("largest_expert_layer_bytes").get<uint64_t>();
        p.largest_layer_dense_bytes = m.at("largest_layer_dense_bytes").get<uint64_t>();
        p.layer_dense_bytes = m.at("layer_dense_bytes").get<std::vector<uint64_t>>();
        const json & groups = m.at("groups");
        if (!groups.is_array() || groups.size() != (size_t) WeightGroup::count) return false;
        for (size_t i = 0; i < groups.size(); ++i) {
            GroupDemand & g = p.groups[i];
            g.bytes = groups[i].at("bytes").get<uint64_t>();
            g.bytes_per_token = groups[i].at("per_token").get<uint64_t>();
            g.row_gatherable = groups[i].at("gather").get<bool>();
            g.streamable = groups[i].at("stream").get<bool>();
        }
        p.expert_slice_bytes = m.at("expert_slice_bytes").get<uint64_t>();
        p.token_cycle_bytes = m.at("token_cycle_bytes").get<uint64_t>();
        p.expert_type_id = m.at("expert_type_id").get<int>();
        p.expert_type_ids = m.at("expert_type_ids").get<std::vector<int>>();
        p.tied_output_head = m.at("tied_output_head").get<bool>();
        p.has_mtp = m.at("has_mtp").get<bool>();
        p.draft_context_bytes = m.at("draft_context_bytes").get<uint64_t>();
        p.ok = m.at("ok").get<bool>();
        p.error = m.at("error").get<std::string>();
        out = std::move(r);
        return true;
    } catch (const json::exception &) {
        return false;
    }
}

} // namespace bmoe::server
