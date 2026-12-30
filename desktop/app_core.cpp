#include "app_core.h"

#include <cmath>
#include <filesystem>
#include <fstream>
#include <random>
#include <sstream>

namespace fs = std::filesystem;

namespace bmoe::desktop {

json prefs_to_json(const DesktopPrefs & p) {
    return json{{"closeToTray", p.close_to_tray},
                {"port", p.port},
                {"notifications", p.notifications},
                {"uiScale", p.ui_scale},
                {"serveOnNetwork", p.serve_on_network}};
}

bool merge_prefs(DesktopPrefs & p, const json & patch, std::string & err) {
    if (!patch.is_object()) {
        err = "preferences must be an object";
        return false;
    }
    DesktopPrefs next = p;
    for (auto it = patch.begin(); it != patch.end(); ++it) {
        const std::string & k = it.key();
        const json & v = it.value();
        if (k == "closeToTray" || k == "notifications" || k == "serveOnNetwork") {
            if (!v.is_boolean()) {
                err = k + " must be true or false";
                return false;
            }
            (k == "closeToTray"     ? next.close_to_tray
             : k == "notifications" ? next.notifications
                                    : next.serve_on_network) = v.get<bool>();
        } else if (k == "port") {
            if (!v.is_number_integer() ||
                (v.get<long long>() != 0 && (v.get<long long>() < kMinPort || v.get<long long>() > kMaxPort))) {
                err = "port must be 0 (the server's default) or from " + std::to_string(kMinPort) + " to " +
                      std::to_string(kMaxPort);
                return false;
            }
            next.port = (int) v.get<long long>();
        } else if (k == "uiScale") {
            if (!v.is_number() || !std::isfinite(v.get<double>()) || v.get<double>() < kMinUiScale ||
                v.get<double>() > kMaxUiScale) {
                err = "uiScale must be a number from " + json(kMinUiScale).dump() + " to " + json(kMaxUiScale).dump();
                return false;
            }
            next.ui_scale = v.get<double>();
        }
    }
    p = next;
    return true;
}

DesktopPrefs load_prefs(const std::string & path, std::string & warning) {
    DesktopPrefs p;
    std::ifstream in(fs::u8path(path), std::ios::binary);
    if (!in) return p;
    std::ostringstream ss;
    ss << in.rdbuf();
    try {
        std::string err;
        if (!merge_prefs(p, json::parse(ss.str()), err)) warning = path + ": " + err + "; using the defaults";
    } catch (const std::exception & e) {
        warning = path + " is not JSON (" + e.what() + "); using the defaults";
    }
    return p;
}

bool save_prefs(const std::string & path, const DesktopPrefs & p, std::string & err) {
    std::error_code ec;
    fs::create_directories(fs::u8path(path).parent_path(), ec);
    // Written aside and renamed over, so a crash mid-write never leaves half a file.
    const fs::path tmp = fs::u8path(path + ".tmp");
    {
        std::ofstream out(tmp, std::ios::binary | std::ios::trunc);
        out << prefs_to_json(p).dump(2) << "\n";
        if (!out) {
            err = "could not write " + tmp.u8string();
            return false;
        }
    }
    fs::rename(tmp, fs::u8path(path), ec);
    if (ec) {
        err = "could not replace " + path + ": " + ec.message();
        return false;
    }
    return true;
}

std::string new_network_key() {
    constexpr int kKeyBytes = 32;
    std::random_device rd; // the system's random source on every target this app is built for
    std::string key;
    static const char * hex = "0123456789abcdef";
    for (int i = 0; i < kKeyBytes; ++i) {
        const unsigned b = rd() & 0xFF;
        key += hex[b >> 4];
        key += hex[b & 0xF];
    }
    return key;
}

std::string network_key(const std::string & path, bool replace, std::string & err) {
    if (!replace) {
        std::ifstream in(fs::u8path(path), std::ios::binary);
        std::string key;
        if (in && std::getline(in, key) && !key.empty()) return key;
    }
    const std::string key = new_network_key();
    std::error_code ec;
    fs::create_directories(fs::u8path(path).parent_path(), ec);
    const fs::path tmp = fs::u8path(path + ".tmp");
    {
        std::ofstream out(tmp, std::ios::binary | std::ios::trunc);
        out << key << "\n";
        if (!out) {
            err = "could not write " + tmp.u8string();
            return "";
        }
    }
    // Before it gets its name: the key is never readable by others under it.
    fs::permissions(tmp, fs::perms::owner_read | fs::perms::owner_write, fs::perm_options::replace, ec);
    fs::rename(tmp, fs::u8path(path), ec);
    if (ec) {
        err = "could not replace " + path + ": " + ec.message();
        return "";
    }
    return key;
}

std::string server_origin(int port) {
    return "http://127.0.0.1:" + std::to_string(port);
}

ServerReadiness server_readiness(int status, const std::string & body) {
    ServerReadiness reply;
    reply.serving = status > 0;
    if (status != 503) return reply;
    const json data = json::parse(body, nullptr, false);
    if (!data.is_object() || !data.contains("code") || data["code"] != "starting") return reply;
    reply.serving = false;
    if (data.contains("module") && data["module"].is_string()) reply.module = data["module"].get<std::string>();
    if (data.contains("step") && data["step"].is_number_integer()) reply.step = data["step"].get<int>();
    reply.probing = data.contains("probing") && data["probing"] == true;
    return reply;
}

bool same_origin(const std::string & url, const std::string & origin) {
    if (url.size() < origin.size() || url.compare(0, origin.size(), origin) != 0) return false;
    if (url.size() == origin.size()) return true;
    const char next = url[origin.size()];
    return next == '/' || next == '?' || next == '#';
}

bool is_update_file(const std::string & path, const std::string & updates_dir) {
    if (path.empty() || updates_dir.empty()) return false;
    std::error_code ec;
    const fs::path file = fs::canonical(fs::u8path(path), ec);
    if (ec || !fs::is_regular_file(file, ec)) return false;
    const fs::path dir = fs::canonical(fs::u8path(updates_dir), ec);
    if (ec) return false;
    return file.parent_path() == dir;
}

ServerLaunch server_launch(const std::string & server_path,
                           const std::string & resources_dir,
                           const std::string & data_dir,
                           int preferred_port,
                           const std::string & port_file,
                           long parent_pid,
                           const std::string & network_key_file,
                           const std::vector<std::string> & extra_args) {
    ServerLaunch l;
    l.server_path = server_path;
    // The server picks the port, not the app: a port the app probed free could be taken before the
    // server bound it, and the app would then show another program's page in the window.
    if (preferred_port > 0) l.args = {"--port", std::to_string(preferred_port)};
    l.args.insert(l.args.end(), {"--port-fallback", "--port-file", port_file});
    // Every address, so the window (on loopback) and the network both reach it; the server keeps
    // files, commands and keys to loopback whatever it listens on.
    if (!network_key_file.empty())
        l.args.insert(l.args.end(), {"--host", "0.0.0.0", "--api-key-file", network_key_file});
    if (parent_pid > 0) {
        l.args.push_back("--parent-pid");
        l.args.push_back(std::to_string(parent_pid));
    }
    if (!data_dir.empty()) {
        l.args.push_back("--data-dir");
        l.args.push_back(data_dir);
    }
    // A bundle keeps code and data apart (macOS signs Contents/MacOS as code only): the server is
    // told where its UI and catalog went. Beside the executable, it finds them on its own.
    if (!resources_dir.empty()) {
        std::error_code ec;
        const fs::path res = fs::u8path(resources_dir);
        if (fs::exists(res / "ui" / "index.html", ec)) {
            l.args.push_back("--ui-dir");
            l.args.push_back((res / "ui").u8string());
        }
        if (fs::exists(res / "catalog" / "models.json", ec)) {
            l.args.push_back("--catalog");
            l.args.push_back((res / "catalog" / "models.json").u8string());
        }
        if (fs::is_directory(res / "skills", ec)) {
            l.args.push_back("--skills-dir");
            l.args.push_back((res / "skills").u8string());
        }
    }
    l.args.insert(l.args.end(), extra_args.begin(), extra_args.end());
    return l;
}

std::string js_string(const std::string & s) {
    return json(s).dump(-1, ' ', false, json::error_handler_t::replace);
}

std::string bridge_script() {
    return R"JS((function () {
  if (window.bmoeDesktop) return;
  var api = {};
  ['info', 'pickFolder', 'pickFile', 'notify', 'openExternal', 'setPrefs', 'restartServer', 'newNetworkKey', 'applyUpdate'].forEach(function (n) {
    api[n] = function () { return window['__bmoe_' + n].apply(null, arguments); };
  });
  Object.defineProperty(window, 'bmoeDesktop', { value: Object.freeze(api) });
  // Another site opens in the browser: the window shows this server's pages and nothing else.
  var elsewhere = function (href) {
    try {
      var u = new URL(href, location.href);
      return (u.protocol === 'http:' || u.protocol === 'https:') && u.origin !== location.origin ? u.href : null;
    } catch (e) { return null; }
  };
  document.addEventListener('click', function (e) {
    var a = e.target && e.target.closest ? e.target.closest('a[href]') : null;
    var href = a && elsewhere(a.getAttribute('href'));
    if (href) { e.preventDefault(); window.__bmoe_openExternal(href); }
  }, true);
  var open = window.open;
  window.open = function (url) {
    var href = url && elsewhere(String(url));
    if (href) { window.__bmoe_openExternal(href); return null; }
    return open.apply(window, arguments);
  };
})();)JS";
}

} // namespace bmoe::desktop
