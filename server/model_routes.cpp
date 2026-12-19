// The models: the library's listing and folders, downloads and deletes, a model checked against this
// machine before its download, the models discovered at the publishers, a direct link, and a model
// from a Hugging Face repository.
#include "routes.h"

#include "download_policy.h"
#include "hf_repo.h"
#include "http_reply.h"
#include "model_discover.h"
#include "model_inspect.h"
#include "text_util.h"
#include "url_entry.h"

#include <set>

namespace bmoe::server {

namespace {

constexpr int k_hf_search_limit = 20; // repositories a search answers with: a screen's worth
// Lone files of a listing read for their split keys when a set of it is missing a shard (hf_repo.h):
// one small request each, so a bound, past what a repository puts beside its models.
constexpr size_t k_hf_stand_in_reads = 16;
// Ways one set may be completed, each listed as a model of its own: a choice of a few, not a matrix.
constexpr size_t k_hf_stand_in_ways = 8;

// ── a model from a Hugging Face repository (hf_repo.h) ──
// Three steps, each a request the UI makes in turn: list what a repository holds, inspect one
// model's header against this machine, add it to the catalog. The download is then the catalog's,
// by id, as for every other entry. The server fetches only from its endpoint, with a repository
// id and paths it validated; a token a person pastes is used for the request and kept nowhere.
struct HfRequest {
    HfRef ref;
    std::string name, token;
    bool projector = true; // download the model's projector with it, where the repository has one
};

// The request's repository, model name and token; false with the response already sent.
bool read_hf_request(const httplib::Request & req, httplib::Response & res, HfRequest & out, bool need_name) {
    json body;
    if (!parse_body(req, res, body)) return false;
    if (!body.contains("repo") || !body["repo"].is_string()) {
        send_error(res, 400, "repo must be a repository id or URL string", "invalid_request");
        return false;
    }
    std::string err;
    if (!parse_hf_ref(body["repo"].get<std::string>(), out.ref, err)) {
        // Its own code: a UI falls back to a search on it, and on nothing else.
        send_error(res, 400, err, "not_a_repo");
        return false;
    }
    if (body.contains("token")) {
        if (!body["token"].is_string()) {
            send_error(res, 400, "token must be a string", "invalid_request");
            return false;
        }
        out.token = body["token"].get<std::string>();
    }
    if (body.contains("projector")) {
        if (!body["projector"].is_boolean()) {
            send_error(res, 400, "projector must be a boolean", "invalid_request");
            return false;
        }
        out.projector = body["projector"].get<bool>();
    }
    if (body.contains("name") && body["name"].is_string()) out.name = body["name"].get<std::string>();
    if (out.name.empty()) out.name = out.ref.file;
    if (need_name && out.name.empty()) {
        send_error(res, 400, "name must be the model's first file in the repository", "invalid_request");
        return false;
    }
    return true;
}

// The repository's models, fetched and parsed; false with the response already sent.
bool list_hf_models(App & app, httplib::Response & res, const HfRequest & r, std::vector<HfModel> & models) {
    std::string body, err;
    if (!app.net->get(hf_tree_url(app.opt.hf_endpoint, r.ref), 0, 0, r.token, body, err)) {
        send_error(res, 502, "could not read " + r.ref.repo + ": " + err, "upstream");
        return false;
    }
    json tree;
    try {
        tree = json::parse(body);
    } catch (const std::exception &) {
        send_error(res, 502, "the listing of " + r.ref.repo + " is not JSON", "upstream");
        return false;
    }
    if (!parse_hf_tree(tree, models, err)) {
        send_error(res, 404, r.ref.repo + ": " + err, "not_found");
        return false;
    }
    const std::vector<HfFile> candidates = hf_stand_in_candidates(models, k_hf_stand_in_reads);
    if (!candidates.empty())
        complete_split_sets(
            models, read_split_parts(*app.net, app.opt.hf_endpoint, r.ref, candidates, r.token, app.scratch_dir),
            k_hf_stand_in_ways);
    pair_projectors(r.ref, models);
    return true;
}

bool find_hf_model(httplib::Response & res, const HfRequest & r, const std::vector<HfModel> & models, HfModel & out) {
    for (const HfModel & m : models)
        if (m.name == r.name) {
            out = m;
            if (!r.projector) out.projector = {};
            return true;
        }
    send_error(res, 404, r.ref.repo + " has no model named " + r.name, "not_found");
    return false;
}

json hf_model_json(const HfModel & m) {
    json files = json::array();
    for (const HfFile & f : m.files)
        files.push_back({{"path", f.path}, {"bytes", f.bytes}});
    json j{{"name", m.name},   {"quant", m.quant},         {"bytes", m.bytes}, {"role", m.role},
           {"count", m.count}, {"complete", m.complete()}, {"files", files}};
    if (!m.projector.path.empty()) j["projector"] = {{"path", m.projector.path}, {"bytes", m.projector.bytes}};
    return j;
}

} // namespace

void register_model_routes(httplib::Server & svr, App & app) {
    svr.Get("/api/models",
            [&](const httplib::Request &, httplib::Response & res) { send_json(res, app.models_object()); });

    // Where models are kept: the folder downloads land in and the other folders listed. A path the
    // server writes to, so a local-only route (access.cpp), and a folder the launch named stays.
    svr.Put("/api/models/folders", [&](const httplib::Request & req, httplib::Response & res) {
        json body;
        if (!parse_body(req, res, body)) return;
        SettingsStore::ModelFolders chosen = app.store.model_folders();
        if (body.contains("models_dir")) {
            if (!body["models_dir"].is_string()) return send_error(res, 400, "models_dir must be a string");
            const std::string d = body["models_dir"].get<std::string>();
            if (!app.opt.models_dir.empty() && !d.empty())
                return send_error(res, 409, "the models folder was set at launch (--models-dir)");
            chosen.models_dir = d;
        }
        if (body.contains("scan_dirs")) {
            if (!body["scan_dirs"].is_array()) return send_error(res, 400, "scan_dirs must be an array");
            chosen.scan_dirs.clear();
            for (const json & d : body["scan_dirs"]) {
                if (!d.is_string()) return send_error(res, 400, "scan_dirs must hold strings");
                chosen.scan_dirs.push_back(d.get<std::string>());
            }
        }
        const ModelLibrary::FolderRefusal r = app.apply_model_folders(chosen);
        if (r.status) return send_error(res, r.status, r.error);
        // Saved as the library lists them: one entry per folder, however it was spelled. A UI sends back
        // the list it was given (in the generic form, `/`) with a folder added in the system's own, and
        // the same folder was kept twice in settings.json (#857).
        chosen.scan_dirs = distinct_scan_dirs(app.lib.model_roots().front(), std::move(chosen.scan_dirs));
        app.store.set_model_folders(chosen);
        app.bus.publish("models_folders", json::object());
        send_json(res, app.models_object());
    });

    svr.Post("/api/models/download", [&](const httplib::Request & req, httplib::Response & res) {
        json body;
        if (!parse_body(req, res, body)) return;
        if (!body.contains("id") || !body["id"].is_string())
            return send_error(res, 400, "id must be a catalog id string", "invalid_request");
        const ModelLibrary::DownloadRefusal r = app.lib.start_download(body["id"].get<std::string>());
        if (r.status) return send_error(res, r.status, r.error);
        send_json(res, json{{"ok", true}}, 202);
    });

    // What a catalog entry is on this machine, before its download: the check /api/hf/inspect
    // makes of a repository's model, asked by the entry's id and read from the entry's own files.
    svr.Post("/api/models/inspect", [&](const httplib::Request & req, httplib::Response & res) {
        json body;
        if (!parse_body(req, res, body)) return;
        if (!body.contains("id") || !body["id"].is_string())
            return send_error(res, 400, "id must be a catalog id string", "invalid_request");
        CatalogEntry e;
        const std::string id = body["id"].get<std::string>();
        json facts;
        std::string err;
        const ModelEstimate estimate = app.model_estimate();
        if (!estimate && app.kept_check(id, facts)) return send_json(res, facts);
        // A discovered family (GET /api/discover) is weighed on this machine (inspect_family): the answer
        // is the picked variant's check, and `picked.id` is the entry a download or an add uses.
        DiscoveredModel fam;
        if (!app.lib.entry(id, e) && app.discovery && app.discovery->family(id, fam)) {
            HfRef ref;
            ref.repo = fam.repo;
            ref.revision = fam.revision;
            if (!inspect_family(*app.net, app.opt.hf_endpoint, ref, fam.variants, id, app.scratch_dir,
                                app.lib.models_dir(), app.loaded_session(), app.headers, facts, err, estimate))
                return send_error(res, 502, "could not read the header of " + fam.repo + ": " + err, "upstream");
            app.keep_check(id, facts);
            return send_json(res, facts);
        }
        // A variant of a discovered family is checked by the same id it will have once added.
        if (!app.lib.entry(id, e) && !(app.discovery && app.discovery->entry(id, e)))
            return send_error(res, 404, "no catalog entry has this id", "not_found");
        if (!inspect_catalog_entry(*app.net, e, app.scratch_dir, app.lib.models_dir(), app.loaded_session(), facts, err,
                                   estimate))
            return send_error(res, 502, "could not read the header of " + e.title + ": " + err, "upstream");
        app.keep_check(id, facts);
        send_json(res, facts);
    });

    svr.Delete(R"(/api/models/download/(.+))", [&](const httplib::Request & req, httplib::Response & res) {
        const bool cancelled = app.lib.cancel_download(req.matches[1].str());
        send_json(res, json{{"ok", cancelled}}, cancelled ? 200 : 404);
    });

    // A catalog id, never a path: the library deletes only the `.part` files that entry names, in
    // the models folder (download_policy.h).
    svr.Delete(R"(/api/models/partial/(.+))", [&](const httplib::Request & req, httplib::Response & res) {
        uint64_t freed = 0;
        const ModelLibrary::DownloadRefusal r = app.lib.delete_partial(req.matches[1].str(), freed);
        if (r.status) return send_error(res, r.status, r.error);
        send_json(res, json{{"ok", true}, {"freed", freed}});
    });

    // A model of the models folder, named as the listing names it (`folder/name`), never a path:
    // the library deletes the files the folder's own scan groups under that name (model_delete.h).
    // Only the person at this machine deletes files: a client on the network, key or not, may not
    // (local_only_routes, access.h, refuses it before routing).
    svr.Delete(R"(/api/models/local/(.+))", [&](const httplib::Request & req, httplib::Response & res) {
        // Under the load lock: a load cannot start on the file between the check and the delete.
        std::lock_guard<std::mutex> load(app.load_m);
        const std::string loaded = app.host.loaded_or_loading() ? app.host.model_path() : "";
        uint64_t freed = 0;
        // `dir`: a folder the person added (Models, "Where models are kept"), whose models are theirs
        // to delete as well; a folder the launch named is the operator's and is not offered.
        const std::string root = req.has_param("dir") ? req.get_param_value("dir") : "";
        const ModelLibrary::DownloadRefusal r =
            app.lib.delete_model(req.matches[1].str(), root, app.store.model_folders().scan_dirs, loaded, freed);
        if (r.status) return send_error(res, r.status, r.error, r.status == 409 ? "in_use" : "");
        send_json(res, json{{"ok", true}, {"freed", freed}});
        if (app.forget_missing_model()) app.publish_config();
    });

    // A direct link to a gguf becomes a catalog entry (url_entry.h), and its download is then the
    // catalog's, by id. The server fetches what a client named here, so only a local client may (local_only_routes).
    svr.Post("/api/models/url", [&](const httplib::Request & req, httplib::Response & res) {
        json body;
        if (!parse_body(req, res, body)) return;
        if (!body.contains("url") || !body["url"].is_string())
            return send_error(res, 400, "url must be a link to a gguf file", "invalid_request");
        UrlModel m;
        std::string err;
        if (!parse_model_url(body["url"].get<std::string>(), m, err)) return send_error(res, 400, err, "invalid_url");
        std::vector<uint64_t> sizes;
        bool timed_out = false;
        if (!fetch_url_sizes(*app.net, m, k_url_size_deadline, sizes, timed_out, err))
            return send_error(res, timed_out ? 504 : 502, err, "upstream");
        const CatalogEntry e = url_catalog_entry(m, sizes);
        err = app.lib.add_entry(e);
        if (!err.empty()) return send_error(res, 409, err);
        uint64_t total = 0;
        for (uint64_t n : sizes)
            total += n;
        send_json(res, json{{"id", e.id}, {"title", e.title}, {"quant", e.quant}, {"bytes", total}}, 201);
    });

    // Models found at the publishers catalog/sources.json names (model_discover.h): answered at once
    // from what is kept, refreshed in the background when stale or when `?refresh=1` asks. A model the
    // catalog already lists is left out. Each is a family (every variant of one repository), checked by
    // POST /api/models/inspect with its id, which answers the variant this machine should take
    // (`picked`); that variant is added by POST /api/hf/add with `repo` "<repo>/tree/<revision>" and its
    // `name`.
    svr.Get("/api/discover", [&](const httplib::Request & req, httplib::Response & res) {
        if (!app.discovery) return send_json(res, json{{"configured", false}, {"models", json::array()}});
        const Discovery::Snapshot s = app.discovery->snapshot(req.get_param_value("refresh") == "1");
        std::set<std::string> listed;
        const json lib = app.lib.list();
        if (lib.contains("catalog") && lib["catalog"].is_array())
            for (const json & c : lib["catalog"]) {
                listed.insert(c.value("id", ""));
                listed.insert("file:" + c.value("file", ""));
            }
        json models = json::array();
        for (const DiscoveredModel & d : s.models) {
            json j = discovered_json(app.opt.hf_endpoint, d);
            // A family the catalog already offers one variant of is the catalog's.
            bool known = false;
            for (const HfModel & v : d.variants) {
                const CatalogEntry ve = discovered_entry(app.opt.hf_endpoint, d, v);
                if (listed.count(ve.id) || (!ve.files.empty() && listed.count("file:" + ve.files[0].name)))
                    known = true;
            }
            if (known) continue;
            models.push_back(std::move(j));
        }
        send_json(res, json{{"configured", s.configured},
                            {"fetched_at", (long long) s.fetched_at},
                            {"stale", s.stale},
                            {"refreshing", s.refreshing},
                            {"error", s.error},
                            {"ttl_s", (long long) k_discover_ttl_seconds},
                            {"models", models}});
    });

    // ── a model from a Hugging Face repository (hf_repo.h, the helpers above) ──
    svr.Post("/api/hf/search", [&](const httplib::Request & req, httplib::Response & res) {
        json body;
        if (!parse_body(req, res, body)) return;
        if (!body.contains("query") || !body["query"].is_string())
            return send_error(res, 400, "query must be a string", "invalid_request");
        const std::string query = trim(body["query"].get<std::string>());
        if (query.empty()) return send_error(res, 400, "query is empty", "invalid_request");
        std::string token;
        if (body.contains("token") && body["token"].is_string()) token = body["token"].get<std::string>();
        std::string text, err;
        if (!app.net->get(hf_search_url(app.opt.hf_endpoint, query, k_hf_search_limit), 0, 0, token, text, err))
            return send_error(res, 502, "could not search: " + err, "upstream");
        json hits;
        try {
            hits = json::parse(text);
        } catch (const std::exception &) {
            return send_error(res, 502, "the search answer is not JSON", "upstream");
        }
        std::vector<HfRepoHit> repos;
        if (!parse_hf_search(hits, repos, err)) return send_error(res, 502, err, "upstream");
        json out = json::array();
        for (const HfRepoHit & r : repos)
            out.push_back({{"id", r.id},
                           {"downloads", r.downloads},
                           {"likes", r.likes},
                           {"modified", r.modified},
                           {"gated", r.gated}});
        send_json(res, json{{"query", query}, {"repos", out}});
    });

    svr.Post("/api/hf/models", [&](const httplib::Request & req, httplib::Response & res) {
        HfRequest r;
        std::vector<HfModel> models;
        if (!read_hf_request(req, res, r, false) || !list_hf_models(app, res, r, models)) return;
        json out = json::array();
        for (const HfModel & m : models)
            out.push_back(hf_model_json(m));
        send_json(res, json{{"repo", r.ref.repo}, {"revision", r.ref.revision}, {"file", r.ref.file}, {"models", out}});
    });

    svr.Post("/api/hf/inspect", [&](const httplib::Request & req, httplib::Response & res) {
        HfRequest r;
        std::vector<HfModel> models;
        HfModel m;
        if (!read_hf_request(req, res, r, true) || !list_hf_models(app, res, r, models) ||
            !find_hf_model(res, r, models, m))
            return;
        json facts;
        std::string err;
        if (!inspect_remote_model(*app.net, app.opt.hf_endpoint, r.ref, m, r.token, app.scratch_dir,
                                  app.lib.models_dir(), app.loaded_session(), facts, err, app.model_estimate()))
            return send_error(res, 502, "could not read the header of " + m.name + ": " + err, "upstream");
        send_json(res, facts);
    });

    svr.Post("/api/hf/add", [&](const httplib::Request & req, httplib::Response & res) {
        HfRequest r;
        std::vector<HfModel> models;
        HfModel m;
        if (!read_hf_request(req, res, r, true) || !list_hf_models(app, res, r, models) ||
            !find_hf_model(res, r, models, m))
            return;
        if (!m.complete())
            return send_error(res, 409, r.ref.repo + ": " + m.name + " is a split set with shards missing",
                              "incomplete");
        const CatalogEntry e = hf_catalog_entry(app.opt.hf_endpoint, r.ref, m);
        const std::string err = app.lib.add_entry(e);
        if (!err.empty()) return send_error(res, 409, err);
        send_json(res, json{{"id", e.id}, {"title", e.title}, {"quant", e.quant}, {"bytes", m.bytes}}, 201);
    });

    svr.Delete(R"(/api/hf/entry/(.+))", [&](const httplib::Request & req, httplib::Response & res) {
        const std::string id = req.matches[1].str();
        if (!is_hf_catalog_id(id) && !is_url_catalog_id(id))
            return send_error(res, 404, "not an added entry", "not_found");
        const bool removed = app.lib.remove_entry(id);
        send_json(res, json{{"ok", removed}}, removed ? 200 : 404);
    });
}

} // namespace bmoe::server
