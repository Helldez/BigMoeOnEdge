#include "model_discover.h"

#include "agent_store.h"

#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstdio>
#include <fstream>
#include <set>
#include <sstream>

namespace bmoe::server {

namespace {

constexpr int kSourcesVersion = 1;
constexpr int kCacheVersion = 1;

std::string upper(std::string s) {
    for (char & c : s)
        c = (char) std::toupper((unsigned char) c);
    return s;
}

bool account_name(const std::string & s) {
    return !s.empty() && s[0] != '.' && std::all_of(s.begin(), s.end(), [](char c) {
        return std::isalnum((unsigned char) c) || c == '.' || c == '_' || c == '-';
    });
}

bool sort_name(const std::string & s) {
    return !s.empty() && std::all_of(s.begin(), s.end(), [](char c) { return std::isalpha((unsigned char) c); });
}

// A count from the file within [1, hi]; a warning and the default otherwise.
void read_count(const json & o, const char * key, int hi, int & out, std::vector<std::string> & warnings) {
    if (!o.contains(key)) return;
    if (!o[key].is_number_integer() || o[key].get<long long>() < 1 || o[key].get<long long>() > hi) {
        warnings.push_back(std::string("sources: ") + key + " must be a whole number from 1 to " + std::to_string(hi));
        return;
    }
    out = (int) o[key].get<long long>();
}

void read_gib(const json & o, const char * key, uint64_t & out, std::vector<std::string> & warnings) {
    if (!o.contains(key)) return;
    if (!o[key].is_number() || o[key].get<double>() < 0 || !std::isfinite(o[key].get<double>())) {
        warnings.push_back(std::string("sources: ") + key + " must be a number of GiB, 0 or more");
        return;
    }
    out = (uint64_t) std::llround(o[key].get<double>() * (double) (1ull << 30));
}

void read_strings(const json & o,
                  const char * key,
                  std::vector<std::string> & out,
                  std::vector<std::string> & warnings) {
    if (!o.contains(key)) return;
    if (!o[key].is_array()) {
        warnings.push_back(std::string("sources: ") + key + " must be a list of strings");
        return;
    }
    out.clear();
    for (const json & v : o[key])
        if (v.is_string() && !v.get<std::string>().empty()) out.push_back(v.get<std::string>());
}

std::string sources_key(const DiscoverSources & s) {
    json p = json::array();
    for (const DiscoverPublisher & x : s.publishers)
        p.push_back({x.author, x.repos, x.sort});
    const DiscoverRules & r = s.rules;
    return json{p, r.sort, r.repos_per_publisher, r.max_entries, r.min_bytes, r.max_bytes, r.quants, r.pipeline_tags}
        .dump();
}

} // namespace

bool parse_discover_sources(const json & doc,
                            DiscoverSources & out,
                            std::vector<std::string> & warnings,
                            std::string & error) {
    if (!doc.is_object()) {
        error = "the sources file is not a JSON object";
        return false;
    }
    if (doc.value("version", 0) != kSourcesVersion) {
        error = "the sources file is not version " + std::to_string(kSourcesVersion);
        return false;
    }
    DiscoverSources s;
    if (doc.contains("rules")) {
        const json & r = doc["rules"];
        if (!r.is_object()) {
            error = "rules must be an object";
            return false;
        }
        if (r.contains("sort")) {
            if (r["sort"].is_string() && sort_name(r["sort"].get<std::string>()))
                s.rules.sort = r["sort"].get<std::string>();
            else
                warnings.push_back("sources: rules.sort must be a field name the site sorts by");
        }
        read_count(r, "repos_per_publisher", kDiscoverMaxReposPerPublisher, s.rules.repos_per_publisher, warnings);
        read_count(r, "max_entries", kDiscoverMaxEntries, s.rules.max_entries, warnings);
        read_gib(r, "min_gib", s.rules.min_bytes, warnings);
        read_gib(r, "max_gib", s.rules.max_bytes, warnings);
        read_strings(r, "quants", s.rules.quants, warnings);
        read_strings(r, "pipeline_tags", s.rules.pipeline_tags, warnings);
    }
    if (s.rules.quants.empty()) {
        error = "rules.quants names no quantization to take";
        return false;
    }
    if (!doc.contains("publishers") || !doc["publishers"].is_array()) {
        error = "publishers must be a list";
        return false;
    }
    std::set<std::string> seen;
    for (const json & p : doc["publishers"]) {
        if (!p.is_object() || !p.contains("author") || !p["author"].is_string() ||
            !account_name(p["author"].get<std::string>())) {
            warnings.push_back("sources: a publisher without a valid author is skipped");
            continue;
        }
        DiscoverPublisher d;
        d.author = p["author"].get<std::string>();
        if (!seen.insert(d.author).second) continue;
        read_count(p, "repos", kDiscoverMaxReposPerPublisher, d.repos, warnings);
        if (p.contains("sort")) {
            if (p["sort"].is_string() && sort_name(p["sort"].get<std::string>()))
                d.sort = p["sort"].get<std::string>();
            else
                warnings.push_back("sources: " + d.author + ": sort must be a field name the site sorts by");
        }
        s.publishers.push_back(std::move(d));
    }
    if (s.publishers.empty()) {
        error = "the sources file names no publisher";
        return false;
    }
    out = std::move(s);
    return true;
}

bool pick_discovered(const std::vector<HfModel> & models, const DiscoverRules & rules, HfModel & out) {
    for (const std::string & q : rules.quants) {
        const std::string want = upper(q);
        for (const HfModel & m : models) {
            if (m.role != "model" || !m.complete() || upper(m.quant) != want) continue;
            if (rules.min_bytes && m.bytes < rules.min_bytes) continue;
            if (rules.max_bytes && m.bytes > rules.max_bytes) continue;
            out = m;
            return true;
        }
    }
    return false;
}

bool discover_hit_wanted(const HfRepoHit & hit, const DiscoverRules & rules) {
    if (hit.gated || hit.sha.empty()) return false;
    if (hit.pipeline_tag.empty() || rules.pipeline_tags.empty()) return true;
    return std::find(rules.pipeline_tags.begin(), rules.pipeline_tags.end(), hit.pipeline_tag) !=
           rules.pipeline_tags.end();
}

CatalogEntry discovered_entry(const std::string & endpoint, const DiscoveredModel & d) {
    HfRef ref;
    ref.repo = d.repo;
    ref.revision = d.revision;
    CatalogEntry e = hf_catalog_entry(endpoint, ref, d.model);
    e.blurb = "Found on Hugging Face: " + d.repo;
    return e;
}

json discovered_json(const std::string & endpoint, const DiscoveredModel & d) {
    const CatalogEntry e = discovered_entry(endpoint, d);
    json files = json::array();
    for (const CatalogFile & f : e.files)
        files.push_back({{"name", f.name}, {"url", f.url}, {"bytes", f.bytes}, {"sha256", f.sha256}});
    return json{{"id", e.id},
                {"title", e.title},
                {"quant", e.quant},
                {"bytes", d.model.bytes},
                {"blurb", e.blurb},
                {"files", files},
                {"publisher", d.publisher},
                {"repo", d.repo},
                {"revision", d.revision},
                {"name", d.model.name},
                {"downloads", d.downloads},
                {"likes", d.likes},
                {"modified", d.modified},
                {"pipeline_tag", d.pipeline_tag}};
}

json discovered_record(const DiscoveredModel & d) {
    json files = json::array();
    for (const HfFile & f : d.model.files)
        files.push_back({{"path", f.path}, {"bytes", f.bytes}, {"sha256", f.sha256}});
    return json{{"publisher", d.publisher},      {"repo", d.repo},         {"revision", d.revision},
                {"name", d.model.name},          {"count", d.model.count}, {"files", files},
                {"downloads", d.downloads},      {"likes", d.likes},       {"modified", d.modified},
                {"pipeline_tag", d.pipeline_tag}};
}

bool discovered_from_record(const json & rec, DiscoveredModel & out) {
    if (!rec.is_object()) return false;
    const auto str = [&](const char * k) {
        return rec.contains(k) && rec[k].is_string() ? rec[k].get<std::string>() : std::string();
    };
    const auto num = [&](const char * k) {
        return rec.contains(k) && rec[k].is_number_unsigned() ? rec[k].get<uint64_t>() : (uint64_t) 0;
    };
    DiscoveredModel d;
    d.publisher = str("publisher");
    d.repo = str("repo");
    d.revision = str("revision");
    d.model.name = str("name");
    d.downloads = num("downloads");
    d.likes = num("likes");
    d.modified = str("modified");
    d.pipeline_tag = str("pipeline_tag");
    d.model.count = (int) std::max<uint64_t>(1, num("count"));
    // Every path is checked as one a person could have named, so a hand-edited cache cannot point
    // a download outside the repository.
    HfRef ref;
    std::string err;
    if (!parse_hf_ref(d.repo + "/blob/" + d.revision + "/" + d.model.name, ref, err) || ref.repo != d.repo)
        return false;
    if (!rec.contains("files") || !rec["files"].is_array()) return false;
    for (const json & f : rec["files"]) {
        if (!f.is_object() || !f.contains("path") || !f["path"].is_string()) return false;
        HfFile hf;
        hf.path = f["path"].get<std::string>();
        if (!parse_hf_ref(d.repo + "/blob/" + d.revision + "/" + hf.path, ref, err)) return false;
        if (f.contains("bytes") && f["bytes"].is_number_unsigned()) hf.bytes = f["bytes"].get<uint64_t>();
        if (f.contains("sha256") && f["sha256"].is_string()) hf.sha256 = f["sha256"].get<std::string>();
        d.model.bytes += hf.bytes;
        d.model.files.push_back(std::move(hf));
    }
    if (d.model.files.empty()) return false;
    d.model.quant = quant_from_name(d.model.name);
    out = std::move(d);
    return true;
}

std::vector<DiscoveredModel> discover_models(HttpFetch & net,
                                             const std::string & endpoint,
                                             const DiscoverSources & src,
                                             const std::atomic<bool> & stop,
                                             std::vector<std::string> & errors) {
    std::vector<std::vector<DiscoveredModel>> per;
    for (const DiscoverPublisher & p : src.publishers) {
        per.emplace_back();
        if (stop) break;
        const int limit = p.repos ? p.repos : src.rules.repos_per_publisher;
        std::string text, err;
        if (!net.get(hf_author_url(endpoint, p.author, p.sort.empty() ? src.rules.sort : p.sort, limit), 0, 0, "", text,
                     err)) {
            errors.push_back(p.author + ": " + err);
            continue;
        }
        std::vector<HfRepoHit> hits;
        try {
            if (!parse_hf_search(json::parse(text), hits, err)) {
                errors.push_back(p.author + ": " + err);
                continue;
            }
        } catch (const std::exception &) {
            errors.push_back(p.author + ": the listing is not JSON");
            continue;
        }
        for (const HfRepoHit & h : hits) {
            if (stop) break;
            if (!discover_hit_wanted(h, src.rules)) continue;
            HfRef ref;
            if (!parse_hf_ref(h.id + "/tree/" + h.sha, ref, err)) continue;
            std::string body;
            if (!net.get(hf_tree_url(endpoint, ref), 0, 0, "", body, err)) {
                errors.push_back(h.id + ": " + err);
                continue;
            }
            std::vector<HfModel> models;
            try {
                if (!parse_hf_tree(json::parse(body), models, err)) {
                    errors.push_back(h.id + ": " + err);
                    continue;
                }
            } catch (const std::exception &) {
                errors.push_back(h.id + ": the listing is not JSON");
                continue;
            }
            DiscoveredModel d;
            if (!pick_discovered(models, src.rules, d.model)) continue;
            d.publisher = p.author;
            d.repo = ref.repo;
            d.revision = ref.revision;
            d.downloads = h.downloads;
            d.likes = h.likes;
            d.modified = h.modified;
            d.pipeline_tag = h.pipeline_tag;
            per.back().push_back(std::move(d));
        }
    }
    // Round-robin, so a cap on the list leaves every publisher its first picks.
    std::vector<DiscoveredModel> out;
    std::set<std::string> ids;
    for (size_t i = 0; (int) out.size() < src.rules.max_entries; ++i) {
        bool any = false;
        for (auto & list : per) {
            if (i >= list.size()) continue;
            any = true;
            if ((int) out.size() >= src.rules.max_entries) break;
            if (ids.insert(list[i].repo + "/" + list[i].model.name).second) out.push_back(std::move(list[i]));
        }
        if (!any) break;
    }
    return out;
}

// ── the kept list ──

Discovery::Discovery(HttpFetch & net,
                     std::string endpoint,
                     std::string cache_path,
                     std::function<void()> on_refreshed,
                     std::function<std::time_t()> clock)
    : net_(net), endpoint_(std::move(endpoint)), cache_path_(std::move(cache_path)),
      on_refreshed_(std::move(on_refreshed)), clock_(std::move(clock)) {}

Discovery::~Discovery() {
    cancel();
}

std::time_t Discovery::now() const {
    return clock_ ? clock_() : std::time(nullptr);
}

std::vector<std::string> Discovery::configure(const DiscoverSources & src) {
    std::vector<std::string> warnings;
    std::lock_guard<std::mutex> lk(m_);
    src_ = src;
    configured_ = true;
    if (cache_path_.empty()) return warnings;
    std::ifstream in(cache_path_, std::ios::binary);
    if (!in) return warnings;
    try {
        const json doc = json::parse(in);
        if (!doc.is_object() || doc.value("version", 0) != kCacheVersion || !doc.contains("models") ||
            !doc["models"].is_array())
            return warnings;
        models_.clear();
        for (const json & r : doc["models"]) {
            DiscoveredModel d;
            if (discovered_from_record(r, d)) models_.push_back(std::move(d));
        }
        // An answer for other sources is shown, but asked again at once.
        fetched_at_ =
            doc.value("sources", std::string()) == sources_key(src_) ? doc.value("fetched_at", (long long) 0) : 0;
    } catch (const std::exception & e) {
        warnings.push_back("the discovered models kept in " + cache_path_ + " do not parse: " + e.what());
    }
    return warnings;
}

Discovery::Snapshot Discovery::snapshot(bool refresh) {
    std::lock_guard<std::mutex> lk(m_);
    Snapshot s;
    s.configured = configured_;
    if (!configured_) return s;
    const std::time_t t = now();
    s.stale = fetched_at_ == 0 || t - fetched_at_ >= kDiscoverTtlSeconds;
    const bool may_retry = failed_at_ == 0 || t - failed_at_ >= kDiscoverRetrySeconds;
    if (!refreshing_ && (refresh || (s.stale && may_retry))) start_refresh_locked();
    s.models = models_;
    s.fetched_at = fetched_at_;
    s.refreshing = refreshing_;
    s.error = error_;
    return s;
}

bool Discovery::entry(const std::string & id, CatalogEntry & out) const {
    std::lock_guard<std::mutex> lk(m_);
    for (const DiscoveredModel & d : models_) {
        CatalogEntry e = discovered_entry(endpoint_, d);
        if (e.id == id) {
            out = std::move(e);
            return true;
        }
    }
    return false;
}

void Discovery::start_refresh_locked() {
    // refreshing_ is false, so a thread from before has taken the lock for the last time: joining
    // it here waits for no more than its return.
    if (worker_.joinable()) worker_.join();
    refreshing_ = true;
    worker_ = std::thread([this] { refresh_now(); });
}

void Discovery::cancel() {
    stop_ = true;
    if (worker_.joinable()) worker_.join();
    stop_ = false;
}

void Discovery::refresh_now() {
    DiscoverSources src;
    {
        std::lock_guard<std::mutex> lk(m_);
        src = src_;
        refreshing_ = true;
    }
    std::vector<std::string> errors;
    std::vector<DiscoveredModel> found = discover_models(net_, endpoint_, src, stop_, errors);
    json doc;
    {
        std::lock_guard<std::mutex> lk(m_);
        const std::time_t t = now();
        if (stop_) {
            // Cancelled part way: what was read is not the sources' answer.
        } else if (!found.empty()) {
            models_ = std::move(found);
            fetched_at_ = t;
            failed_at_ = 0;
            error_.clear();
            json recs = json::array();
            for (const DiscoveredModel & d : models_)
                recs.push_back(discovered_record(d));
            doc = json{{"version", kCacheVersion},
                       {"fetched_at", (long long) fetched_at_},
                       {"sources", sources_key(src_)},
                       {"models", recs}};
        } else {
            // The last answer stays: offline, the list is the one from before.
            failed_at_ = t;
            error_ = errors.empty() ? "no repository of the sources has a model the rules take" : errors.front();
        }
        refreshing_ = false;
    }
    if (!doc.is_null() && !cache_path_.empty()) {
        std::string err;
        if (!agent::write_file_atomic(cache_path_, doc.dump(), false, err))
            std::fprintf(stderr, "warning: the discovered models were not kept: %s\n", err.c_str());
    }
    if (on_refreshed_) on_refreshed_();
}

} // namespace bmoe::server
