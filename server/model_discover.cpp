#include "model_discover.h"

#include "agent_store.h"

#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <fstream>
#include <map>
#include <set>
#include <sstream>

namespace bmoe::server {

namespace {

constexpr int kSourcesVersion = 1;
constexpr int kCacheVersion =
    6; // 2: a family of variants per repository; 3: only the files named as it; 4: one
       // family per base model; 5: only originals, read from the base models' lineage; 6: an age bound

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
    return json{p, r.sort, r.repos_per_publisher, r.max_entries, r.pipeline_tags, r.originals_only, r.max_age_days}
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
        read_strings(r, "pipeline_tags", s.rules.pipeline_tags, warnings);
        read_count(r, "max_age_days", kDiscoverMaxAgeDays, s.rules.max_age_days, warnings);
        if (r.contains("originals_only")) {
            if (r["originals_only"].is_boolean())
                s.rules.originals_only = r["originals_only"].get<bool>();
            else
                warnings.push_back("sources: rules.originals_only must be true or false");
        }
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

namespace {

std::string lower(std::string s) {
    for (char & c : s)
        c = (char) std::tolower((unsigned char) c);
    return s;
}

// What a variant is called with its quantization, shard number, extension and folder taken off,
// lowercased: the name every quantization of one model shares ("qwen4-35b-a3b").
std::string variant_stem(const HfModel & m) {
    std::string n = m.name.substr(m.name.find_last_of('/') == std::string::npos ? 0 : m.name.find_last_of('/') + 1);
    if (!m.quant.empty()) {
        const size_t at = n.rfind(m.quant);
        if (at != std::string::npos) n = n.substr(0, at);
    } else if (n.size() > 5 && lower(n.substr(n.size() - 5)) == ".gguf") {
        n = n.substr(0, n.size() - 5);
    }
    while (!n.empty() && (n.back() == '-' || n.back() == '_' || n.back() == '.'))
        n.pop_back();
    return lower(n);
}

// A repository's own name as its files would spell the model: the part after the account, without
// the "-GGUF" its publisher adds to say what the repository holds.
std::string repo_stem(const std::string & repo) {
    std::string n = lower(repo.substr(repo.find('/') == std::string::npos ? 0 : repo.find('/') + 1));
    for (const char * tail : {"-gguf", "_gguf", ".gguf"})
        if (n.size() > std::strlen(tail) && n.compare(n.size() - std::strlen(tail), std::string::npos, tail) == 0)
            n.resize(n.size() - std::strlen(tail));
    return n;
}

} // namespace

std::vector<HfModel> family_variants(const std::vector<HfModel> & models, const std::string & repo) {
    std::vector<HfModel> out;
    for (const HfModel & m : models)
        if (m.role == "model" && m.complete() && m.bytes > 0) out.push_back(m);
    // One family is one model in its quantizations: the files named as the repository is. A file
    // named otherwise is another model kept beside it (a draft head, a converted original), and a
    // repository none of whose files bear its name is not one model's quantizations at all.
    if (!repo.empty()) {
        const std::string want = repo_stem(repo);
        std::vector<HfModel> same;
        for (const HfModel & m : out)
            if (variant_stem(m) == want) same.push_back(m);
        out = std::move(same);
    }
    std::stable_sort(out.begin(), out.end(), [](const HfModel & a, const HfModel & b) { return a.bytes < b.bytes; });
    return out;
}

std::string family_id(const DiscoveredModel & d) {
    return "hf:" + d.repo;
}

bool discover_hit_wanted(const HfRepoHit & hit, const DiscoverRules & rules) {
    if (hit.gated || hit.sha.empty()) return false;
    // Who made the model is read from the base model it names; one that names none is not known.
    if (rules.originals_only && hit.base_model.empty()) return false;
    if (hit.pipeline_tag.empty() || rules.pipeline_tags.empty()) return true;
    return std::find(rules.pipeline_tags.begin(), rules.pipeline_tags.end(), hit.pipeline_tag) !=
           rules.pipeline_tags.end();
}

CatalogEntry discovered_entry(const std::string & endpoint, const DiscoveredModel & d, const HfModel & variant) {
    HfRef ref;
    ref.repo = d.repo;
    ref.revision = d.revision;
    CatalogEntry e = hf_catalog_entry(endpoint, ref, variant);
    e.blurb = "Found on Hugging Face: " + d.repo;
    return e;
}

json discovered_json(const std::string & endpoint, const DiscoveredModel & d) {
    const HfModel & shown = d.shown();
    const CatalogEntry e = discovered_entry(endpoint, d, shown);
    json files = json::array();
    for (const CatalogFile & f : e.files)
        files.push_back({{"name", f.name}, {"url", f.url}, {"bytes", f.bytes}, {"sha256", f.sha256}});
    json variants = json::array();
    for (const HfModel & v : d.variants)
        variants.push_back(
            {{"id", discovered_entry(endpoint, d, v).id}, {"name", v.name}, {"quant", v.quant}, {"bytes", v.bytes}});
    return json{{"id", family_id(d)},     {"title", e.title},         {"quant", e.quant},
                {"bytes", shown.bytes},   {"blurb", e.blurb},         {"files", files},
                {"variants", variants},   {"publisher", d.publisher}, {"repo", d.repo},
                {"revision", d.revision}, {"name", shown.name},       {"downloads", d.downloads},
                {"likes", d.likes},       {"modified", d.modified},   {"pipeline_tag", d.pipeline_tag}};
}

json discovered_record(const DiscoveredModel & d) {
    json variants = json::array();
    for (const HfModel & v : d.variants) {
        json files = json::array();
        for (const HfFile & f : v.files)
            files.push_back({{"path", f.path}, {"bytes", f.bytes}, {"sha256", f.sha256}});
        variants.push_back({{"name", v.name}, {"count", v.count}, {"files", files}});
    }
    return json{
        {"publisher", d.publisher}, {"repo", d.repo},   {"revision", d.revision}, {"variants", variants},
        {"downloads", d.downloads}, {"likes", d.likes}, {"modified", d.modified}, {"pipeline_tag", d.pipeline_tag}};
}

bool discovered_from_record(const json & rec, DiscoveredModel & out) {
    if (!rec.is_object()) return false;
    const auto str = [](const json & o, const char * k) {
        return o.contains(k) && o[k].is_string() ? o[k].get<std::string>() : std::string();
    };
    const auto num = [](const json & o, const char * k) {
        return o.contains(k) && o[k].is_number_unsigned() ? o[k].get<uint64_t>() : (uint64_t) 0;
    };
    DiscoveredModel d;
    d.publisher = str(rec, "publisher");
    d.repo = str(rec, "repo");
    d.revision = str(rec, "revision");
    d.downloads = num(rec, "downloads");
    d.likes = num(rec, "likes");
    d.modified = str(rec, "modified");
    d.pipeline_tag = str(rec, "pipeline_tag");
    if (!rec.contains("variants") || !rec["variants"].is_array()) return false;
    // Every path is checked as one a person could have named, so a hand-edited cache cannot point
    // a download outside the repository.
    HfRef ref;
    std::string err;
    for (const json & v : rec["variants"]) {
        if (!v.is_object()) return false;
        HfModel m;
        m.name = str(v, "name");
        m.count = (int) std::max<uint64_t>(1, num(v, "count"));
        if (!parse_hf_ref(d.repo + "/blob/" + d.revision + "/" + m.name, ref, err) || ref.repo != d.repo) return false;
        if (!v.contains("files") || !v["files"].is_array()) return false;
        for (const json & f : v["files"]) {
            if (!f.is_object() || !f.contains("path") || !f["path"].is_string()) return false;
            HfFile hf;
            hf.path = f["path"].get<std::string>();
            if (!parse_hf_ref(d.repo + "/blob/" + d.revision + "/" + hf.path, ref, err)) return false;
            if (f.contains("bytes") && f["bytes"].is_number_unsigned()) hf.bytes = f["bytes"].get<uint64_t>();
            if (f.contains("sha256") && f["sha256"].is_string()) hf.sha256 = f["sha256"].get<std::string>();
            m.bytes += hf.bytes;
            m.files.push_back(std::move(hf));
        }
        if (m.files.empty()) return false;
        m.quant = quant_from_name(m.name);
        d.variants.push_back(std::move(m));
    }
    if (d.variants.empty()) return false;
    std::stable_sort(d.variants.begin(), d.variants.end(),
                     [](const HfModel & a, const HfModel & b) { return a.bytes < b.bytes; });
    out = std::move(d);
    return true;
}

namespace {

std::string owner_of(const std::string & repo) {
    return lower(repo.substr(0, repo.find('/')));
}

// A model's page on the site, as far as discovery reads it: what it was made from, and when.
struct ModelPage {
    std::vector<std::string> parents;
    std::time_t created = 0;
};

// The page of `repo`, asked once per refresh (`seen`).
const ModelPage * model_page(HttpFetch & net,
                             const std::string & endpoint,
                             const std::string & repo,
                             std::map<std::string, ModelPage> & seen,
                             std::string & err) {
    auto it = seen.find(lower(repo));
    if (it != seen.end()) return &it->second;
    std::string body;
    if (!net.get(hf_model_tags_url(endpoint, repo), 0, 0, "", body, err)) return nullptr;
    json doc;
    try {
        doc = json::parse(body);
    } catch (const std::exception &) {
        err = "its page is not JSON";
        return nullptr;
    }
    ModelPage p;
    if (doc.is_object()) {
        if (doc.contains("tags")) p.parents = parents_of(doc["tags"]);
        if (doc.contains("createdAt") && doc["createdAt"].is_string())
            p.created = parse_site_time(doc["createdAt"].get<std::string>());
    }
    return &seen.emplace(lower(repo), std::move(p)).first->second;
}

// Whether `base` was released by the account that made it: it, and every model it was made from in
// turn, belong to its account. A lineage longer than a few steps (a base of a base of a base) is taken
// as its account's own.
bool released_by_its_maker(HttpFetch & net,
                           const std::string & endpoint,
                           const std::string & base,
                           std::map<std::string, ModelPage> & seen,
                           std::string & err) {
    constexpr int kMaxSteps = 4;
    const std::string maker = owner_of(base);
    std::vector<std::string> step = {base};
    for (int depth = 0; depth < kMaxSteps && !step.empty(); ++depth) {
        std::vector<std::string> next;
        for (const std::string & m : step) {
            const ModelPage * page = model_page(net, endpoint, m, seen, err);
            if (!page) return false;
            for (const std::string & p : page->parents) {
                if (owner_of(p) != maker) return false;
                next.push_back(p);
            }
        }
        step = std::move(next);
    }
    return true;
}

} // namespace

std::time_t parse_site_time(const std::string & iso) {
    int y = 0, mo = 0, d = 0, h = 0, mi = 0, se = 0;
    if (std::sscanf(iso.c_str(), "%d-%d-%dT%d:%d:%d", &y, &mo, &d, &h, &mi, &se) != 6 || mo < 1 || mo > 12 || d < 1 ||
        d > 31)
        return 0;
    // Days from the civil date (Howard Hinnant's algorithm): no timegm, which Windows does not have.
    y -= mo <= 2;
    const long era = (y >= 0 ? y : y - 399) / 400;
    const long yoe = y - era * 400;
    const long doy = (153 * (mo + (mo > 2 ? -3 : 9)) + 2) / 5 + d - 1;
    const long doe = yoe * 365 + yoe / 4 - yoe / 100 + doy;
    const long days = era * 146097 + doe - 719468;
    return (std::time_t) days * 86400 + h * 3600 + mi * 60 + se;
}

std::vector<DiscoveredModel> discover_models(HttpFetch & net,
                                             const std::string & endpoint,
                                             const DiscoverSources & src,
                                             const std::atomic<bool> & stop,
                                             std::vector<std::string> & errors,
                                             std::time_t now) {
    if (now == 0) now = std::time(nullptr);
    std::vector<std::vector<DiscoveredModel>> per;
    // One family per model: the same release quantized by several publishers is offered once, by
    // the first publisher in the sources' order that has it.
    std::set<std::string> bases;
    std::map<std::string, ModelPage> lineage;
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
            if (!h.base_model.empty() && bases.count(lower(h.base_model))) continue;
            if (src.rules.originals_only) {
                std::string why;
                if (!released_by_its_maker(net, endpoint, h.base_model, lineage, why)) {
                    // A base that could not be read is named; one made by someone else is just not offered.
                    if (!why.empty()) errors.push_back(h.base_model + ": " + why);
                    continue;
                }
            }
            if (src.rules.max_age_days > 0 && !h.base_model.empty()) {
                std::string why;
                const ModelPage * page = model_page(net, endpoint, h.base_model, lineage, why);
                if (page && page->created > 0 && now - page->created > (std::time_t) src.rules.max_age_days * 86400)
                    continue;
            }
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
            d.variants = family_variants(models, ref.repo);
            if (d.variants.empty()) continue;
            d.publisher = p.author;
            d.repo = ref.repo;
            d.revision = ref.revision;
            d.downloads = h.downloads;
            d.likes = h.likes;
            d.modified = h.modified;
            d.pipeline_tag = h.pipeline_tag;
            if (!h.base_model.empty()) bases.insert(lower(h.base_model));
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
            if (ids.insert(list[i].repo).second) out.push_back(std::move(list[i]));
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
    for (const DiscoveredModel & d : models_)
        for (const HfModel & v : d.variants) {
            CatalogEntry e = discovered_entry(endpoint_, d, v);
            if (e.id == id) {
                out = std::move(e);
                return true;
            }
        }
    return false;
}

bool Discovery::family(const std::string & id, DiscoveredModel & out) const {
    std::lock_guard<std::mutex> lk(m_);
    for (const DiscoveredModel & d : models_)
        if (family_id(d) == id) {
            out = d;
            return true;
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
    std::vector<DiscoveredModel> found = discover_models(net_, endpoint_, src, stop_, errors, now());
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
            error_ = errors.empty() ? "no repository of the sources offers a complete model" : errors.front();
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
