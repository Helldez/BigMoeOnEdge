// Models offered with nobody editing a catalog by hand. Which publishers are trusted for gguf is data
// (catalog/sources.json); this asks the repository site what those publishers hold now, keeps each
// repository as one family (every complete model it offers: the same weights at several sizes) and
// keeps the answer, in memory and in the data folder, so the list is there offline and never waits
// on the network. Which size of a family suits this machine is not decided here, nor by any list of
// quantizations: the family's check weighs them on the machine (model_inspect.h: inspect_family).
#pragma once

#include "hf_repo.h"
#include "http_fetch.h"
#include "json_util.h"
#include "model_library.h"

#include <atomic>
#include <cstdint>
#include <ctime>
#include <functional>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

namespace bmoe::server {

// How old an answer may be before a request for it starts a fresh one in the background: what a
// publisher releases shows up within a day without asking the site on every visit.
constexpr std::time_t k_discover_ttl_seconds = 6 * 60 * 60;
// After a refresh that failed (no network), how long before another is tried.
constexpr std::time_t k_discover_retry_seconds = 10 * 60;
// Bounds on the numbers a sources file may ask for: the site's own page size, and a list a screen shows.
constexpr int k_discover_max_repos_per_publisher = 50;
constexpr int k_discover_max_entries = 200;
constexpr int k_discover_max_age_days = 3650;

struct DiscoverPublisher {
    std::string author; // the publisher's account on the site
    int repos = 0;      // its repositories asked for; 0 takes the rules'
    std::string sort;   // "" takes the rules'
};

// How much of the site is asked: bounds on the requests a refresh makes and on the list a screen
// shows, never a choice of model. A sources file of an older form may still carry `quants`, `min_gib`
// and `max_gib`; they are ignored, since the machine decides which size of a family to offer.
struct DiscoverRules {
    std::string sort = "downloads";
    int repos_per_publisher = 8;
    int max_entries = 32;
    // A repository that names a task outside these is skipped (an embedding or speech model); one
    // that names none is kept, and the header check says what it is. Empty takes every task.
    std::vector<std::string> pipeline_tags;
    // Only quantizations of a model released by the account that made it: the repository's base
    // model, and every model that one was made from in turn (base_model tags), belong to one account.
    // A fine-tune, an uncensored re-release, a merge or a re-upload by anyone else is left out, and a
    // new maker needs no list to appear. Off keeps every repository.
    bool originals_only = true;
    // How old a model may be, in days since the model it was quantized from was created on the site
    // (its release): a list of what to run now, not of every release there was. 0 takes any age; a
    // base whose date cannot be read is kept.
    int max_age_days = 0;
};

struct DiscoverSources {
    std::vector<DiscoverPublisher> publishers;
    DiscoverRules rules;
};

// catalog/sources.json. False with the reason when it is not usable at all; a field out of bounds
// is a warning and keeps its default.
bool parse_discover_sources(const json & doc,
                            DiscoverSources & out,
                            std::vector<std::string> & warnings,
                            std::string & error);

// The family of one repository: every model of its listing that is a model by its name and complete,
// ascending by size. With `repo` ("account/Name-GGUF"), only the files named as the repository is,
// quantization aside: another model kept beside them is not one of its variants. Empty when it
// offers none.
std::vector<HfModel> family_variants(const std::vector<HfModel> & models, const std::string & repo = "");

// Whether a repository found is one to list: readable without a token, at a commit, of a task taken.
bool discover_hit_wanted(const HfRepoHit & hit, const DiscoverRules & rules);

// One family found: its variants (each the catalog entry "hf:<repo>/<name>" it becomes once added,
// files pinned to the commit the repository was at), and where it came from. The family itself is
// asked for by `family_id` ("hf:<repo>"), which no catalog entry has.
struct DiscoveredModel {
    std::string publisher, repo, revision;
    std::vector<HfModel> variants; // ascending by size, never empty
    uint64_t downloads = 0, likes = 0;
    std::string modified, pipeline_tag;
    // The variant shown before the family is checked: the median one, whose header the check reads.
    const HfModel & shown() const { return variants[(variants.size() - 1) / 2]; }
};

std::string family_id(const DiscoveredModel & d);

// The catalog entry of one variant of a discovered family, on `endpoint`.
CatalogEntry discovered_entry(const std::string & endpoint, const DiscoveredModel & d, const HfModel & variant);
// The /api/discover object of one family: its id, the shown variant's title, quant, bytes, name and
// files (with their URLs), every variant's name, quant and size, and its repository, revision,
// publisher and counts.
json discovered_json(const std::string & endpoint, const DiscoveredModel & d);
// What the data folder keeps of a model, and back. False for a kept record that does not validate
// (a repository id, revision or path this server would refuse from a person).
json discovered_record(const DiscoveredModel & d);
bool discovered_from_record(const json & rec, DiscoveredModel & out);

// One pass over the sources, synchronously: each publisher's listing, then each wanted repository's
// files, kept as its family, at most `rules.max_entries` taken round-robin across publishers so
// every one is represented. `stop` ends it between requests. A publisher or repository that could
// not be read is skipped and named in `errors`; the answer is what was read.
std::vector<DiscoveredModel> discover_models(HttpFetch & net,
                                             const std::string & endpoint,
                                             const DiscoverSources & src,
                                             const std::atomic<bool> & stop,
                                             std::vector<std::string> & errors,
                                             std::time_t now = 0);
// "2024-09-16T11:55:40.000Z" as Unix seconds (UTC); 0 when it is not such a date.
std::time_t parse_site_time(const std::string & iso);

// The list kept between requests: answered from memory at once, refreshed in the background when
// older than k_discover_ttl_seconds (or asked to), written to `cache_path` after each refresh that
// found anything and read back from it at start, so it works offline with the last answer.
class Discovery {
public:
    struct Snapshot {
        bool configured = false; // a sources file was read
        std::vector<DiscoveredModel> models;
        std::time_t fetched_at = 0; // 0 never
        bool stale = true;
        bool refreshing = false;
        std::string error; // why the last refresh found nothing, "" when it did
    };

