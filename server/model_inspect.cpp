#include "model_inspect.h"

#include "fs_util.h"
#include "atomic_file.h"
#include "model_files.h"
#include "model_pick.h"
#include "plan_view.h"

#include "bmoe/probe.h"
#include "bmoe/version.h"

#include <algorithm>
#include <atomic>
#include <cmath>
#include <filesystem>
#include <cstdio>
#include <fstream>
#include <mutex>

namespace fs = std::filesystem;

namespace bmoe::server {

namespace {

// How much of a file holds its header. The first shard carries the vocabulary (ten megabytes on
// a large model); the others carry a few kilobytes of tensor names. Asked for in one range each,
// and once more, wider, when the first did not parse: a header past the first guess is rare and
// costs one more request, a guess sized for it every time costs every lookup.
constexpr uint64_t k_first_shard_bytes = 32ull << 20;
constexpr uint64_t k_first_shard_retry_bytes = 192ull << 20;
constexpr uint64_t k_other_shard_bytes = 4ull << 20;
// A lone file read only for its split keys. gguf-split writes them where a file that is not the
// set's first carries little else, so they sit in its first bytes; a file whose header does not
// fit (a whole model, with its vocabulary) does not parse here, and is no shard of anything.
constexpr uint64_t k_split_part_bytes = 1ull << 20;

bool fetch_head(HttpFetch & net,
                const std::string & url,
                uint64_t want,
                uint64_t file_bytes,
                const std::string & token,
                const fs::path & dst,
                std::string & error) {
    const uint64_t to = file_bytes > 0 && file_bytes - 1 < want - 1 ? file_bytes - 1 : want - 1;
    std::string body;
    if (!net.get(url, 0, to, token, body, error)) return false;
    std::ofstream out(dst, std::ios::binary | std::ios::trunc);
    out.write(body.data(), (std::streamsize) body.size());
    if (!out) {
        error = "could not write " + dst.filename().u8string() + " in the scratch folder";
        return false;
    }
    return true;
}

std::atomic<unsigned> g_seq{0};

std::mutex g_heads_m;
std::string g_heads_dir;

std::string heads_dir() {
    std::lock_guard<std::mutex> lk(g_heads_m);
    return g_heads_dir;
}

// A model's files as one name: FNV-1a over each URL and size, as 16 hex digits.
std::string heads_key(const std::vector<RemoteFile> & files) {
    uint64_t h = 1469598103934665603ull;
    for (const RemoteFile & f : files)
        for (const std::string & part : {f.url, std::to_string(f.bytes), std::string("|")})
            for (unsigned char c : part) {
                h ^= c;
                h *= 1099511628211ull;
            }
    char buf[17];
    std::snprintf(buf, sizeof buf, "%016llx", (unsigned long long) h);
    return buf;
}

bool read_kept_facts(const fs::path & file, RemoteHeader & out) {
    std::ifstream in(file, std::ios::binary);
    if (!in) return false;
    const json j = json::parse(in, nullptr, false);
    return !j.is_discarded() && j.value("engine", std::string()) == version() && header_facts_from(j, out);
}

// Written beside and renamed, so a reader never sees half of one. Best effort: a folder that cannot be
// written keeps nothing, and the next check reads the header again.
void keep_facts(const fs::path & file, const RemoteHeader & h) {
    json j = header_facts_json(h);
    j["engine"] = version();
    std::string err;
    write_file_atomic(file.u8string(), j.dump(), false, err);
}

struct ScratchDir {
    fs::path d;
    ~ScratchDir() {
        std::error_code e;
        fs::remove_all(d, e);
    }
};

} // namespace

std::vector<HfSplitPart> read_split_parts(HttpFetch & net,
                                          const std::string & endpoint,
                                          const HfRef & ref,
                                          const std::vector<HfFile> & candidates,
                                          const std::string & token,
                                          const std::string & scratch_dir) {
    std::vector<HfSplitPart> out;
    if (candidates.empty()) return out;
    std::error_code ec;
    const ScratchDir dir{fs::u8path(scratch_dir) / ("split-" + std::to_string(g_seq.fetch_add(1)))};
    fs::create_directories(dir.d, ec);
    if (ec) return out;
    for (size_t i = 0; i < candidates.size(); ++i) {
        const HfFile & f = candidates[i];
        // A file that cannot be read is no stand-in: the set stays incomplete, as it was listed.
        const fs::path p = dir.d / ("part-" + std::to_string(i) + ".gguf");
        std::string error;
        if (!fetch_head(net, hf_resolve_url(endpoint, ref, f.path), k_split_part_bytes, f.bytes, token, p, error))
            continue;
        const GgufHeaderFacts h = probe_gguf_header(p.u8string().c_str());
        if (h.ok && h.split_count > 1 && h.split_no >= 0 && h.split_no < h.split_count)
            out.push_back({f, h.split_no, h.split_count});
    }
    return out;
}

void keep_headers_in(const std::string & dir) {
    std::lock_guard<std::mutex> lk(g_heads_m);
    g_heads_dir = dir;
}

bool HeaderCache::find(const std::string & key, RemoteHeader & out) const {
    std::lock_guard<std::mutex> lk(m_);
    const auto it = entries_.find(key);
    if (it == entries_.end()) return false;
    out = it->second;
    return true;
}

void HeaderCache::put(const std::string & key, const RemoteHeader & h) {
    std::lock_guard<std::mutex> lk(m_);
    entries_[key] = h;
}

MachineNow machine_now(const std::string & models_dir) {
    MachineNow m;
    m.hw = probe_hardware(nullptr);
    std::error_code ec;
    const fs::space_info space = fs::space(fs::u8path(models_dir), ec);
    m.disk_free = ec ? 0 : (uint64_t) space.available;
    return m;
}

bool read_remote_header(HttpFetch & net,
                        const std::vector<RemoteFile> & listed,
                        const std::string & token,
                        const std::string & scratch_dir,
                        RemoteHeader & out,
                        std::string & error) {
    std::vector<RemoteFile> files; // the model's own
    std::copy_if(listed.begin(), listed.end(), std::back_inserter(files),
                 [](const RemoteFile & f) { return !f.beside; });
    if (files.empty()) {
        error = "the model has no files";
        return false;
    }
    std::error_code ec;
    // A header read before (at any start) is read again from the data folder, never the network.
    const std::string root = heads_dir();
    const std::string key = root.empty() ? std::string() : heads_key(files);
    const fs::path kept = key.empty() ? fs::path() : fs::u8path(root) / (key + ".json");
    if (!key.empty() && read_kept_facts(kept, out) && out.ok) return true;
    const fs::path dir = fs::u8path(scratch_dir) / ("inspect-" + std::to_string(g_seq.fetch_add(1)));
    fs::create_directories(dir, ec);
    if (ec) {
        error = "could not create the scratch folder: " + ec.message();
        return false;
    }
    struct Cleanup {
        fs::path d;
        ~Cleanup() {
            std::error_code e;
            fs::remove_all(d, e);
        }
    } cleanup{dir};

    // Every shard's header, as truncated files under their own names: the probe resolves the
    // rest of a split set from the first shard's name, as the load does.
    const fs::path first = dir / fs::u8path(files.front().name);
    for (size_t i = 0; i < files.size(); ++i) {
        const RemoteFile & f = files[i];
        if (!fetch_head(net, f.url, i == 0 ? k_first_shard_bytes : k_other_shard_bytes, f.bytes, token,
                        dir / fs::u8path(f.name), error))
            return false;
    }
    GgufHeaderFacts header = probe_gguf_header(first.u8string().c_str());
    // A size that is not known (0) may be past the first guess as well.
    if (!header.ok && (files.front().bytes == 0 || files.front().bytes > k_first_shard_bytes)) {
        if (!fetch_head(net, files.front().url, k_first_shard_retry_bytes, files.front().bytes, token, first, error))
            return false;
        header = probe_gguf_header(first.u8string().c_str());
    }
    out.ok = header.ok;
    out.header = header;
    out.model = header.ok ? probe_model(first.u8string().c_str()) : ModelProfile{};
    if (header.ok && !key.empty()) keep_facts(kept, out);
    return true;
}

void judge_remote_files(const RemoteHeader & h,
                        const std::vector<RemoteFile> & files,
                        const std::string & models_dir,
                        const LoadedSession & loaded,
                        const MachineNow & machine,
                        json & out,
                        const ModelEstimate & estimate,
                        bool bits_floor) {
    const GgufHeaderFacts & header = h.header;
    const ModelProfile & m = h.model;
    const HardwareProfile & hw = machine.hw;
    const uint64_t disk_free = machine.disk_free;
    uint64_t bytes = 0, present = 0, beside = 0, beside_needed = 0;
    for (const RemoteFile & f : files) {
        const fs::path p = fs::u8path(models_dir) / fs::u8path(f.name);
        const bool here = f.bytes > 0 && file_size_or_zero(p) == f.bytes;
        if (f.beside) {
            beside += f.bytes;
            if (!here) beside_needed += f.bytes;
            continue;
        }
        bytes += f.bytes;
        if (here) present += f.bytes;
    }

    FitInputs in;
    in.file_bytes = bytes;
    in.present_bytes = present;
    in.beside_bytes = beside_needed;
    in.disk_free = disk_free;
    in.dense_bytes = m.dense_bytes;
    {
        const GroupDemand & emb = m.group(WeightGroup::Embedding);
        in.mapped_bytes = emb.row_gatherable ? emb.bytes : 0;
    }
    in.token_cycle = m.token_cycle_bytes;
    in.budget = hw.residency_budget;
    in.readable = header.ok;
    in.is_moe = header.n_expert > 1;
    in.streamable = m.ok && m.is_moe;
    if (header.ok && !m.ok) in.refusal = m.error;
    const std::string role = file_role_name(file_role(header));
    if (header.ok) in.role = role;
    in.memory_total = hw.memory_total;
    in.session_model = loaded.model;
    in.session_held = loaded.held_bytes;
    const FitVerdict v = fit_verdict(in);

    out["model"] = json{{"readable", header.ok},
                        {"arch", header.arch},
                        {"role", role},
                        {"type", header.type},
                        {"block_count", header.n_block},
                        {"is_moe", in.is_moe},
                        {"n_expert", header.n_expert},
                        {"n_expert_used", header.n_expert_used},
                        {"n_layer", m.n_layer},
                        {"n_moe_layer", m.n_moe_layer},
                        {"n_embd", m.n_embd},
                        {"dense_bytes", m.dense_bytes},
                        {"resident_bytes", in.dense_bytes - std::min(in.mapped_bytes, in.dense_bytes)},
                        {"expert_bytes", m.expert_bytes},
                        {"token_cycle_bytes", m.token_cycle_bytes},
                        {"largest_dense_tensor", m.largest_dense_tensor},
                        {"has_mtp", m.has_mtp},
                        {"n_params", m.n_params},
                        {"n_params_active", m.n_params_active},
                        {"size_text", params_text(m.n_params, m.n_params_active, m.file_bytes)},
                        {"streamable", in.streamable},
                        {"refusal", in.refusal}};
    out["machine"] = json{{"residency_budget", hw.residency_budget},
                          {"budget_if_loaded", v.budget},
                          {"loaded_model", loaded.model},
                          {"loaded_held", loaded.held_bytes},
                          {"memory_total", hw.memory_total},
                          {"disk_free", disk_free},
                          {"present_bytes", present}};
    // Its speed here, priced by the rules on this machine's measured rates, where there are some.
    VariantCheck pick;
    pick.bytes = bytes;
    pick.runs = v.downloadable && (v.fit == "fits" || v.fit == "no_streaming");
    // A model a list does not offer here (model_pick.h: too few bits a weight, or dense past memory)
    // neither runs nor is good here for the lists, whatever its fit says.
    const Offer offer = offer_here(weight_bits(m), bits_floor, header.ok && header.n_expert <= 1, bytes, v.budget);
    if (!offer.ok) pick.runs = false;
    if (estimate && m.ok && in.readable && in.role == file_role_name(FileRole::Model)) {
        // As it would be loaded: with the projector that comes with it.
        ModelProfile whole = m;
        whole.projector_bytes = beside;
        json e = estimate(whole);
        if (!e.is_null()) {
            if (e.contains("tok_s") && e["tok_s"].is_number()) {
                pick.priced = true;
                pick.tok_s = e["tok_s"].get<double>();
            }
            e["reading_tok_s"] = k_reading_tok_s;
            out["estimate"] = e;
        }
    }
    // The verdict as sentences and codes (hf_repo.h: FitVerdict), for a UI to show as they are, and
    // whether it runs here and is good here (model_pick.h), so no UI keeps a threshold of its own.
    out["verdict"] = json{{"downloadable", v.downloadable},
                          {"mode", v.mode},
                          {"disk", v.disk},
                          {"memory", v.memory},
                          {"fit", v.fit},
                          {"headline", v.headline},
                          {"summary", v.summary},
                          {"tone", v.tone},
                          {"runs_here", pick.runs},
                          {"good_here", good_here(pick)},
                          {"offered", offer.ok},
                          {"offered_why", offer.why}};
}

bool inspect_remote_files(HttpFetch & net,
                          const std::vector<RemoteFile> & files,
                          const std::string & token,
                          const std::string & scratch_dir,
                          const std::string & models_dir,
                          const LoadedSession & loaded,
                          json & out,
                          std::string & error,
                          const ModelEstimate & estimate) {
    RemoteHeader h;
    if (!read_remote_header(net, files, token, scratch_dir, h, error)) return false;
    judge_remote_files(h, files, models_dir, loaded, machine_now(models_dir), out, estimate);
    return true;
}

bool inspect_catalog_entry(HttpFetch & net,
                           const CatalogEntry & entry,
                           const std::string & scratch_dir,
                           const std::string & models_dir,
                           const LoadedSession & loaded,
                           json & out,
                           std::string & error,
                           const ModelEstimate & estimate) {
    std::vector<RemoteFile> files;
    uint64_t bytes = 0;
    for (const CatalogFile & f : entry.files) {
        files.push_back({f.name, f.url, f.bytes, f.beside});
        if (!f.beside) bytes += f.bytes;
    }
    out = json{
        {"id", entry.id}, {"title", entry.title}, {"quant", entry.quant}, {"bytes", bytes}, {"files", entry.shards()}};
    return inspect_remote_files(net, files, "", scratch_dir, models_dir, loaded, out, error, estimate);
}

namespace {

std::vector<RemoteFile> remote_files(const std::string & endpoint, const HfRef & ref, const HfModel & model) {
    std::vector<RemoteFile> files;
    for (const HfFile & f : model.files)
        files.push_back({hf_file_name(f), hf_resolve_url(endpoint, ref, f.path), f.bytes});
    if (const HfFile & p = model.projector; !p.path.empty())
        files.push_back({hf_file_name(p), hf_resolve_url(endpoint, ref, p.path), p.bytes, true});
    return files;
}

} // namespace

bool inspect_remote_model(HttpFetch & net,
                          const std::string & endpoint,
                          const HfRef & ref,
                          const HfModel & model,
                          const std::string & token,
                          const std::string & scratch_dir,
                          const std::string & models_dir,
                          const LoadedSession & loaded,
                          json & out,
                          std::string & error,
                          const ModelEstimate & estimate) {
    out = json{
        {"repo", ref.repo},     {"revision", ref.revision},    {"name", model.name},          {"quant", model.quant},
        {"bytes", model.bytes}, {"files", model.files.size()}, {"complete", model.complete()}};
    if (!model.projector.path.empty())
        out["projector"] = json{{"path", model.projector.path}, {"bytes", model.projector.bytes}};
    return inspect_remote_files(net, remote_files(endpoint, ref, model), token, scratch_dir, models_dir, loaded, out,
                                error, estimate);
}

namespace {

VariantCheck variant_check(const json & out, uint64_t bytes) {
    VariantCheck c;
    c.bytes = bytes;
    const json & v = out.contains("verdict") ? out["verdict"] : json::object();
    c.runs = v.value("runs_here", false);
    if (out.contains("estimate") && out["estimate"].is_object() && out["estimate"].contains("tok_s") &&
        out["estimate"]["tok_s"].is_number()) {
        c.priced = true;
        c.tok_s = out["estimate"]["tok_s"].get<double>();
    }
    return c;
}

bool cached_header(HttpFetch & net,
                   const std::vector<RemoteFile> & files,
                   const std::string & scratch_dir,
                   HeaderCache & cache,
                   RemoteHeader & h,
                   std::string & error) {
    const std::string key = files.empty() ? std::string() : files.front().url;
    if (cache.find(key, h)) return true;
    if (!read_remote_header(net, files, "", scratch_dir, h, error)) return false;
    cache.put(key, h);
    return true;
}

} // namespace

bool inspect_family(HttpFetch & net,
                    const std::string & endpoint,
                    const HfRef & ref,
                    const std::vector<HfModel> & variants,
                    const std::string & family_id,
                    const std::string & scratch_dir,
                    const std::string & models_dir,
                    const LoadedSession & loaded,
                    HeaderCache & cache,
                    json & out,
                    std::string & error,
                    const ModelEstimate & estimate) {
    if (variants.empty()) {
        error = "the family has no model";
        return false;
    }
    const MachineNow machine = machine_now(models_dir);
    // One header, the median variant's: the others are the same weights at other sizes.
    const size_t mid = (variants.size() - 1) / 2;
    RemoteHeader ref_h;
    const std::vector<RemoteFile> ref_files = remote_files(endpoint, ref, variants[mid]);
    if (!cached_header(net, ref_files, scratch_dir, cache, ref_h, error)) return false;
    int headers_read = 1;

    std::vector<json> judged(variants.size());
    std::vector<VariantCheck> checks;
    const uint64_t ref_bytes = variants[mid].bytes;
    const auto profile_of = [&](size_t i) {
        return ref_h.ok && ref_bytes > 0 && i != mid
                   ? scaled_profile(ref_h.model, (double) variants[i].bytes / (double) ref_bytes)
                   : ref_h.model;
    };
    // The bits floor holds where the family offers the model at the floor or more: a model that
    // exists only below it was made that way (model_pick.h: offer_here).
    bool floor = false;
    for (size_t i = 0; i < variants.size() && !floor; ++i)
        floor = weight_bits(profile_of(i)) >= k_min_bits_per_weight;
    for (size_t i = 0; i < variants.size(); ++i) {
        RemoteHeader h = ref_h;
        h.model = profile_of(i);
        json j;
        judge_remote_files(h, remote_files(endpoint, ref, variants[i]), models_dir, loaded, machine, j, estimate,
                           floor);
        checks.push_back(variant_check(j, variants[i].bytes));
        judged[i] = std::move(j);
    }

    std::vector<bool> real(variants.size(), false);
    real[mid] = true;
    std::string confirm_error;
    const auto confirm = [&](size_t i, VariantCheck & c) {
        if (real[i]) return true;
        RemoteHeader h;
        const std::vector<RemoteFile> files = remote_files(endpoint, ref, variants[i]);
        if (!cached_header(net, files, scratch_dir, cache, h, confirm_error)) return false;
        ++headers_read;
        json j;
        judge_remote_files(h, files, models_dir, loaded, machine, j, estimate, floor);
        c = variant_check(j, variants[i].bytes);
        judged[i] = std::move(j);
        real[i] = true;
        return true;
    };
    int confirmed = 0;
    bool failed = false;
    int pick = pick_confirmed(checks, confirm, confirmed, failed);
    if (failed) {
        error = confirm_error;
        return false;
    }
    // Nothing runs here: the smallest says so, in its own words.
    if (pick < 0) {
        VariantCheck c;
        if (!confirm(0, c)) {
            error = confirm_error;
            return false;
        }
        pick = 0;
    }
    const HfModel & m = variants[(size_t) pick];
    const CatalogEntry e = hf_catalog_entry(endpoint, ref, m);
    out = judged[(size_t) pick];
    out["id"] = family_id;
    out["title"] = e.title;
    out["quant"] = m.quant;
    out["bytes"] = m.bytes;
    out["files"] = m.files.size();
    out["picked"] = json{{"id", e.id}, {"name", m.name}, {"quant", m.quant}, {"bytes", m.bytes}};
    out["weighed"] = variants.size();
    out["headers_read"] = headers_read;
    return true;
}

} // namespace bmoe::server
