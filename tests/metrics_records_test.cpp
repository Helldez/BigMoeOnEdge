// Unit tests for what the server keeps for a person to read (server/metrics_records.h,
// server/log_ring.h): a record per model loaded, written from the server's own events in the shape
// the phone apps wrote; recording off writes nothing; a name from a request never leaves the
// records folder; the engine log keeps its last lines. No HTTP, no session, no model.
//
// Checks are explicit (not <cassert>): the Release build defines NDEBUG, which compiles assert out.

#include "event_bus.h"
#include "log_ring.h"
#include "metrics_records.h"

#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <sstream>
#include <string>

namespace fs = std::filesystem;
using namespace bmoe::server;

static int g_failures = 0;

static void check(bool ok, const std::string & what) {
    if (!ok) {
        std::fprintf(stderr, "FAIL: %s\n", what.c_str());
        ++g_failures;
    }
}

static std::string read_all(const std::string & path) {
    std::ifstream in(fs::u8path(path), std::ios::binary);
    std::ostringstream s;
    s << in.rdbuf();
    return s.str();
}

static json ready_state() {
    return json{{"version", "9.9.9"},
                {"state", "ready"},
                {"model",
                 {{"name", "tiny model.gguf"},
                  {"arch", "qwen3moe"},
                  {"n_ctx", 4096},
                  {"n_expert_used", 8},
                  {"streaming", true},
                  {"compute_threads", 4},
                  {"busy_threads", 6}}}};
}

static json token(int step, double wall) {
    return json{{"step", step}, {"steps", 3}, {"wall_ms", wall}, {"read_mib", 1.25}, {"cpu_temp_c", 51.5}};
}

static void names_tests() {
    check(is_record_name("bmoe-20261211-101500.csv"), "a record's name");
    check(is_record_name("bmoe-20261211-101500-2.csv"), "a second record in the same second");
    check(!is_record_name("../settings.json"), "a path out of the folder");
    check(!is_record_name("bmoe-20261211-101500.csv/../../x"), "a name with a path after it");
    check(!is_record_name("settings.json"), "another file of the data folder");
    check(!is_record_name(""), "nothing");
}

static void records_tests() {
    const fs::path dir = fs::temp_directory_path() / ("bmoe-records-test-" + std::to_string(std::rand()));
    fs::remove_all(dir);
    EventBus bus;
    {
        MetricsRecords rec(bus, (dir / "metrics").u8string(), (dir / "metrics.json").u8string(),
                           [] { return json{{"model", "x.gguf"}, {"ctx-size", 4096}, {"moe-overlap", true}}; });
        check(!rec.recording(), "recording starts off");

        // Off: a load and an answer leave nothing.
        bus.publish("state", ready_state());
        bus.publish("token", token(1, 80));
        check(rec.list()["records"].empty(), "nothing is written while recording is off");

        // On while a model is ready: its record starts at once.
        std::string err;
        check(rec.set_recording(true, err), "recording turns on: " + err);
        json l = rec.list();
        check(l["recording"] == true && l["records"].size() == 1, "turning on with a model ready starts a record");
        const std::string name = l["records"][0]["name"];
        check(l["records"][0]["current"] == true, "the record being written is marked current");

        bus.publish("token", token(1, 80));
        bus.publish("token", token(2, 70.5));
        bus.publish("done", json{{"tokens", 2}, {"tok_s", 13.2}, {"prefill_s", 0.4}, {"n_prompt", 12}, {"n_past", 14}});
        bus.publish("token", token(1, 60)); // the next answer
        const std::string path = rec.path_of(name);
        check(!path.empty(), "the current record has a path");
        const std::string text = read_all(path);
        check(text.rfind("# bmoe_metrics v=server engine=9.9.9 model=tiny_model.gguf arch=qwen3moe n_ctx=4096 "
                         "n_expert_used=8 streaming=1 compute_threads=4 busy_threads=6\n",
                         0) == 0,
              "the first line says what the session is: " + text.substr(0, 120));
        check(text.find("\n# ctx_size=4096 moe_overlap=1\n") != std::string::npos,
              "the second line is the configuration");
        check(text.find("\nstep,steps,wall_ms,") != std::string::npos &&
                  text.find(",cpu_temp_c,turn\n") != std::string::npos,
              "the column header");
        check(text.find("\n1,3,80,,,,,,1.2500,,,,,,,,,51.5000,1\n") != std::string::npos, "a token row");
        check(text.find("\n2,3,70.5000,") != std::string::npos, "a fraction keeps four places");
        check(text.find("# summary turn=1 tokens=2 tok/s=13.200 prefill_s=0.400 n_prompt=12 n_past=14") !=
                  std::string::npos,
              "the answer's summary line");
        check(text.find(",2\n") != std::string::npos, "step 1 again is the next answer");

        // Unloaded, then loaded again: a second record, the first no longer current.
        bus.publish("state", json{{"state", "empty"}});
        bus.publish("state", ready_state());
        l = rec.list();
        check(l["records"].size() == 2, "a new load is a new record");
        check(l["records"][1]["name"] == name && l["records"][1]["current"] == false, "the older record, newest first");

        check(!rec.remove("../metrics.json"), "a path out of the folder is not deleted");
        check(fs::exists(dir / "metrics.json"), "the choice is kept");
        check(rec.remove(name), "a record is deleted");
        check(rec.path_of(name).empty(), "a deleted record is gone");

        check(rec.set_recording(false, err), "recording turns off");
        check(rec.list()["records"][0]["current"] == false, "off ends the record being written");
    }
    // A server started again keeps the choice.
    {
        std::string err;
        MetricsRecords again(bus, (dir / "metrics").u8string(), (dir / "metrics.json").u8string(), nullptr);
        check(!again.recording(), "off is kept across a start");
        check(again.set_recording(true, err), "on again");
    }
    {
        MetricsRecords again(bus, (dir / "metrics").u8string(), (dir / "metrics.json").u8string(), nullptr);
        check(again.recording(), "on is kept across a start");
    }
    bus.publish("token", token(1, 1)); // no listener left: nothing reaches a record that is gone
    fs::remove_all(dir);
}

static void log_ring_tests() {
    LogRing ring(3);
    check(ring.tail(10).empty(), "an empty log");
    for (int i = 1; i <= 5; ++i)
        ring.push("line " + std::to_string(i));
    const auto all = ring.tail(10);
    check(all.size() == 3 && all.front() == "line 3" && all.back() == "line 5", "the last lines, oldest first");
    const auto two = ring.tail(2);
    check(two.size() == 2 && two.front() == "line 4", "the last two");
}

int main() {
    names_tests();
    records_tests();
    log_ring_tests();
    if (g_failures) {
        std::fprintf(stderr, "%d check(s) failed\n", g_failures);
        return 1;
    }
    std::printf("metrics records: all checks passed\n");
    return 0;
}