    // `on_refreshed` is called from the refresh thread when one ends, whatever it found.
    Discovery(HttpFetch & net,
              std::string endpoint,
              std::string cache_path,
              std::function<void()> on_refreshed = {},
              std::function<std::time_t()> clock = {});
    ~Discovery();
    Discovery(const Discovery &) = delete;
    Discovery & operator=(const Discovery &) = delete;

    // The sources, and the last answer kept in the data folder, if any. Warnings for the log.
    std::vector<std::string> configure(const DiscoverSources & src);

    // What is known now; starts a refresh in the background when the answer is stale (and the last
    // failure is not too recent) or when `refresh` asks, unless one runs.
    Snapshot snapshot(bool refresh);
    // The catalog entry of a variant of a discovered family, by its id.
    bool entry(const std::string & id, CatalogEntry & out) const;
    // A discovered family, by its id (family_id).
    bool family(const std::string & id, DiscoveredModel & out) const;
    // Ends a refresh that runs and waits for it.
    void cancel();
    // A refresh in this thread (what the background one runs); for tests and a first start.
    void refresh_now();

private:
    void start_refresh_locked();
    std::time_t now() const;

    HttpFetch & net_;
    const std::string endpoint_, cache_path_;
    std::function<void()> on_refreshed_;
    std::function<std::time_t()> clock_;

    mutable std::mutex m_;
    bool configured_ = false;
    DiscoverSources src_;
    std::vector<DiscoveredModel> models_;
    std::time_t fetched_at_ = 0, failed_at_ = 0;
    std::string error_;
    bool refreshing_ = false;
    std::thread worker_;
    std::atomic<bool> stop_{false};
};

} // namespace bmoe::server
