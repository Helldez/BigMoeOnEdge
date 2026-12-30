#include "hf_repo.h"

#include "text_util.h"
#include "download_policy.h"
#include "model_files.h"

#include <algorithm>
#include <cctype>
#include <map>
#include <set>

namespace bmoe::server {

namespace {

bool segment_char(char c) {
    return std::isalnum((unsigned char) c) || c == '.' || c == '_' || c == '-' || c == '+';
}

// One path segment as a file name on disk and in a URL: nothing that escapes a folder or needs
// escaping. "." and ".." are segments that name a folder, not a file, and are refused with the
// empty one.
bool valid_segment(const std::string & s) {
    if (s.empty() || s == "." || s == "..") return false;
    return std::all_of(s.begin(), s.end(), segment_char);
}

bool valid_repo(const std::string & repo) {
    const size_t slash = repo.find('/');
    if (slash == std::string::npos || repo.find('/', slash + 1) != std::string::npos) return false;
    const std::string owner = repo.substr(0, slash), name = repo.substr(slash + 1);
    return valid_segment(owner) && valid_segment(name) && owner[0] != '.' && name[0] != '.';
}

bool valid_path(const std::string & path) {
    if (path.empty() || path.front() == '/' || path.back() == '/') return false;
    size_t i = 0;
    while (i <= path.size()) {
        const size_t j = path.find('/', i);
        const std::string seg = path.substr(i, j == std::string::npos ? std::string::npos : j - i);
        if (!valid_segment(seg)) return false;
        if (j == std::string::npos) break;
        i = j + 1;
    }
    return true;
}

bool strip_prefix(std::string & s, const char * prefix) {
    const size_t n = std::char_traits<char>::length(prefix);
    if (s.compare(0, n, prefix) != 0) return false;
    s.erase(0, n);
    return true;
}

std::vector<std::string> split(const std::string & s, char sep) {
    std::vector<std::string> out;
    size_t i = 0;
    while (true) {
        const size_t j = s.find(sep, i);
        out.push_back(s.substr(i, j == std::string::npos ? std::string::npos : j - i));
        if (j == std::string::npos) break;
        i = j + 1;
    }
    return out;
}

std::string base_name(const std::string & path) {
    const size_t slash = path.find_last_of('/');
    return slash == std::string::npos ? path : path.substr(slash + 1);
}

std::string dir_name(const std::string & path) {
    const size_t slash = path.find_last_of('/');
    return slash == std::string::npos ? "" : path.substr(0, slash + 1);
}

std::string mib(uint64_t b) {
    return std::to_string(b >> 20) + " MiB";
}

} // namespace

bool parse_hf_ref(const std::string & text, HfRef & out, std::string & error) {
    std::string s = trim(text);
    const size_t q = s.find_first_of("?#");
    if (q != std::string::npos) s.erase(q);
    strip_prefix(s, "https://") || strip_prefix(s, "http://");
    if (strip_prefix(s, "huggingface.co/") || strip_prefix(s, "www.huggingface.co/") || strip_prefix(s, "hf.co/")) {
        // the site's own prefixes for a model page are not part of the id
        strip_prefix(s, "models/");
    } else if (s.find("://") != std::string::npos || s.find('.') < s.find('/')) {
        // another host, or a host-looking first segment: not a repository id and not this site
        error = "not a Hugging Face repository id or URL: " + trim(text);
        return false;
    }
    while (!s.empty() && s.back() == '/')
        s.pop_back();
    std::vector<std::string> parts = split(s, '/');
    if (parts.size() < 2) {
        error = "a repository id is owner/name";
        return false;
    }
    HfRef r;
    r.repo = parts[0] + "/" + parts[1];
    if (!valid_repo(r.repo)) {
        error = "a repository id is owner/name, each of letters, digits, '.', '_' or '-'";
        return false;
    }
    if (parts.size() > 2) {
        // /tree/<rev>[/<folder>], /blob/<rev>/<path>, /resolve/<rev>/<path>
        const std::string & kind = parts[2];
        if ((kind != "tree" && kind != "blob" && kind != "resolve") || parts.size() < 4) {
            error = "after the repository, a URL names /tree, /blob or /resolve and a revision";
            return false;
        }
        r.revision = parts[3];
        if (!valid_segment(r.revision)) {
            error = "the revision is not a branch, tag or commit name";
            return false;
        }
        if (parts.size() > 4) {
            std::string path = parts[4];
            for (size_t i = 5; i < parts.size(); ++i)
                path += "/" + parts[i];
            if (!valid_path(path)) {
                error = "the path inside the repository has a segment this server does not accept";
                return false;
            }
            if (kind != "tree") r.file = path;
        }
    }
    out = r;
    return true;
}

namespace {

// A token that reads as a quantization: Q4_K_M, IQ2_M, Q8_0, BF16, F16, F32, MXFP4.
bool quant_token(const std::string & up) {
    if (up == "BF16" || up == "F16" || up == "F32" || up == "MXFP4" || up == "NVFP4") return true;
    size_t i = 0;
    if (up.compare(0, 2, "IQ") == 0)
        i = 2;
    else if (up.compare(0, 1, "Q") == 0)
        i = 1;
    else
        return false;
    if (i >= up.size() || !std::isdigit((unsigned char) up[i])) return false;
    return std::all_of(up.begin() + (long) i, up.end(),
                       [](char c) { return std::isalnum((unsigned char) c) || c == '_'; });
}

} // namespace

std::string quant_from_name(const std::string & name) {
    // The last '-' token of the stem (shard suffix and extension off) that reads as a
    // quantization, with an unsloth "UD-" prefix kept when it precedes one.
    std::string stem = base_name(name);
    ShardName sh;
    if (parse_shard_name(stem, sh))
        stem = sh.stem;
    else if (lower(stem).size() > 5 && lower(stem).compare(stem.size() - 5, 5, ".gguf") == 0)
        stem.erase(stem.size() - 5);
    std::string up = stem;
    for (char & c : up)
        c = (char) std::toupper((unsigned char) c);
    const std::vector<std::string> toks = split(up, '-');
    for (size_t i = toks.size(); i-- > 0;) {
        if (!quant_token(toks[i])) continue;
        return (i > 0 && toks[i - 1] == "UD" ? "UD-" : "") + toks[i];
    }
    return "";
}

bool parse_hf_tree(const json & tree, std::vector<HfModel> & out, std::string & error) {
    out.clear();
    if (!tree.is_array()) {
        error = tree.is_object() && tree.contains("error") && tree["error"].is_string()
                    ? tree["error"].get<std::string>()
                    : "the listing is not an array of files";
        return false;
    }
    // Shards group by folder and stem, as model_files.h groups a directory; a set's order is its index.
    struct Group {
        std::string first; // path of shard 1, or the lone file
        int count = 1;
        std::map<int, HfFile> shards;
        HfFile lone;
        bool split = false;
    };
    std::map<std::string, Group> groups;
    for (const json & e : tree) {
        if (!e.is_object() || e.value("type", "") != "file" || !e.contains("path") || !e["path"].is_string()) continue;
        const std::string path = e["path"].get<std::string>();
        if (!is_gguf_name(base_name(path)) || !valid_path(path)) continue;
        HfFile f;
        f.path = path;
        if (e.contains("size") && e["size"].is_number_unsigned()) f.bytes = e["size"].get<uint64_t>();
        if (f.bytes == 0 && e.contains("lfs") && e["lfs"].is_object() && e["lfs"].value("size", (uint64_t) 0))
            f.bytes = e["lfs"]["size"].get<uint64_t>();
        // An LFS file's oid is the SHA-256 of its content: the digest a download is checked against.
        if (e.contains("lfs") && e["lfs"].is_object() && e["lfs"].contains("oid") && e["lfs"]["oid"].is_string() &&
            is_sha256_hex(e["lfs"]["oid"].get<std::string>()))
            f.sha256 = e["lfs"]["oid"].get<std::string>();
        ShardName sh;
        if (parse_shard_name(base_name(path), sh)) {
            Group & g = groups[dir_name(path) + sh.stem + "#split"];
            g.split = true;
            g.count = sh.count;
            g.first = dir_name(path) + shard_file_name(sh.stem, 1, sh.count);
            g.shards[sh.index] = f;
        } else {
            Group & g = groups[path];
            g.first = path;
            g.lone = f;
        }
    }
    for (auto & kv : groups) {
        Group & g = kv.second;
        HfModel m;
        m.name = g.first;
        m.count = g.count;
        if (g.split) {
            for (auto & s : g.shards)
                m.files.push_back(s.second);
        } else {
            m.files.push_back(g.lone);
        }
        for (const HfFile & f : m.files)
            m.bytes += f.bytes;
        m.quant = quant_from_name(m.name);
        m.role = file_role_name(file_role_hint(m.name));
        out.push_back(std::move(m));
    }
    std::sort(out.begin(), out.end(), [](const HfModel & a, const HfModel & b) {
        const bool am = a.role == "model", bm = b.role == "model";
        return am != bm ? am : a.role != b.role ? a.role < b.role : a.name < b.name;
    });
    return true;
}

std::string hf_file_name(const HfFile & f) {
    return f.save_as.empty() ? base_name(f.path) : f.save_as;
}

void pair_projectors(const HfRef & ref, std::vector<HfModel> & models) {
    const std::string projector = file_role_name(FileRole::Projector), model = file_role_name(FileRole::Model);
    std::string repo = ref.repo;
    std::replace(repo.begin(), repo.end(), '/', '_');
    std::vector<HfFile> projectors;
    for (HfModel & m : models)
        if (m.role == projector && m.count == 1 && m.complete()) {
            m.files.front().save_as = repo + "-" + base_name(m.files.front().path);
            projectors.push_back(m.files.front());
        }
    // What a projector's name says of its model: the name without the role and the precision.
    const auto names_model = [](const HfFile & p, const std::string & key) {
        std::string own = name_key(base_name(p.path));
        for (const std::string & part : {std::string("mmproj"), std::string("gguf"), name_key(quant_from_name(p.path))})
            if (const size_t at = part.empty() ? std::string::npos : own.find(part); at != std::string::npos)
                own.erase(at, part.size());
        return !own.empty() && key.find(own) != std::string::npos;
    };
    for (HfModel & m : models) {
        if (m.role != model) continue;
        const std::string dir = dir_name(m.name), key = name_key(base_name(m.name));
        const auto rank = [&](const HfFile & p) {
            return std::make_tuple(names_model(p, key), dir_name(p.path).size(), UINT64_MAX - p.bytes);
        };
        for (const HfFile & p : projectors) {
            const std::string above = dir_name(p.path); // with its slash, "" for the repository itself
            if (dir.compare(0, above.size(), above) != 0) continue;
            if (m.projector.path.empty() || rank(p) > rank(m.projector)) m.projector = p;
        }
    }
}

std::vector<HfFile> hf_stand_in_candidates(const std::vector<HfModel> & models, size_t max) {
    std::vector<HfFile> out;
    const bool wanted = std::any_of(models.begin(), models.end(), [](const HfModel & m) { return !m.complete(); });
    if (!wanted) return out;
    for (const HfModel & m : models) {
        if (out.size() >= max) break;
        ShardName sh;
        if (m.count == 1 && m.files.size() == 1 && !parse_shard_name(base_name(m.name), sh)) out.push_back(m.files[0]);
    }
    return out;
}

void complete_split_sets(std::vector<HfModel> & models, const std::vector<HfSplitPart> & parts, size_t max_ways) {
    std::vector<HfModel> out;
    std::vector<std::string> used;
    for (const HfModel & m : models) {
        ShardName first;
        if (m.complete() || !parse_shard_name(base_name(m.name), first)) {
            out.push_back(m);
            continue;
        }
        // The set's files by index, and for each index it lacks, the parts that declare it.
        std::map<int, HfFile> have;
        for (const HfFile & f : m.files) {
            ShardName sh;
            if (parse_shard_name(base_name(f.path), sh)) have[sh.index] = f;
        }
        std::vector<std::pair<int, std::vector<const HfSplitPart *>>> missing;
        bool completable = true;
        for (int k = 1; k <= m.count && completable; ++k) {
            if (have.count(k)) continue;
            std::vector<const HfSplitPart *> by;
            for (const HfSplitPart & p : parts)
                if (p.split_count == m.count && p.split_no == k - 1) by.push_back(&p);
            completable = !by.empty();
            missing.push_back({k, by});
        }
        if (!completable || missing.empty()) {
            out.push_back(m);
            continue;
        }
        // Every way of completing it, in the parts' order, as an odometer over the missing shards.
        std::vector<size_t> pick(missing.size(), 0);
        for (size_t ways = 0; ways < max_ways; ++ways) {
            HfModel v = m;
            std::map<int, HfFile> files = have;
            for (size_t i = 0; i < missing.size(); ++i) {
                const HfSplitPart & p = *missing[i].second[pick[i]];
                HfFile f = p.file;
                f.save_as = shard_file_name(first.stem, missing[i].first, m.count);
                files[missing[i].first] = f;
                v.name += "+" + p.file.path;
                const std::string q = quant_from_name(p.file.path);
                if (!q.empty() && q != v.quant) v.quant += (v.quant.empty() ? "" : " + ") + q;
                used.push_back(p.file.path);
            }
            v.files.clear();
            v.bytes = 0;
            for (auto & kv : files) {
                v.files.push_back(kv.second);
                v.bytes += kv.second.bytes;
            }
            out.push_back(std::move(v));
            size_t i = 0;
            while (i < pick.size() && ++pick[i] == missing[i].second.size())
                pick[i++] = 0;
            if (i == pick.size()) break;
        }
    }
    // A part that completed a set is a shard of it, not a model of its own.
    out.erase(std::remove_if(out.begin(), out.end(),
                             [&](const HfModel & m) {
                                 return m.count == 1 && m.files.size() == 1 &&
                                        std::find(used.begin(), used.end(), m.files[0].path) != used.end();
                             }),
              out.end());
    models = std::move(out);
}

namespace {

// RFC 3986: the unreserved characters as they are, every other byte as %XX.
std::string percent_encode(const std::string & text) {
    static const char * hex = "0123456789ABCDEF";
    std::string out;
    for (unsigned char c : text) {
        if (std::isalnum(c) || c == '-' || c == '.' || c == '_' || c == '~') {
            out += (char) c;
        } else {
            out += '%';
            out += hex[c >> 4];
            out += hex[c & 15];
        }
    }
    return out;
}

} // namespace

std::string base_model_of(const json & tags) {
    // "base_model:quantized:owner/name" says what a gguf repository was quantized from; without it,
    // a single "base_model:owner/name" does. Several bases (a merge) or none name no one model.
    std::set<std::string> quantized, plain;
    for (const json & t : tags) {
        if (!t.is_string()) continue;
        const std::string s = t.get<std::string>();
        static const std::string q = "base_model:quantized:", b = "base_model:";
        if (s.rfind(q, 0) == 0 && valid_repo(s.substr(q.size())))
            quantized.insert(s.substr(q.size()));
        else if (s.rfind(b, 0) == 0 && s.find(':', b.size()) == std::string::npos && valid_repo(s.substr(b.size())))
            plain.insert(s.substr(b.size()));
    }
    if (quantized.size() == 1) return *quantized.begin();
    if (quantized.empty() && plain.size() == 1) return *plain.begin();
    return "";
}

std::vector<std::string> parents_of(const json & tags) {
    // "base_model:owner/name" and "base_model:<relation>:owner/name" (finetune, adapter, merge): each
    // relation but quantized names a model this one was made from.
    std::set<std::string> out;
    static const std::string b = "base_model:", q = "quantized:";
    if (!tags.is_array()) return {};
    for (const json & t : tags) {
        if (!t.is_string()) continue;
        const std::string s = t.get<std::string>();
        if (s.rfind(b, 0) != 0) continue;
        std::string rest = s.substr(b.size());
        if (rest.rfind(q, 0) == 0) continue;
        const size_t colon = rest.find(':');
        if (colon != std::string::npos) rest = rest.substr(colon + 1);
        if (valid_repo(rest)) out.insert(rest);
    }
    return {out.begin(), out.end()};
}

std::string hf_model_tags_url(const std::string & endpoint, const std::string & repo) {
    return endpoint + "/api/models/" + repo + "?" + percent_encode("expand[]") + "=tags&" + percent_encode("expand[]") +
           "=createdAt";
}

std::string hf_search_url(const std::string & endpoint, const std::string & query, int limit) {
    // `expand[]` replaces the default fields rather than adding to them, so every field read below
    // is named; the brackets are percent-encoded like the query.
    std::string url = endpoint + "/api/models?search=" + percent_encode(query) +
                      "&filter=gguf&sort=downloads&direction=-1&limit=" + std::to_string(limit);
    for (const char * field : {"downloads", "likes", "lastModified", "gated"})
        url += "&" + percent_encode("expand[]") + "=" + field;
    return url;
}

std::string
hf_author_url(const std::string & endpoint, const std::string & author, const std::string & sort, int limit) {
    std::string url = endpoint + "/api/models?author=" + percent_encode(author) +
                      "&filter=gguf&sort=" + percent_encode(sort) + "&direction=-1&limit=" + std::to_string(limit);
    for (const char * field : {"downloads", "likes", "lastModified", "gated", "sha", "pipeline_tag", "tags"})
        url += "&" + percent_encode("expand[]") + "=" + field;
    return url;
}

bool parse_hf_search(const json & hits, std::vector<HfRepoHit> & out, std::string & error) {
    out.clear();
    if (!hits.is_array()) {
        error = hits.is_object() && hits.contains("error") && hits["error"].is_string()
                    ? hits["error"].get<std::string>()
                    : "the search answer is not a list";
        return false;
    }
    for (const json & h : hits) {
        if (!h.is_object() || !h.contains("id") || !h["id"].is_string()) continue;
        HfRepoHit r;
        r.id = h["id"].get<std::string>();
        if (!valid_repo(r.id)) continue; // a name this server could not list anyway
        if (h.contains("downloads") && h["downloads"].is_number_unsigned())
            r.downloads = h["downloads"].get<uint64_t>();
        if (h.contains("likes") && h["likes"].is_number_unsigned()) r.likes = h["likes"].get<uint64_t>();
        if (h.contains("lastModified") && h["lastModified"].is_string())
            r.modified = h["lastModified"].get<std::string>();
        // The site says "auto", "manual" or false; anything that is not false or absent gates.
        if (h.contains("gated"))
            r.gated = !(h["gated"].is_boolean() && !h["gated"].get<bool>()) && !h["gated"].is_null();
        if (h.contains("sha") && h["sha"].is_string()) r.sha = h["sha"].get<std::string>();
        if (h.contains("pipeline_tag") && h["pipeline_tag"].is_string())
            r.pipeline_tag = h["pipeline_tag"].get<std::string>();
        if (h.contains("tags") && h["tags"].is_array()) r.base_model = base_model_of(h["tags"]);
        out.push_back(std::move(r));
    }
    return true;
}

std::string hf_tree_url(const std::string & endpoint, const HfRef & ref) {
    return endpoint + "/api/models/" + ref.repo + "/tree/" + ref.revision + "?recursive=true";
}

std::string hf_resolve_url(const std::string & endpoint, const HfRef & ref, const std::string & path) {
    return endpoint + "/" + ref.repo + "/resolve/" + ref.revision + "/" + path + "?download=true";
}

bool is_hf_catalog_id(const std::string & id) {
    return id.compare(0, 3, "hf:") == 0;
}

CatalogEntry hf_catalog_entry(const std::string & endpoint, const HfRef & ref, const HfModel & model) {
    CatalogEntry e;
    e.id = "hf:" + ref.repo + "/" + model.name;
    std::string title = base_name(model.files.empty() ? model.name : model.files.front().path);
    ShardName sh;
    if (parse_shard_name(title, sh))
        title = sh.stem;
    else if (title.size() > 5)
        title.erase(title.size() - 5); // ".gguf"
    e.title = title;
    e.quant = model.quant;
    e.blurb = "From Hugging Face: " + ref.repo + (ref.revision == "main" ? "" : " at " + ref.revision);
    for (const HfFile & f : model.files)
        e.files.push_back({hf_file_name(f), hf_resolve_url(endpoint, ref, f.path), f.bytes, f.sha256});
    if (const HfFile & p = model.projector; !p.path.empty())
        e.files.push_back({hf_file_name(p), hf_resolve_url(endpoint, ref, p.path), p.bytes, p.sha256, true});
    return e;
}

namespace {

FitVerdict verdict_parts(const FitInputs & in) {
    FitVerdict v;
    const uint64_t needed = (in.file_bytes > in.present_bytes ? in.file_bytes - in.present_bytes : 0) + in.beside_bytes;
    if (in.disk_free == 0) {
        v.disk = "free space in the models folder could not be read";
    } else if (needed > in.disk_free) {
        v.downloadable = false;
        v.disk = "needs " + mib(needed) + " of disk and the models folder has " + mib(in.disk_free) +
                 " free: " + mib(needed - in.disk_free) + " short";
    } else {
        v.disk = "needs " + mib(needed) + " of disk" +
                 (in.present_bytes ? " (" + mib(in.present_bytes) + " already here)" : "") +
                 "; the models folder has " + mib(in.disk_free) + " free";
    }
    if (!in.readable) {
        v.mode = "not readable";
        v.fit = "unknown";
        v.headline = "Nothing could be read about this file";
        v.summary = "Nothing could be read about this file, so it could not be checked.";
        v.memory = "the file's header could not be read, so nothing about it is known";
        return v;
    }
    if (in.role != "model") {
        // What each companion is, for the file alone: the ones a model here uses may be downloaded.
        struct Companion {
            const char * role;
            bool useful;
            const char *headline, *summary, *memory;
        };
        static const Companion companions[] = {
            {"projector", true, "Not a model on its own: a projector",
             "Not a model on its own: it gives image input to the model it is downloaded beside.",
             "a multimodal projector, by its header: downloaded beside the model of the same conversion, "
             "it gives that model image input (the server pairs the two by their headers)"},
            {"adapter", true, "Not a model on its own: a LoRA adapter",
             "Not a model on its own: it changes how the model it was made for answers, once you choose it.",
             "a LoRA adapter, by its header: downloaded, it is offered on the models it was made for"},
            {"draft", true, "Not a model on its own: a draft file",
             "Not a model on its own: downloaded beside the model it was made for, it can make that model answer "
             "faster.",
             "a draft file, by its header (an MTP head or a draft model): downloaded beside the model it was "
             "trained for, it proposes tokens that model checks, and the plan drafts with it where that is "
             "faster (the server pairs the two by their headers)"},
            {"", false, "Not a model to chat with", "Not a model to chat with.",
             "by its header this is no language model: it declares no transformer blocks to run, or a "
             "file type other than a model"},
        };
        const Companion * c = companions;
        while (*c->role && in.role != c->role)
            ++c;
        v.mode = "not a model";
        v.fit = c->useful ? "companion" : "not_a_model";
        v.headline = c->headline;
        v.summary = c->summary;
        v.memory = c->memory;
        v.downloadable = v.downloadable && c->useful;
        v.tone = c->useful ? "" : "err";
        return v;
    }

    // The budget the load would meet: what is free now, plus what the loaded session gives back.
    uint64_t budget = in.budget;
    std::string credit;
    if (in.budget && !in.session_model.empty()) {
        if (in.session_held) {
            budget = in.budget + in.session_held;
            if (in.memory_total && budget > in.memory_total) budget = in.memory_total;
            credit = " (" + mib(budget - in.budget) + " of it held now by " + in.session_model +
                     ", which loading this model unloads first)";
        } else {
            credit = " (measured with " + in.session_model +
                     " loaded, which loading this model unloads first, so more may be free than this says)";
        }
    }
    v.budget = budget;

    // A model that runs whole from its file, in a person's words: held in memory where it fits what
    // is free now, slow where it does not, and no claim where the free memory is not known.
    const auto whole_model = [&](FitVerdict & w) {
        if (!budget) {
            w.summary = "Runs here. The memory free now could not be read, so its speed is not known.";
        } else if (in.file_bytes <= budget) {
            w.summary = "Runs here, whole in memory: the fastest answers.";
            w.tone = "ok";
        } else {
            w.summary = "Runs here, but it is larger than the memory free now: expect slow answers.";
            w.tone = "warn";
        }
    };

    if (!in.is_moe) {
        v.mode = "plain mmap";
        v.fit = "no_streaming";
        v.headline = budget && in.file_bytes <= budget ? "Runs here without streaming, whole in memory"
                                                       : "Runs here without streaming, read from the file";
        v.memory =
            "a dense model: this engine runs it whole from the file, nothing is streamed" +
            (budget ? std::string("; it is ") + mib(in.file_bytes) + " against " + mib(budget) +
                          " this process may hold" + credit + ", " +
                          (in.file_bytes <= budget
                               ? "so it fits in memory"
                               : "so the parts the system cannot hold are read back from the file as they are used")
                    : std::string());
        whole_model(v);
        return v;
    }
    if (!in.streamable) {
        v.mode = "plain mmap";
        v.fit = "no_streaming";
        v.headline = "Runs here without streaming";
        v.memory = "a MoE model whose experts this engine does not stream" +
                   (in.refusal.empty() ? std::string() : ": " + in.refusal) + "; it runs whole from the file";
        whole_model(v);
        return v;
    }
    v.mode = "streams";
    v.fit = "fits";
    v.headline = "Fits here: the experts stream from flash";
    // What stays resident is the plan's: the dense weights but the tables it leaves mapped.
    const uint64_t mapped = std::min(in.mapped_bytes, in.dense_bytes);
    const uint64_t resident = in.dense_bytes - mapped;
    v.memory = "the experts stream from flash and " + mib(resident) + " stays resident" +
               (mapped ? " (the " + mib(mapped) + " of tables read a row at a time stay on the file)" : std::string()) +
               ", plus a cache of at least one token cycle (" + mib(in.token_cycle) + ")";
    if (budget) {
        const uint64_t floor = resident + in.token_cycle;
        v.memory += floor <= budget ? "; that fits in the " + mib(budget) + " this process may hold" + credit +
                                          ", and the plan sizes the cache from the rest"
                                    : "; that is more than the " + mib(budget) + " this process may hold" + credit +
                                          ", so the plan will decline or run it slowly";
        if (floor > budget) {
            v.fit = "will_not_fit";
            v.headline = "Will not fit in the memory this process may hold";
            v.summary = "Too large for the memory free here now: it may not start, or answer very slowly.";
            v.tone = "err";
        } else {
            v.summary = in.file_bytes <= budget
                            ? "Runs here, within the memory free now."
                            : "Runs here. It is larger than the memory free now, so it reads the parts it needs from "
                              "storage as it answers.";
            v.tone = "ok";
        }
    } else {
        // It streams, but whether its floor fits is not known: no colour of a fit it may not be.
        v.fit = "unknown";
        v.headline = "Streams from flash; the memory free here could not be read";
        v.summary = "Runs here, reading the parts it needs from storage. The memory free now could not be read, so "
                    "its speed is not known.";
    }
    return v;
}

} // namespace

FitVerdict fit_verdict(const FitInputs & in) {
    FitVerdict v = verdict_parts(in);
    // A file the disk cannot take is not downloaded whatever it would do in memory, and a file that
    // is no model says that first.
    if (!v.downloadable && v.fit != "not_a_model") {
        v.fit = "no_disk";
        v.headline = "Will not fit on this disk";
        v.summary = "Not enough free storage here to download it.";
        v.tone = "err";
    }
    return v;
}

} // namespace bmoe::server
