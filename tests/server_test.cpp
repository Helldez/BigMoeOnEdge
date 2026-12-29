// Unit tests for bmoe-server's policy (server/): the rules that decide what the engine is fed and
// which value wins, driven without HTTP, a session or a model.
//
//   * the chat protocol: which request fields become an engine turn, and what a turn's result
//     (text, tool calls, token counts) looks like on the wire;
//   * the turn queue: first come first served, a bound, and a caller that gives its place up;
//   * the settings layers: defaults < plan < user < launch, what a reset removes, what persists;
//   * the JSON edges: form values to parameter strings and back;
//   * access: which host names, origins, keys and content types reach the API, and when the server
//     may not start at all;
//   * decide: the request fields a decision is read from, and its answer on the wire;
//   * model files: which names make a split set, and how a directory's files group into models;
//   * the plan view: one shape for every machine (an NPU phone, a discrete card, the cores alone),
//     the device roles and their words, the memory pools, the decision groups.
//   * downloads: which curl failures are retried and after how long, what a resume still needs on
//     disk, and that deleting a partial download stays inside the models folder;
//   * events: how many streams may be open, and that a stream that ends gives its place back;
//   * a streamed turn: a stretch with nothing to send is broken by a keep-alive after the ping
//     interval, whatever the machine's speed, and never between two frames of the turn;
//   * a model from a link: which links are taken, the entry they become, the size a HEAD gives,
//     and that a server with no curl leaves the size unknown rather than refuse the link;
//   * deleting a model: named as the listing names it, a split set whole, nothing outside the
//     models folder, the loaded model recognised by identity.
//
// Checks are explicit (not <cassert>): the Release build defines NDEBUG, which compiles assert out.

#include "access.h"
#include "agent_protocol.h"
#include "anthropic_messages.h"
#include "client_watch.h"
#include "cpu_thermal.h"
#include "decide_protocol.h"
#include "device_pictures.h"
#include "download_policy.h"
#include "event_bus.h"
#include "hf_repo.h"
#include "http_fetch.h"
#include "image_part.h"
#include "json_util.h"
#include "llama_compat.h"
#include "text_completion.h"
#include "model_delete.h"
#include "model_discover.h"
#include "run_log.h"
#include "load_notice.h"
#include "header_facts.h"
#include "model_inspect.h"
#include "model_pick.h"
#include "hf_cache.h"
#include "user_dirs.h"
#include "model_files.h"
#include "openai_chat.h"
#include "openai_responses.h"
#include "param_keys.h"
#include "server_options.h"
#include "plan_view.h"
#include "request_sampling.h"
#include "log_file.h"
#include "service_spec.h"
#include "settings_store.h"
#include "stream_keepalive.h"
#include "sha256.h"
#include "turn_queue.h"
#include "url_entry.h"

#include "bmoe/planner.h"
#include "bmoe/probe.h"
#include "gguf.h"

#include <algorithm>
#include <atomic>
#include <cmath>
#include <condition_variable>
#include <chrono>
#include <limits>
#include <map>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <mutex>
#include <set>
#include <string>
#include <thread>
#include <utility>
#include <vector>

#include <filesystem>

namespace fs = std::filesystem;

using namespace bmoe;
using namespace bmoe::server;

static int failures = 0;
// A 1x1 PNG as a data URL, quoted: the image every protocol's checks send.
static const char * PNG_DATA_URL =
    "\"data:image/"
    "png;base64,iVBORw0KGgoAAAANSUhEUgAAAAEAAAABCAYAAAAfFcSJAAAADUlEQVR42mNkYPhfDwAChwGA60e6kgAAAABJRU5ErkJggg==\"";

static void check(bool ok, const std::string & what) {
    std::printf("[%s] %s\n", ok ? "PASS" : "FAIL", what.c_str());
    if (!ok) ++failures;
}

static OpenAiChatRequest
parsed(const std::string & body, bool * ok = nullptr, std::string * err = nullptr, bool think = true) {
    OpenAiChatRequest r;
    std::string e;
    RunConfig cfg;
    cfg.n_predict = 100;
    cfg.think = think;
    const bool good = parse_chat_request(json::parse(body), cfg, r, e);
    if (ok) *ok = good;
    if (err) *err = e;
    return r;
}

static void protocol_tests() {
    bool ok = false;
    std::string err;
    {
        const OpenAiChatRequest r = parsed(R"j({"messages":[{"role":"developer","content":"be brief"},
            {"role":"user","content":[{"type":"text","text":"a"},{"type":"text","text":"b"}]}]})j",
                                           &ok);
        check(ok && r.turn.messages.size() == 2 && r.turn.messages[0].role == "system" &&
                  r.turn.messages[1].content == "ab",
              "developer is system, and text parts join");
        check(r.turn.n_predict == 100 && r.turn.think && !r.stream && !r.include_usage && r.turn.tools.empty() &&
                  r.turn.json_schema.empty(),
              "what a request leaves out comes from the config");
    }
    {
        const OpenAiChatRequest r = parsed(R"j({"messages":[{"role":"user","content":"read it"},
            {"role":"assistant","content":null,"tool_calls":[{"id":"c1","type":"function",
              "function":{"name":"read","arguments":"{\"path\":\"a.py\"}"}}]},
            {"role":"tool","tool_call_id":"c1","content":"print(1)"}],
            "tools":[{"type":"function","function":{"name":"read","description":"Read a file",
              "parameters":{"type":"object","properties":{"path":{"type":"string"}}}}}],
            "tool_choice":"required","stream":true,"stream_options":{"include_usage":true},
            "max_tokens":7})j",
                                           &ok);
        check(ok && r.turn.messages.size() == 3, "an agent's history parses");
        const ChatMessage & call = r.turn.messages[1];
        check(call.content.empty() && call.tool_calls.size() == 1 && call.tool_calls[0].id == "c1" &&
                  call.tool_calls[0].name == "read" && call.tool_calls[0].arguments == "{\"path\":\"a.py\"}",
              "an assistant turn with null content keeps its call");
        check(r.turn.messages[2].role == "tool" && r.turn.messages[2].tool_call_id == "c1" &&
                  r.turn.messages[2].content == "print(1)",
              "a tool message keeps the call it answers");
        check(r.turn.tools.size() == 1 && r.turn.tools[0].name == "read" &&
                  json::parse(r.turn.tools[0].parameters)["properties"].contains("path"),
              "a tool's schema travels as JSON text");
        check(r.turn.tool_choice == ToolChoice::Required && r.stream && r.include_usage && r.turn.n_predict == 7,
              "tool_choice, stream, include_usage and max_tokens are read");
        check(!r.turn.parallel_tool_calls.has_value(), "no parallel_tool_calls leaves it to the template");
    }
    for (const char * v : {"true", "false"})
        check(parsed(std::string(R"j({"messages":[{"role":"user","content":"hi"}],"parallel_tool_calls":)j") + v + "}")
                      .turn.parallel_tool_calls == (std::string(v) == "true"),
              std::string("parallel_tool_calls ") + v + " is the request's");
    check(!parsed(R"j({"messages":[{"role":"user","content":"hi"}],"parallel_tool_calls":"no"})j")
               .turn.parallel_tool_calls.has_value(),
          "a parallel_tool_calls that is not a boolean leaves it to the template");
    {
        const OpenAiChatRequest r = parsed(R"j({"messages":[{"role":"user","content":"x"},
            {"role":"assistant","tool_calls":[{"function":{"name":"f","arguments":{"k":1}}}]},
            {"role":"tool","content":"ok"}]})j",
                                           &ok);
        check(ok && r.turn.messages[1].tool_calls[0].arguments == "{\"k\":1}",
              "arguments sent as an object are carried as their text");
    }
    parsed(R"j({"messages":[{"role":"user","content":"hi"},{"role":"assistant","content":"yo"}]})j", &ok, &err);
    check(!ok && err.find("last message") != std::string::npos, "a conversation ending on an answer is refused");
    {
        // An image part: the data URL's bytes on the message, its marker in the text where it was.
        const OpenAiChatRequest r = parsed(
            R"j({"messages":[{"role":"user","content":[{"type":"text","text":"What is this?"},{"type":"image_url","image_url":{"url":"data:image/png;base64,iVBORw0KGgoAAAANSUhEUgAAAAEAAAABCAYAAAAfFcSJAAAADUlEQVR42mNkYPhfDwAChwGA60e6kgAAAABJRU5ErkJggg=="}}]}]})j",
            &ok);
        check(ok && r.turn.messages.size() == 1 && r.turn.messages[0].images.size() == 1 &&
                  r.turn.messages[0].images[0].mime == "image/png" &&
                  r.turn.messages[0].images[0].bytes.compare(0, 4, "\x89PNG") == 0 &&
                  r.turn.messages[0].content == std::string("What is this?\n") + image_marker(),
              "an image_url part becomes the message's image, placed in the text by the marker");
        parsed(
            R"j({"messages":[{"role":"user","content":[{"type":"image_url","image_url":{"url":"https://x/y.png"}}]}]})j",
            &ok, &err);
        check(!ok && err.find("fetches no URLs") != std::string::npos, "an image URL to fetch is refused, not dropped");
        parsed(
            R"j({"messages":[{"role":"user","content":[{"type":"image_url","image_url":{"url":"data:image/png;base64,!!"}}]}]})j",
            &ok, &err);
        check(!ok && err.find("base64") != std::string::npos, "an image that is not base64 is refused");
        parsed(R"j({"messages":[{"role":"user","content":[{"type":"input_audio","input_audio":{}}]}]})j", &ok, &err);
        check(!ok && err.find("audio") != std::string::npos, "an audio part is refused, not dropped");
        // The per-message limit and the role rule, the same on every protocol (image_part.h).
        const std::string part = R"j({"type":"image_url","image_url":{"url":)j" + std::string(PNG_DATA_URL) + "}}";
        std::string many;
        for (size_t i = 0; i <= k_max_images_per_message; ++i)
            many += (i ? "," : "") + part;
        parsed(R"j({"messages":[{"role":"user","content":[)j" + many + "]}]}", &ok, &err);
        check(!ok && err.find("at most " + std::to_string(k_max_images_per_message)) != std::string::npos,
              "one image over the per-message limit is refused, naming the limit");
        many.clear();
        for (size_t i = 0; i < k_max_images_per_message; ++i)
            many += (i ? "," : "") + part;
        parsed(R"j({"messages":[{"role":"user","content":[)j" + many + "]}]}", &ok, &err);
        check(ok, "the limit itself is allowed");
        for (const char * role : {"system", "assistant", "tool"}) {
            parsed(R"j({"messages":[{"role":")j" + std::string(role) + R"j(","content":[)j" + part +
                       R"j(]},{"role":"user","content":"hi"}]})j",
                   &ok, &err);
            check(!ok && err.find("user message") != std::string::npos,
                  std::string("an image on a ") + role + " message is refused: only a user message carries one");
        }
    }
    parsed(R"j({"messages":[{"role":"user","content":"hi"}],"tools":[{"type":"web_search"}]})j", &ok);
    check(!ok, "a tool that is not a function is refused");
    parsed(R"j({"messages":[{"role":"user","content":"hi"}],"tool_choice":"sometimes"})j", &ok);
    check(!ok, "an unknown tool_choice is refused");
    parsed(R"j({"messages":[]})j", &ok);
    check(!ok, "an empty conversation is refused");
    // A field of the wrong type is the client's mistake: refused with a reason, never thrown.
    parsed(R"j({"messages":[{"role":1,"content":"hi"}]})j", &ok, &err);
    check(!ok && err.find("role") != std::string::npos, "a role that is not a string is refused, not thrown");
    parsed(R"j({"messages":[{"role":"user","content":[{"type":{"x":1},"text":"a"}]}]})j", &ok, &err);
    check(!ok && err.find("content") != std::string::npos, "a part type that is not a string is refused");
    parsed(R"j({"messages":[{"role":"user","content":"hi"}],"tools":[{"type":7,"function":{"name":"f"}}]})j", &ok);
    check(!ok, "a tool type that is not a string is refused");
    parsed(R"j({"messages":[{"role":"user","content":"hi"}],"tools":[{"function":{"name":"f"}}]})j", &ok);
    check(ok, "a tool with no type is a function, as before");
    parsed(R"j({"messages":[{"role":null,"content":"hi"}]})j", &ok, &err);
    check(!ok && err.find("role") != std::string::npos, "a null role is an unsupported one");
    int shape = 0;
    for (const char * body : {R"j({"messages":[{"role":"user","content":"hi","tool_calls":7}]})j",
                              R"j({"messages":[{"role":"assistant","content":"a","tool_calls":[{"function":
                                  {"name":"f","arguments":[1]}}]},{"role":"user","content":"b"}]})j",
                              R"j({"messages":"hi"})j", R"j({"messages":[[1]]})j", R"j([1])j", R"j(7)j",
                              R"j({"messages":[{"role":"user","content":"hi"}],"stream":"yes","think":3,
                                  "stream_options":7,"tool_choice":7,"max_tokens":"9"})j"}) {
        bool threw = false;
        try {
            parsed(body, &ok, &err);
        } catch (const std::exception &) {
            threw = true;
        }
        check(!threw, "a body of the wrong shape is answered, not thrown (#" + std::to_string(++shape) + ")");
    }
    check(!parsed(R"j({"messages":[{"role":"user","content":"hi"}],"think":false})j").turn.think &&
              !parsed(R"j({"messages":[{"role":"user","content":"hi"}],"reasoning_effort":"none"})j").turn.think &&
              parsed(R"j({"messages":[{"role":"user","content":"hi"}],"reasoning_effort":"low"})j").turn.think &&
              parsed(R"j({"messages":[{"role":"user","content":"hi"}],"reasoning_effort":"none","think":true})j")
                  .turn.think,
          "thinking: the server's own field wins, and only effort none turns it off");
    check(
        parsed(R"j({"messages":[{"role":"user","content":"hi"}],"reasoning_effort":"high"})j", nullptr, nullptr, false)
                .turn.think &&
            !parsed(R"j({"messages":[{"role":"user","content":"hi"}]})j", nullptr, nullptr, false).turn.think,
        "thinking off by default: any effort but none turns it on, and no field keeps the default");
    {
        // The level reaches the template as the client typed it: the server holds no list of levels.
        const OpenAiChatRequest xhigh = parsed(
            R"j({"messages":[{"role":"user","content":"hi"}],"reasoning_effort":"xhigh"})j", nullptr, nullptr, false);
        check(xhigh.turn.think && xhigh.turn.reasoning_effort == "xhigh",
              "reasoning_effort: a level turns thinking on and is forwarded verbatim");
        const OpenAiChatRequest off =
            parsed(R"j({"messages":[{"role":"user","content":"hi"}],"reasoning_effort":"off"})j");
        check(!off.turn.think && off.turn.reasoning_effort == "off", "reasoning_effort: off turns thinking off");
        const OpenAiChatRequest kw = parsed(
            R"j({"messages":[{"role":"user","content":"hi"}],"chat_template_kwargs":{"reasoning_effort":"low"}})j",
            nullptr, nullptr, false);
        check(kw.turn.think && kw.turn.reasoning_effort == "low",
              "chat_template_kwargs.reasoning_effort is read as llama.cpp clients send it");
        check(parsed(R"j({"messages":[{"role":"user","content":"hi"}]})j").turn.reasoning_effort.empty() &&
                  parsed(R"j({"messages":[{"role":"user","content":"hi"}]})j").turn.reasoning_budget == -1,
              "no field: no effort passed and no reasoning budget");

        // The session's settings are the default a request overrides.
        RunConfig cfg;
        cfg.n_predict = 100;
        cfg.think = true;
        cfg.reasoning_effort = "off";
        cfg.reasoning_budget = 512;
        OpenAiChatRequest r;
        std::string e;
        check(parse_chat_request(json::parse(R"j({"messages":[{"role":"user","content":"hi"}]})j"), cfg, r, e) &&
                  !r.turn.think && r.turn.reasoning_effort == "off" && r.turn.effort_from_settings &&
                  r.turn.reasoning_budget == 512,
              "the configured effort decides the default switch, and the configured budget holds");
        r = {};
        check(parse_chat_request(json::parse(R"j({"messages":[{"role":"user","content":"hi"}],
                "reasoning_effort":"high","reasoning_budget_tokens":64})j"),
                                 cfg, r, e) &&
                  r.turn.think && r.turn.reasoning_effort == "high" && !r.turn.effort_from_settings &&
                  r.turn.reasoning_budget == 64,
              "a request's effort and reasoning_budget_tokens beat the session's");
        r = {};
        check(parse_chat_request(json::parse(R"j({"messages":[{"role":"user","content":"hi"}],
                "thinking_budget_tokens":0})j"),
                                 cfg, r, e) &&
                  r.turn.reasoning_budget == 0,
              "thinking_budget_tokens, llama-server's older name, is read too");
        r = {};
        check(parse_chat_request(json::parse(R"j({"messages":[{"role":"user","content":"hi"}],
                "reasoning_budget_tokens":-1})j"),
                                 cfg, r, e) &&
                  r.turn.reasoning_budget == 512,
              "reasoning_budget_tokens -1 keeps the configured budget, as on llama-server");
        r = {};
        check(!parse_chat_request(json::parse(R"j({"messages":[{"role":"user","content":"hi"}],
                "reasoning_budget_tokens":-5})j"),
                                  cfg, r, e) &&
                  !e.empty(),
              "a reasoning budget below -1 is refused");
        r = {};
        check(parse_chat_request(json::parse(R"j({"messages":[{"role":"user","content":"hi"}],
                "reasoning_effort":"high","think":false})j"),
                                 cfg, r, e) &&
                  !r.turn.think && r.turn.reasoning_effort == "high",
              "the server's own think still wins over an effort level");
    }

    const std::pair<const char *, const char *> formats[] = {
        {"null", ""},
        {"{}", ""},
        {R"j({"type":null})j", ""},
        {R"j({"type":""})j", ""},
        {R"j({"type":"text"})j", ""},
        {R"j({"type":"json_object"})j", R"j({"type":"object"})j"},
        {R"j({"type":"json_object","schema":{}})j", R"j({"type":"object"})j"},
        {R"j({"type":"json_object","schema":null})j", R"j({"type":"object"})j"},
        {R"j({"type":"json_schema"})j", R"j({"type":"object"})j"},
        {R"j({"type":"json_schema","json_schema":null})j", R"j({"type":"object"})j"},
        {R"j({"type":"json_schema","json_schema":{"schema":{}}})j", R"j({"type":"object"})j"},
        {R"j({"type":"json_schema","json_schema":{"name":"answer","description":"An answer","strict":true,
              "schema":{"type":"array","items":{"type":"string"}}}})j",
         R"j({"type":"array","items":{"type":"string"}})j"},
        {R"j({"type":"json_object","schema":{"type":"object","properties":{"city":{"type":"string"}},
              "required":["city"],"additionalProperties":false}})j",
         R"j({"type":"object","properties":{"city":{"type":"string"}},"required":["city"],"additionalProperties":false})j"},
    };
    for (const auto & format : formats) {
        const std::string body =
            std::string(R"j({"messages":[{"role":"user","content":"hi"}],"response_format":)j") + format.first + "}";
        const OpenAiChatRequest r = parsed(body.c_str(), &ok, &err);
        check(ok && r.turn.json_schema == format.second,
              "response_format maps to the template schema: " + std::string(format.first));
    }
    const std::pair<const char *, const char *> schema_fields[] = {
        {R"j("json_schema":null)j", ""},
        {R"j("json_schema":{})j", R"j({"type":"object"})j"},
        {R"j("json_schema":{"type":"array","items":{"type":"integer"}})j",
         R"j({"type":"array","items":{"type":"integer"}})j"},
        {R"j("json_schema":{"type":"string"},"response_format":{"type":"text"})j", R"j({"type":"string"})j"},
        {R"j("json_schema":{"type":"string"},"response_format":{"type":"json_object"})j", R"j({"type":"string"})j"},
        {R"j("json_schema":{"type":"string"},"response_format":{"type":"json_object","schema":{}})j",
         R"j({"type":"object"})j"},
        {R"j("json_schema":{"type":"string"},"response_format":{"type":"json_schema"})j", R"j({"type":"object"})j"},
        {R"j("json_schema":{"type":"string"},"response_format":{"type":"json_schema",
              "json_schema":{"schema":{"type":"integer"}}})j",
         R"j({"type":"integer"})j"},
    };
    for (const auto & fields : schema_fields) {
        const std::string body = std::string(R"j({"messages":[{"role":"user","content":"hi"}],)j") + fields.first + "}";
        const OpenAiChatRequest r = parsed(body.c_str(), &ok, &err);
        check(ok && r.turn.json_schema == fields.second,
              "top-level schema and response_format keep upstream precedence: " + std::string(fields.first));
    }
    for (const bool thinking : {false, true}) {
        json body = {{"messages", {{{"role", "user"}, {"content", "hi"}}}},
                     {"chat_template_kwargs", {{"enable_thinking", thinking}}},
                     {"stream", true},
                     {"response_format", {{"type", "json_object"}}},
                     {"tools", {{{"type", "function"}, {"function", {{"name", "lookup"}}}}}},
                     {"tool_choice", "auto"}};
        const OpenAiChatRequest r = parsed(body.dump().c_str(), &ok);
        check(ok && r.stream && r.turn.think == thinking && r.turn.json_schema == R"({"type":"object"})" &&
                  r.turn.tools.size() == 1 && r.turn.tools[0].name == "lookup",
              std::string("JSON output keeps tools and chat_template_kwargs.enable_thinking=") +
                  (thinking ? "true" : "false"));
    }
    int format_shape = 0;
    for (const char * format :
         {"false", "7", "[]", R"j("json_object")j", R"j({"type":7})j", R"j({"type":{}})j", R"j({"type":"xml"})j",
          R"j({"type":"json_object","schema":false})j", R"j({"type":"json_object","schema":[]})j",
          R"j({"type":"json_object","schema":"{}"})j", R"j({"type":"json_schema","json_schema":7})j",
          R"j({"type":"json_schema","json_schema":[]})j", R"j({"type":"json_schema","json_schema":{"schema":true}})j",
          R"j({"type":"json_schema","json_schema":{"schema":[]}})j",
          R"j({"type":"json_schema","json_schema":{"schema":"{}"}})j",
          R"j({"type":"json_schema","json_schema":{"name":7}})j",
          R"j({"type":"json_schema","json_schema":{"description":false}})j",
          R"j({"type":"json_schema","json_schema":{"strict":"yes"}})j"}) {
        const std::string body =
            std::string(R"j({"messages":[{"role":"user","content":"hi"}],"response_format":)j") + format + "}";
        bool threw = false;
        try {
            parsed(body.c_str(), &ok, &err);
        } catch (const std::exception &) {
            threw = true;
        }
        check(!threw && !ok && err.find("response_format") != std::string::npos,
              "an unsupported response_format is refused, not ignored or thrown (#" + std::to_string(++format_shape) +
                  ")");
    }
    for (const char * schema : {"true", "false", "7", "[]", R"j("{}")j"}) {
        const std::string body =
            std::string(R"j({"messages":[{"role":"user","content":"hi"}],"json_schema":)j") + schema + "}";
        bool threw = false;
        try {
            parsed(body.c_str(), &ok, &err);
        } catch (const std::exception &) {
            threw = true;
        }
        check(!threw && !ok && err.find("json_schema") != std::string::npos,
              "a top-level schema of the wrong shape is refused: " + std::string(schema));
    }

    // The token budget is bounded where it enters: by the parameter table, not by what an int holds.
    const auto budget = [&](const char * field) {
        const std::string body = std::string(R"j({"messages":[{"role":"user","content":"hi"}],)j") + field + "}";
        return parsed(body.c_str(), &ok, &err).turn.n_predict;
    };
    const int top = (int) find_param("n-predict")->max;
    check(budget(R"j("max_tokens":7)j") == 7 && ok, "a budget inside the bound is taken as given");
    check(budget(R"j("max_tokens":2147483647)j") == top && ok, "a budget past the bound is clamped to it");
    check(budget(R"j("max_tokens":18446744073709551615)j") == top && ok, "and so is one no int could hold");
    check(budget(R"j("max_completion_tokens":5,"max_tokens":9)j") == 5 && ok, "max_completion_tokens wins");
    check(budget(R"j("max_tokens":null)j") == 100 && ok && budget(R"j("max_tokens":0)j") == 100 && ok,
          "null and 0 leave the configured budget");
    budget(R"j("max_tokens":-1)j");
    check(!ok && err.find("max_tokens") != std::string::npos, "a negative budget is refused");
    budget(R"j("max_tokens":12.5)j");
    check(!ok, "a fractional budget is refused");
    budget(R"j("max_completion_tokens":"100")j");
    check(!ok && err.find("max_completion_tokens") != std::string::npos, "a budget that is not a number is refused");

    // Responses.
    RunResult r;
    r.ok = true;
    r.generated_text = "";
    r.tool_calls = {{"", "read", "{\"path\":\"a.py\"}"}, {"given", "grep", "{}"}};
    r.summary.n_generated = 12;
    r.summary.n_prompt = 30; // prefilled this turn
    r.summary.n_past = 512;  // context after the turn
    ensure_tool_call_ids(r.tool_calls, "chatcmpl-9");
    check(r.tool_calls[0].id == "call_chatcmpl-9_0" && r.tool_calls[1].id == "given",
          "a call without an id gets one, and a given id is kept");
    check(finish_reason(r, 100) == "tool_calls", "a turn that calls finishes with tool_calls");
    check(finish_reason(r, r.summary.n_generated) == "length",
          "parsed tool calls cannot hide an exhausted token budget");
    const ChatResponseMeta meta{"chatcmpl-9", 5, "m.gguf"};
    const json c = completion_json(meta, r, finish_reason(r, 100));
    const json & msg = c["choices"][0]["message"];
    check(msg["content"].is_null() && msg["tool_calls"].size() == 2 &&
              msg["tool_calls"][0]["function"]["arguments"] == "{\"path\":\"a.py\"}" &&
              msg["tool_calls"][0]["type"] == "function" && !msg["tool_calls"][0].contains("index"),
          "a completion carries the calls, with null content");
    check(c["usage"]["prompt_tokens"] == 500 && c["usage"]["completion_tokens"] == 12 &&
              c["usage"]["total_tokens"] == 512 && c["usage"]["prompt_tokens_details"]["cached_tokens"] == 470,
          "usage counts the whole prompt and reports the reused part as cached");
    const json d = tool_calls_delta(r.tool_calls);
    check(d["tool_calls"][1]["index"] == 1 && d["tool_calls"][1]["id"] == "given", "a streamed call carries its index");
    const json uc = usage_chunk_json(meta, r.summary);
    check(uc["choices"].empty() && uc["usage"]["total_tokens"] == 512, "the usage chunk has no choices");

    RunResult plain;
    plain.generated_text = "hi";
    plain.summary.n_generated = 3;
    check(finish_reason(plain, 3) == "length" && finish_reason(plain, 4) == "stop", "stop or length by the budget");
    // Every failure kind has its own stable name, and only Failed closes the session.
    {
        const RunError kinds[] = {
            RunError::None,          RunError::ContextFull,    RunError::EmptyPrompt, RunError::TemplateRejected,
            RunError::NeedsChatMode, RunError::InvalidRequest, RunError::Failed,      RunError::InvalidOutput};
        std::set<std::string> names;
        for (RunError k : kinds)
            names.insert(run_error_name(k));
        check(names.size() == sizeof(kinds) / sizeof(kinds[0]), "every failure kind has its own name");
        check(std::string(run_error_name(RunError::ContextFull)) == "context_full", "a full context is context_full");
        check(!run_error_recoverable(RunError::Failed) && !run_error_recoverable(RunError::None) &&
                  run_error_recoverable(RunError::ContextFull) && run_error_recoverable(RunError::TemplateRejected),
              "only a failed run closes the session");
    }
    plain.summary.n_predict = 3;
    check(finish_reason(plain, 1000) == "length", "a budget the context cut short is a length stop");
    plain.summary.n_predict = 8;
    check(finish_reason(plain, 1000) == "stop", "an answer that ended under the cut budget is a stop");
    plain.summary.n_predict = 8;
    check(finish_reason(plain, 0) == "stop", "with no ceiling, an answer short of the context's room is a stop");
    plain.summary.n_predict = 3;
    check(finish_reason(plain, 0) == "length", "with no ceiling, an answer that filled the context is a length stop");
    plain.summary.n_predict = 0;
    plain.cancelled = true;
    check(finish_reason(plain, 4) == "cancelled", "a cancelled turn says so");
    check(completion_json(meta, plain, "stop")["choices"][0]["message"]["content"] == "hi" &&
              !completion_json(meta, plain, "stop")["choices"][0]["message"].contains("tool_calls"),
          "an ordinary answer has text and no calls");
    RunResult partial;
    partial.ok = true;
    partial.generated_text = R"({"city":")";
    partial.reasoning_text = "The city is known.";
    partial.summary.n_predict = 3;
    partial.summary.n_generated = 3;
    const json limited = completion_json(meta, partial, finish_reason(partial, 10));
    check(limited["choices"][0]["finish_reason"] == "length" &&
              limited["choices"][0]["message"]["content"] == partial.generated_text &&
              limited["choices"][0]["message"]["reasoning_content"] == partial.reasoning_text,
          "a truncated JSON answer keeps its partial content, separate reasoning and length reason");
    partial.cancelled = true;
    const json cancelled = chunk_json(meta, json::object(), finish_reason(partial, 10));
    check(cancelled["choices"][0]["finish_reason"] == "cancelled" &&
              completion_json(meta, partial, finish_reason(partial, 10))["choices"][0]["message"]["content"] ==
                  partial.generated_text,
          "cancellation keeps its real reason and does not repair incomplete JSON");
}

// A stream's frames, as a client reads them: each event's name and its data.
static std::vector<std::pair<std::string, json>> sse_frames(const std::string & s) {
    std::vector<std::pair<std::string, json>> out;
    size_t at = 0;
    while (at < s.size()) {
        const size_t end = s.find("\n\n", at);
        if (end == std::string::npos) break;
        const std::string frame = s.substr(at, end - at);
        at = end + 2;
        const size_t nl = frame.find('\n');
        if (frame.rfind("event: ", 0) != 0 || nl == std::string::npos) continue;
        out.emplace_back(frame.substr(7, nl - 7), json::parse(frame.substr(nl + 1 + 6)));
    }
    return out;
}

static std::string names_of(const std::vector<std::pair<std::string, json>> & frames) {
    std::string s;
    for (const auto & f : frames)
        s += (s.empty() ? "" : " ") + f.first;
    return s;
}

static void block_stream_tests() {
    using T = BlockEvent::Type;
    BlockStream b;
    std::vector<BlockEvent> e = b.update("", "Let me");
    check(e.size() == 2 && e[0].type == T::Open && e[0].kind == BlockKind::Reasoning && e[1].text == "Let me",
          "the first reasoning opens a thinking block");
    e = b.update("", "Let me think");
    check(e.size() == 1 && e[0].type == T::Delta && e[0].text == " think", "a snapshot that extends sends the rest");
    e = b.update("Hi", "Let me think");
    check(e.size() == 3 && e[0].type == T::Close && e[0].kind == BlockKind::Reasoning && e[1].type == T::Open &&
              e[1].kind == BlockKind::Text && e[2].text == "Hi",
          "the answer closes the thinking and opens a text block");
    e = b.update("H", "Let me think");
    check(e.empty() && !b.diverged(), "a snapshot that takes text back sends nothing, and waits");
    e = b.update("Hi th\xC3", "Let me think");
    check(e.size() == 1 && e[0].text == " th", "half a UTF-8 character is held back");
    e = b.finish("Hi th\xC3\xA9re", "Let me think");
    check(e.size() == 2 && e[0].text == "\xC3\xA9re" && e[1].type == T::Close && !b.diverged(),
          "finish sends the rest of the final answer and closes the block");

    BlockStream d;
    d.update("<think>abc", "");
    e = d.finish("answer", "abc");
    check(d.diverged() && e.size() == 4 && e[0].type == T::Close && e[1].kind == BlockKind::Reasoning &&
              e[2].text == "abc",
          "a final answer that contradicts the stream is not sent over it, and is reported");
    BlockStream empty;
    check(empty.finish("", "").empty(), "a turn with no text has no blocks");

    std::vector<ChatMessage> m = {{"system", "a"}, {"system", "b"}, {"user", "q"}, {"system", "env"}, {"user", "r"}};
    place_system_messages(m);
    check(m.size() == 4 && m[0].role == "system" && m[0].content == "a\n\nb" && m[2].role == "user" &&
              m[2].content == "env",
          "leading system messages join; a later one is a user message, in its place");
    ChatRequest est;
    est.messages = {{"user", std::string(3000, 'x')}};
    check(estimate_prompt_tokens(est) > 900 && estimate_prompt_tokens(est) < 1100, "the estimate grows with the text");
}

// Calls streamed while the model writes them: the rules every protocol shares, then each framing.
static void tool_call_stream_tests() {
    using T = ToolCallEvent::Type;
    const auto id_for = [](size_t i) { return "call_r_" + std::to_string(i); };
    ToolCallStream s(id_for);
    std::vector<ToolCallEvent> e = s.update({{"", "write", ""}});
    check(e.empty() && s.opened() == 0, "a call whose arguments have not begun is not opened: its name may still grow");
    e = s.update({{"", "write_file", "{\"path\":\"a"}});
    check(e.size() == 2 && e[0].type == T::Open && e[0].id == "call_r_0" && e[0].name == "write_file" &&
              e[1].type == T::Delta && e[1].arguments == "{\"path\":\"a",
          "a call opens once its arguments begin, with the id it keeps, and sends what it has");
    e = s.update({{"", "write_file", "{\"path\":\"a.html\",\"content\":\"\xC3"}});
    check(e.size() == 1 && e[0].arguments == ".html\",\"content\":\"",
          "arguments that grow send the rest, held to whole characters");
    e = s.update({{"", "write_file", "{\"path\":\"b"}});
    check(e.empty() && !s.diverged(), "a snapshot that takes arguments back sends nothing, and waits");
    e = s.update({{"", "write_file", "{\"path\":\"a.html\",\"content\":\"\xC3\xA9\"}"}, {"", "run", "{\"c"}});
    check(e.size() == 4 && e[0].arguments == "\xC3\xA9\"}" && e[1].type == T::Close && e[1].index == 0 &&
              e[2].type == T::Open && e[2].index == 1 && e[3].arguments == "{\"c",
          "a second call opening closes the first, whose arguments are whole");
    std::vector<ChatToolCall> final_calls = {{"", "write_file", "{\"path\":\"a.html\",\"content\":\"\xC3\xA9\"}"},
                                             {"", "run", "{\"cmd\":\"ls\"}"},
                                             {"model_id", "get_info", "{}"}};
    e = s.finish(final_calls);
    check(e.size() == 5 && e[0].index == 1 && e[0].arguments == "md\":\"ls\"}" && e[1].type == T::Close &&
              e[2].type == T::Open && e[2].id == "model_id" && e[3].arguments == "{}" && e[4].type == T::Close &&
              !s.diverged(),
          "finish sends what the parsed calls add, and a call no token showed opens whole");
    check(final_calls[0].id == "call_r_0" && final_calls[1].id == "call_r_1" && final_calls[2].id == "model_id",
          "every final call carries the id its stream announced");
    ToolCallStream d(id_for);
    d.update({{"", "f", "{\"a\":1"}});
    std::vector<ChatToolCall> other = {{"", "f", "{\"b\":2}"}};
    d.finish(other);
    check(d.diverged(), "final arguments that contradict the stream are reported, never sent over it");

    // What a call's card reads while the model writes: the whole scalar members, never an exception.
    check(json_object_prefix("").empty() && json_object_prefix("[1,").empty() && json_object_prefix("{\"pa").empty() &&
              json_object_prefix("{\"path\":\"src/ma").empty(),
          "nothing whole yet is an empty object");
    check(json_object_prefix("{\"path\":\"a.html\",\"content\":\"<html>") == json{{"path", "a.html"}},
          "a whole member is read while the next is still being written");
    check(json_object_prefix("{\"cmd\":\"ls \\\"x\\\"\", \"n\": true, \"o\": {\"k\": [1, \"}\"]}, \"t\": 2,") ==
              json{{"cmd", "ls \"x\""}, {"n", true}, {"t", 2}},
          "escapes are decoded, nested values left out, scalars after them still read");

    // OpenAI chat: a call opens with its index, id and name, then its arguments by index.
    ToolCallStream o(id_for);
    const json opened = tool_call_events_delta(o.update({{"", "run", "{\"c"}}));
    check(opened["tool_calls"].size() == 2 && opened["tool_calls"][0]["index"] == 0 &&
              opened["tool_calls"][0]["id"] == "call_r_0" && opened["tool_calls"][0]["function"]["name"] == "run" &&
              opened["tool_calls"][0]["function"]["arguments"] == "" &&
              opened["tool_calls"][1]["function"]["arguments"] == "{\"c" && !opened["tool_calls"][1].contains("id"),
          "the chat delta names a call once, then streams its arguments");
    check(tool_call_events_delta(o.update({{"", "run", "{\"c"}})).is_null(), "nothing new is no chunk");

    // Anthropic: the text block closes before the call's block, the input arrives in pieces.
    RunResult r;
    r.generated_text = "On it.";
    r.tool_calls = {{"", "write_file", "{\"path\":\"h.txt\"}"}};
    const ChatResponseMeta meta{"msg_9", 5, "m.gguf"};
    AnthropicStream a(meta);
    std::string wire = a.start();
    wire += a.on_token("On it.", "");
    wire += a.on_token("On it.", "", {{"", "write_file", "{\"pa"}});
    wire += a.on_token("On it.", "", {{"", "write_file", "{\"path\":\"h."}});
    wire += a.finish(r, "tool_calls");
    const auto af = sse_frames(wire);
    check(names_of(af) == "message_start content_block_start content_block_delta content_block_stop "
                          "content_block_start content_block_delta content_block_delta content_block_delta "
                          "content_block_stop message_delta message_stop",
          "the call becomes a tool_use block while it is written, after the text block closes");
    std::string input;
    for (size_t i = 5; i <= 7; ++i)
        input += af[i].second["delta"]["partial_json"].get<std::string>();
    check(af[4].second["content_block"]["id"] == "call_msg_9_0" && af[4].second["index"] == 1 &&
              json::parse(input)["path"] == "h.txt",
          "the pieces join into the call's input, under the id the final answer uses");

    // Responses: the call is a function_call item from its first piece.
    ResponsesStream rs(meta);
    wire = rs.start();
    wire += rs.on_token("On it.", "");
    wire += rs.on_token("On it.", "", {{"", "write_file", "{\"pa"}});
    wire += rs.finish(r, "tool_calls");
    const auto rf = sse_frames(wire);
    std::string args;
    for (const auto & fr : rf)
        if (fr.first == "response.function_call_arguments.delta") args += fr.second["delta"].get<std::string>();
    const json & done = rf.back().second["response"];
    check(json::parse(args)["path"] == "h.txt" && done["output"].size() == 2 &&
              done["output"][0]["type"] == "message" && done["output"][1]["call_id"] == "call_msg_9_0" &&
              done["output"][1]["arguments"] == "{\"path\":\"h.txt\"}",
          "a Responses stream sends the arguments in pieces, and completes with the message then the call");
    bool same_index = true;
    for (const auto & fr : rf)
        if (fr.first.rfind("response.function_call_arguments", 0) == 0 ||
            (fr.first.rfind("response.output_item", 0) == 0 && fr.second["item"]["type"] == "function_call"))
            same_index = same_index && fr.second["output_index"] == 1;
    check(same_index, "every event of a call after text names the call's own output_index, the added one too");
}

static AnthropicRequest
anthropic(const std::string & body, bool * ok = nullptr, std::string * err = nullptr, bool think = false) {
    AnthropicRequest r;
    std::string e;
    RunConfig cfg;
    cfg.n_predict = 100;
    cfg.think = think;
    const bool good = parse_messages_request(json::parse(body), cfg, r, e);
    if (ok) *ok = good;
    if (err) *err = e;
    return r;
}

static void anthropic_tests() {
    bool ok = false;
    std::string err;
    {
        const AnthropicRequest r = anthropic(R"j({"model":"m","max_tokens":100,
            "messages":[{"role":"user","content":"hi"}],"thinking":{"type":"enabled","budget_tokens":2048}})j",
                                             &ok, &err);
        check(ok && r.turn.think && r.turn.reasoning_budget == 2048,
              "thinking.budget_tokens is the turn's reasoning budget: " + err);
        const AnthropicRequest plain =
            anthropic(R"j({"model":"m","max_tokens":100,"messages":[{"role":"user","content":"hi"}]})j", &ok, &err);
        check(ok && plain.turn.reasoning_budget == -1 && plain.turn.reasoning_effort.empty(),
              "no thinking block: no reasoning budget and no effort");
        anthropic(R"j({"model":"m","max_tokens":100,"messages":[{"role":"user","content":"hi"}],
            "thinking":{"type":"enabled","budget_tokens":"lots"}})j",
                  &ok, &err);
        check(!ok && !err.empty(), "a budget_tokens that is not an integer is refused");
    }
    {
        // What Claude Code sends: a metadata block first in system, text blocks, a system turn
        // after the first user message, a deferred tool, adaptive thinking.
        const AnthropicRequest r = anthropic(R"j({"model":"m","max_tokens":32000,"stream":true,
            "system":[{"type":"text","text":"x-anthropic-billing-header: cc_version=2.1.1.abc; cc_entrypoint=cli;"},
                      {"type":"text","text":"You are an agent.","cache_control":{"type":"ephemeral"}}],
            "messages":[{"role":"user","content":[{"type":"text","text":"<reminder/>"},{"type":"text","text":"do it"}]},
                        {"role":"system","content":[{"type":"text","text":"env"}]}],
            "tools":[{"name":"Write","description":"Write a file","input_schema":{"type":"object"}},
                     {"name":"Later","description":"x","input_schema":{"type":"object"},"defer_loading":true}],
            "thinking":{"type":"adaptive","display":"omitted"},"temperature":0.5,"stop_sequences":["x"],
            "metadata":{"user_id":"u"},"context_management":{"edits":[]}})j",
                                             &ok, &err);
        check(ok && r.stream && r.turn.n_predict == 32000, "a Claude Code request parses: " + err);
        check(r.turn.messages.size() == 3 && r.turn.messages[0].role == "system" &&
                  r.turn.messages[0].content == "You are an agent." &&
                  r.turn.messages[1].content == "<reminder/>\n\ndo it" && r.turn.messages[2].role == "user" &&
                  r.turn.messages[2].content == "env",
              "the per-request metadata block is dropped, blocks join, a later system turn is a user message");
        check(r.turn.tools.size() == 1 && r.turn.tools[0].name == "Write" &&
                  r.turn.tools[0].parameters == R"({"type":"object"})" && r.turn.think,
              "client tools are described, a deferred one is not, adaptive thinking asks to think");
    }
    {
        const AnthropicRequest r = anthropic(R"j({"max_tokens":50,"messages":[
            {"role":"user","content":"read a.py"},
            {"role":"assistant","content":[{"type":"thinking","thinking":"need it","signature":""},
              {"type":"text","text":"Reading."},
              {"type":"tool_use","id":"t1","name":"Read","input":{"path":"a.py"}}]},
            {"role":"user","content":[{"type":"tool_result","tool_use_id":"t1","content":[{"type":"text","text":"print(1)"}]},
              {"type":"text","text":"and now?"}]}],
            "tool_choice":{"type":"any"},"thinking":{"type":"disabled"}})j",
                                             &ok, &err, true);
        check(ok && r.turn.messages.size() == 4, "an agent's history parses: " + err);
        const ChatMessage & a = r.turn.messages[1];
        check(a.role == "assistant" && a.reasoning == "need it" && a.content == "Reading." &&
                  a.tool_calls.size() == 1 && a.tool_calls[0].id == "t1" &&
                  a.tool_calls[0].arguments == R"({"path":"a.py"})",
              "an assistant turn keeps its thinking, text and call");
        check(r.turn.messages[2].role == "tool" && r.turn.messages[2].tool_call_id == "t1" &&
                  r.turn.messages[2].name == "Read" && r.turn.messages[2].content == "print(1)" &&
                  r.turn.messages[3].role == "user" && r.turn.messages[3].content == "and now?",
              "a tool result is a tool message, named after its call, before the user's text");
        check(r.turn.tool_choice == ToolChoice::Required && !r.turn.think && r.turn.n_predict == 50 && !r.stream,
              "any is required, thinking can be turned off, max_tokens is the budget");
        check(!r.turn.parallel_tool_calls.has_value(), "parallel calls are left to the template");
        check(anthropic(R"j({"max_tokens":5,"messages":[{"role":"user","content":"hi"}],
                  "tool_choice":{"type":"auto","disable_parallel_tool_use":true}})j",
                        &ok)
                          .turn.parallel_tool_calls == false &&
                  ok,
              "disable_parallel_tool_use takes them away");
    }
    {
        const AnthropicRequest r = anthropic(R"j({"messages":[{"role":"user","content":[
            {"type":"tool_result","tool_use_id":"t9","content":[{"type":"tool_reference","tool_name":"WebFetch"}]}]}]})j",
                                             &ok, &err);
        check(ok && r.turn.messages.size() == 1 && r.turn.messages[0].content == "Tool loaded: WebFetch" &&
                  r.turn.n_predict == 100,
              "a tool search result reads as text, and no max_tokens is the configured budget");
    }
    {
        const AnthropicRequest r = anthropic(
            R"j({"messages":[{"role":"user","content":[{"type":"image","source":{"type":"base64","media_type":"image/png","data":"iVBORw0KGgoAAAANSUhEUgAAAAEAAAABCAYAAAAfFcSJAAAADUlEQVR42mNkYPhfDwAChwGA60e6kgAAAABJRU5ErkJggg=="}},{"type":"text","text":"Describe it"}]}]})j",
            &ok, &err);
        check(ok && r.turn.messages.size() == 1 && r.turn.messages[0].images.size() == 1 &&
                  r.turn.messages[0].images[0].mime == "image/png" &&
                  r.turn.messages[0].content == std::string(image_marker()) + "\n\nDescribe it",
              "an image block becomes the message's image, its marker where the block was");
        anthropic(
            R"j({"messages":[{"role":"user","content":[{"type":"image","source":{"type":"url","url":"https://x/y.png"}}]}]})j",
            &ok, &err);
        check(!ok && err.find("fetches no URLs") != std::string::npos, "an image URL source is refused, not dropped");
        anthropic(R"j({"messages":[{"role":"user","content":[{"type":"image","source":{}}]}]})j", &ok, &err);
        check(!ok && err.find("base64") != std::string::npos, "an image block without a source is refused");
        const std::string block =
            R"j({"type":"image","source":{"type":"base64","media_type":"image/png","data":"iVBORw0KGgoAAAANSUhEUgAAAAEAAAABCAYAAAAfFcSJAAAADUlEQVR42mNkYPhfDwAChwGA60e6kgAAAABJRU5ErkJggg=="}})j";
        std::string many;
        for (size_t i = 0; i <= k_max_images_per_message; ++i)
            many += (i ? "," : "") + block;
        anthropic(R"j({"messages":[{"role":"user","content":[)j" + many + "]}]}", &ok, &err);
        check(!ok && err.find("at most " + std::to_string(k_max_images_per_message)) != std::string::npos,
              "one image block over the per-message limit is refused, naming the limit");
        anthropic(R"j({"messages":[{"role":"user","content":"hi"},{"role":"assistant","content":[)j" + block +
                      R"j(]},{"role":"user","content":"and"}]})j",
                  &ok, &err);
        check(!ok && err.find("user message") != std::string::npos,
              "an image block on an assistant message is refused: only a user message carries one");
        anthropic(R"j({"messages":[{"role":"user","content":[{"type":"document","source":{}}]}]})j", &ok, &err);
        check(!ok && err.find("document") != std::string::npos, "a document block is refused, not dropped");
    }
    anthropic(
        R"j({"messages":[{"role":"user","content":"q"}],"tools":[{"type":"web_search_20250305","name":"web_search"}]})j",
        &ok, &err);
    check(!ok && err.find("server tool") != std::string::npos, "a server tool is refused");
    anthropic(R"j({"messages":[{"role":"user","content":"q"},{"role":"assistant","content":"The answer is"}]})j", &ok,
              &err);
    check(!ok && err.find("prefilled") != std::string::npos, "a prefilled answer is refused");
    anthropic(R"j({"messages":[{"role":7,"content":"q"}]})j", &ok, &err);
    check(!ok, "a role that is not a string is refused, not thrown");
    anthropic(R"j({"messages":[{"role":"user","content":"q"}],"max_tokens":-1})j", &ok, &err);
    check(!ok && err.find("max_tokens") != std::string::npos, "a negative budget is refused");
    {
        const AnthropicRequest r = anthropic(R"j({"messages":[{"role":"user","content":"q"}],
            "output_config":{"format":{"type":"json_schema","schema":{"type":"object"}}}})j",
                                             &ok);
        check(ok && r.turn.json_schema == R"({"type":"object"})", "output_config.format constrains the answer");
    }

    const json full = anthropic_error_json(400, "the prompt does not fit", "context_full");
    check(full["type"] == "error" && full["error"]["type"] == "invalid_request_error" &&
              full["error"]["message"].get<std::string>().rfind("prompt is too long", 0) == 0,
          "a full context is the protocol's prompt-is-too-long, which a client compacts on");
    check(anthropic_error_json(503, "no model", "no_model")["error"]["type"] == "overloaded_error" &&
              anthropic_error_json(401, "key", "")["error"]["type"] == "authentication_error" &&
              anthropic_error_json(500, "x", "failed")["error"]["type"] == "api_error",
          "the error type follows the status");
    check(anthropic_stop_reason("stop") == "end_turn" && anthropic_stop_reason("length") == "max_tokens" &&
              anthropic_stop_reason("tool_calls") == "tool_use",
          "stop reasons in the protocol's words");

    RunResult r;
    r.ok = true;
    r.reasoning_text = "think";
    r.generated_text = "Writing.";
    r.tool_calls = {{"", "Write", R"({"path":"h.txt"})"}};
    r.summary.n_generated = 12;
    r.summary.n_prompt = 30;
    r.summary.n_past = 512;
    ensure_tool_call_ids(r.tool_calls, "msg_4");
    const ChatResponseMeta meta{"msg_4", 5, "m.gguf"};
    const json m = message_json(meta, r, "tool_calls");
    check(m["type"] == "message" && m["content"].size() == 3 && m["content"][0]["type"] == "thinking" &&
              m["content"][1]["text"] == "Writing." && m["content"][2]["type"] == "tool_use" &&
              m["content"][2]["input"]["path"] == "h.txt" && m["stop_reason"] == "tool_use",
          "a message is thinking, text, then the calls with their input as an object");
    check(m["usage"]["input_tokens"] == 30 && m["usage"]["cache_read_input_tokens"] == 470 &&
              m["usage"]["output_tokens"] == 12,
          "usage splits the prompt into what was prefilled and what the KV held");

    AnthropicStream s(meta);
    std::string wire = s.start();
    wire += s.on_token("", "thi");
    wire += s.on_token("", "think");
    wire += s.on_token("Writ", "think");
    wire += AnthropicStream::ping();
    wire += s.finish(r, "tool_calls");
    const auto f = sse_frames(wire);
    check(names_of(f) == "message_start content_block_start content_block_delta content_block_delta "
                         "content_block_delta content_block_stop content_block_start content_block_delta ping "
                         "content_block_delta content_block_stop content_block_start content_block_delta "
                         "content_block_stop message_delta message_stop",
          "the stream: message_start, a thinking block (signed), a text block, a tool_use block, the stop");
    check(f[1].second["content_block"]["type"] == "thinking" && f[3].second["delta"]["thinking"] == "nk" &&
              f[4].second["delta"]["type"] == "signature_delta" && f[6].second["index"] == 1 &&
              f[9].second["delta"]["text"] == "ing." && f[11].second["index"] == 2 &&
              f[11].second["content_block"]["id"] == "call_msg_4_0" &&
              json::parse(f[12].second["delta"]["partial_json"].get<std::string>())["path"] == "h.txt",
          "blocks are indexed in order, and the call's input arrives as JSON");
    check(f[14].second["delta"]["stop_reason"] == "tool_use" && f[14].second["usage"]["output_tokens"] == 12,
          "message_delta carries the stop reason and the usage");
    const auto e = sse_frames(AnthropicStream::error(400, "too long", "context_full"));
    check(e.size() == 1 && e[0].first == "error" && e[0].second["error"]["type"] == "invalid_request_error",
          "a failed turn ends the stream with an error event");
}

static ResponsesRequest
responses(const std::string & body, bool * ok = nullptr, std::string * err = nullptr, bool think = false) {
    ResponsesRequest r;
    std::string e;
    RunConfig cfg;
    cfg.n_predict = 100;
    cfg.think = think;
    const bool good = parse_responses_request(json::parse(body), cfg, r, e);
    if (ok) *ok = good;
    if (err) *err = e;
    return r;
}

static void responses_tests() {
    bool ok = false;
    std::string err;
    {
        const ResponsesRequest r = responses(R"j({"input":"hi","reasoning":{"effort":"xhigh"}})j", &ok, &err);
        check(ok && r.turn.think && r.turn.reasoning_effort == "xhigh",
              "reasoning.effort is forwarded verbatim and turns thinking on: " + err);
        const ResponsesRequest off = responses(R"j({"input":"hi","reasoning":{"effort":"none"}})j", &ok, &err, true);
        check(ok && !off.turn.think && off.turn.reasoning_effort == "none", "reasoning.effort none turns thinking off");
    }
    {
        // What Codex sends: developer messages first, built-in tools beside the functions, store off.
        const ResponsesRequest r = responses(R"j({"model":"m","stream":true,"store":false,"instructions":"Be precise.",
            "input":[{"type":"message","role":"developer","content":[{"type":"input_text","text":"perms"}]},
                     {"type":"message","role":"user","content":[{"type":"input_text","text":"env"}]},
                     {"type":"message","role":"user","content":[{"type":"input_text","text":"make hello.txt"}]}],
            "tools":[{"type":"function","name":"exec_command","description":"Run","strict":false,
                      "parameters":{"type":"object","properties":{"cmd":{"type":"string"}}}},
                     {"type":"web_search","external_web_access":false},
                     {"type":"namespace","name":"agents","tools":[]}],
            "tool_choice":"auto","parallel_tool_calls":true,"reasoning":{"summary":"auto"},
            "include":["reasoning.encrypted_content"],"prompt_cache_key":"k","max_output_tokens":64})j",
                                             &ok, &err, true);
        check(ok && r.stream && r.turn.n_predict == 64 && r.turn.think, "a Codex request parses: " + err);
        check(r.turn.messages.size() == 3 && r.turn.messages[0].role == "system" &&
                  r.turn.messages[0].content == "Be precise.\n\nperms" &&
                  r.turn.messages[2].content == "make hello.txt",
              "instructions and the leading developer messages are one system message");
        check(r.turn.tools.size() == 1 && r.turn.tools[0].name == "exec_command" &&
                  r.turn.tool_choice == ToolChoice::Auto,
              "function tools are described, built-in ones dropped");
        check(r.turn.parallel_tool_calls == true, "parallel_tool_calls is read, as on the chat endpoint");
    }
    {
        const ResponsesRequest r = responses(R"j({"input":[
            {"role":"user","content":"make it"},
            {"type":"reasoning","id":"rs_1","summary":[],"content":[{"type":"reasoning_text","text":"shell"}]},
            {"type":"message","role":"assistant","content":[{"type":"output_text","text":"Running."}]},
            {"type":"function_call","call_id":"c1","name":"exec_command","arguments":"{\"cmd\":\"ls\"}"},
            {"type":"function_call_output","call_id":"c1","output":"a.txt"},
            {"type":"message","role":"developer","content":"late note"}],
            "reasoning":{"effort":"none"},"tool_choice":{"type":"function","name":"exec_command"}})j",
                                             &ok, &err, true);
        check(ok && r.turn.messages.size() == 4, "a Codex history parses: " + err);
        const ChatMessage & a = r.turn.messages[1];
        check(a.role == "assistant" && a.reasoning == "shell" && a.content == "Running." && a.tool_calls.size() == 1 &&
                  a.tool_calls[0].id == "c1" && a.tool_calls[0].arguments == R"({"cmd":"ls"})",
              "a turn's reasoning, text and call are one assistant message");
        check(r.turn.messages[2].role == "tool" && r.turn.messages[2].name == "exec_command" &&
                  r.turn.messages[2].content == "a.txt" && r.turn.messages[3].role == "user" &&
                  r.turn.messages[3].content == "late note",
              "a call's output is a tool message; a later developer message a user one");
        check(!r.turn.think && r.turn.tool_choice == ToolChoice::Required && r.turn.n_predict == 100,
              "effort none turns thinking off; a named function is required");
    }
    check(responses(R"j({"input":"hi"})j", &ok).turn.messages.size() == 1 && ok, "a string input is one user message");
    responses(R"j({"input":"hi","previous_response_id":"resp_1"})j", &ok, &err);
    check(!ok && err.find("previous_response_id") != std::string::npos, "previous_response_id is refused clearly");
    responses(R"j({"input":[{"type":"item_reference","id":"x"}]})j", &ok, &err);
    check(!ok && err.find("stores none") != std::string::npos, "a stored item reference is refused");
    {
        const ResponsesRequest r = responses(
            R"j({"input":[{"role":"user","content":[{"type":"input_text","text":"Look"},{"type":"input_image","image_url":"data:image/png;base64,iVBORw0KGgoAAAANSUhEUgAAAAEAAAABCAYAAAAfFcSJAAAADUlEQVR42mNkYPhfDwAChwGA60e6kgAAAABJRU5ErkJggg=="}]}]})j",
            &ok, &err);
        check(ok && r.turn.messages.size() == 1 && r.turn.messages[0].images.size() == 1 &&
                  r.turn.messages[0].content == std::string("Look\n") + image_marker(),
              "an input_image part becomes the message's image, its marker after the text");
        {
            const std::string part = R"j({"type":"input_image","image_url":)j" + std::string(PNG_DATA_URL) + "}";
            std::string many;
            for (size_t i = 0; i <= k_max_images_per_message; ++i)
                many += (i ? "," : "") + part;
            responses(R"j({"input":[{"role":"user","content":[)j" + many + "]}]}", &ok, &err);
            check(!ok && err.find("at most " + std::to_string(k_max_images_per_message)) != std::string::npos,
                  "one input_image over the per-message limit is refused, naming the limit");
            responses(R"j({"input":[{"role":"system","content":[)j" + part + R"j(]},{"role":"user","content":"hi"}]})j",
                      &ok, &err);
            check(!ok && err.find("user message") != std::string::npos,
                  "an input_image on a system message is refused: only a user message carries one");
        }
        responses(R"j({"input":[{"role":"user","content":[{"type":"input_image","file_id":"f1"}]}]})j", &ok, &err);
        check(!ok && err.find("stored file") != std::string::npos, "an input_image by file id is refused");
        responses(R"j({"input":[{"role":"user","content":[{"type":"input_image","image_url":"https://x/y.png"}]}]})j",
                  &ok, &err);
        check(!ok && err.find("fetches no URLs") != std::string::npos, "an image URL to fetch is refused, not dropped");
        responses(R"j({"input":[{"role":"user","content":[{"type":"input_file","file_id":"f1"}]}]})j", &ok, &err);
        check(!ok && err.find("input_file") != std::string::npos, "a file part is refused, not dropped");
    }
    responses(R"j({"input":"hi","background":true})j", &ok, &err);
    check(!ok, "a background response is refused");
    responses(R"j({"input":[{"role":"user","content":"q"},{"role":"assistant","content":"a"}]})j", &ok, &err);
    check(!ok, "an input that ends on the assistant is refused");
    responses(R"j({"input":7})j", &ok, &err);
    check(!ok, "an input that is neither text nor items is refused");
    check(responses(R"j({"input":"q","text":{"format":{"type":"json_schema","name":"x","schema":{"type":"object"}}}})j",
                    &ok)
                      .turn.json_schema == R"({"type":"object"})" &&
              ok,
          "text.format constrains the answer");

    const json full = responses_error_json(400, "too long", "context_full");
    check(full["error"]["code"] == "context_length_exceeded" && full["error"]["type"] == "invalid_request_error",
          "a full context has the code a client knows");

    RunResult r;
    r.ok = true;
    r.reasoning_text = "plan";
    r.generated_text = "Done.";
    r.tool_calls = {{"", "exec_command", R"({"cmd":"ls"})"}};
    r.summary.n_generated = 12;
    r.summary.n_prompt = 30;
    r.summary.n_past = 512;
    ensure_tool_call_ids(r.tool_calls, "resp_3");
    const ChatResponseMeta meta{"resp_3", 5, "m.gguf"};
    const json o = response_json(meta, r, "tool_calls");
    check(o["object"] == "response" && o["status"] == "completed" && o["output"].size() == 3 &&
              o["output"][0]["type"] == "reasoning" && o["output"][1]["content"][0]["text"] == "Done." &&
              o["output"][2]["call_id"] == "call_resp_3_0" && o["usage"]["input_tokens"] == 500 &&
              o["usage"]["input_tokens_details"]["cached_tokens"] == 470,
          "a response lists reasoning, message and call items, with the usage");
    check(response_json(meta, r, "length")["status"] == "incomplete" &&
              response_json(meta, r, "length")["incomplete_details"]["reason"] == "max_output_tokens",
          "a turn that ran out of budget is incomplete");

    ResponsesStream s(meta);
    std::string wire = s.start();
    wire += s.on_token("", "pl");
    wire += s.on_token("Do", "plan");
    wire += s.finish(r, "tool_calls");
    const auto f = sse_frames(wire);
    check(names_of(f) == "response.created response.in_progress response.output_item.added "
                         "response.reasoning_text.delta response.reasoning_text.delta response.reasoning_text.done "
                         "response.output_item.done response.output_item.added response.content_part.added "
                         "response.output_text.delta response.output_text.delta response.output_text.done "
                         "response.content_part.done response.output_item.done response.output_item.added "
                         "response.function_call_arguments.delta response.function_call_arguments.done "
                         "response.output_item.done response.completed",
          "the stream: created, a reasoning item, a message item, a function_call item, completed");
    bool ordered = true;
    for (size_t i = 0; i < f.size(); ++i)
        ordered = ordered && f[i].second["sequence_number"] == (int) i && f[i].second["type"] == f[i].first;
    check(ordered, "every event names its type and is numbered in order");
    const json & done = f.back().second["response"];
    check(done["output"].size() == 3 && done["output"][1]["content"][0]["text"] == "Done." &&
              done["output"][2]["arguments"] == R"({"cmd":"ls"})" && done["usage"]["output_tokens"] == 12 &&
              f[13].second["output_index"] == 1 && f[17].second["item"]["call_id"] == "call_resp_3_0",
          "response.completed lists the items the stream closed, and the usage");
    ResponsesStream failed(meta);
    failed.start();
    const auto e = sse_frames(failed.error(400, "too long", "context_full"));
    check(e.size() == 1 && e[0].first == "response.failed" &&
              e[0].second["response"]["error"]["code"] == "context_length_exceeded",
          "a failed turn ends the stream with response.failed");
}

static void queue_tests() {
    using Admit = TurnQueue::Admit;
    const auto fast = std::chrono::milliseconds(5);
    {
        TurnQueue q(1);
        check(q.enter() == Admit::Granted, "an empty line is entered at once");
        std::vector<int> order;
        std::mutex om;
        std::thread second([&] {
            if (q.enter(nullptr, fast) == Admit::Granted) {
                std::lock_guard<std::mutex> g(om);
                order.push_back(2);
            }
            q.leave();
        });
        while (q.waiting() < 1)
            std::this_thread::sleep_for(fast);
        check(q.enter(nullptr, fast) == Admit::Full, "a full line turns the next caller away");
        {
            std::lock_guard<std::mutex> g(om);
            order.push_back(1);
        }
        q.leave();
        second.join();
        check(order == std::vector<int>({1, 2}), "the waiting caller runs after the running one");
        check(q.enter() == Admit::Granted, "the line is free again afterwards");
        q.leave();
    }
    {
        // Three callers behind the running one; the middle one gives up. The others still run, in
        // the order they arrived.
        TurnQueue q(8);
        q.enter();
        std::vector<int> order;
        std::mutex om;
        std::atomic<bool> give_up{false};
        std::vector<std::thread> ts;
        std::atomic<int> abandoned{0};
        for (int i = 0; i < 3; ++i) {
            ts.emplace_back([&, i] {
                const Admit a = q.enter([&, i] { return !(i == 1 && give_up); }, fast);
                if (a == Admit::Abandoned) {
                    ++abandoned;
                    return;
                }
                {
                    std::lock_guard<std::mutex> g(om);
                    order.push_back(i);
                }
                q.leave();
            });
            while (q.waiting() < (size_t) i + 1)
                std::this_thread::sleep_for(fast);
        }
        give_up = true;
        while (abandoned == 0)
            std::this_thread::sleep_for(fast);
        check(q.waiting() == 2, "a caller that gives up leaves the line");
        q.leave();
        for (std::thread & t : ts)
            t.join();
        check(order == std::vector<int>({0, 2}), "the line moves past the place that was given up");
        check(q.enter() == Admit::Granted, "and is free once everyone has run");
        q.leave();
    }
}

static void settings_tests() {
    RunConfig defaults;
    defaults.n_threads = 4;
    defaults.moe.enabled = true;
    const std::filesystem::path path = std::filesystem::temp_directory_path() / "bmoe_server_test_settings.json";
    std::error_code ec;
    std::filesystem::remove(path, ec);

    SettingsStore s(defaults, path.u8string());
    check(s.load().empty(), "no settings file is a clean start");
    check(s.config().n_threads == 4, "defaults apply");

    s.apply_plan({{"threads", "6"}, {"io-threads", "2"}}, json::array(), "");
    check(s.config().n_threads == 6 && s.config().moe.io_threads == 2, "plan layer overrides defaults");
    check(s.operator_keys().empty(), "a plan is not an operator choice");

    s.set_launch_values({{"threads", "8"}});
    check(s.config().n_threads == 8, "launch flags override the plan");
    check(s.launch_keys() == std::vector<std::string>{"threads"}, "launch keys: the launch layer's");

    json rejected = s.apply(json{{"threads", 12}, {"top-k", "abc"}, {"nope", 1}}, {});
    check(s.config().n_threads == 12, "a value set while running overrides the launch flag");
    check(rejected.contains("top-k") && rejected.contains("nope") && !rejected.contains("threads"),
          "unparseable values and unknown keys are rejected, the rest applied");
    const auto keys = s.operator_keys();
    check(keys.size() == 1 && keys[0] == "threads", "operator keys: launch and user");
    check(s.launch_keys().empty(), "launch keys: a value the person sets is theirs, no longer the launch's");

    s.apply(json::object(), {"threads"});
    check(s.config().n_threads == 6, "reset removes the key from every operator layer: the plan shows through");

    s.apply(json{{"cache-mb", "auto"}, {"temp", 0.7}, {"overlap", true}}, {});
    SettingsStore again(defaults, path.u8string());
    check(again.load().empty(), "saved settings reload without warnings");
    const RunConfig c = again.config();
    check(c.moe.cache_auto && c.sampling.temp == 0.7f && c.moe.overlap, "user layer persists with its types");
    check(again.auto_plan(true) && !again.auto_plan(false), "auto_plan follows the fallback until it is set");
    again.set_auto_plan(false);
    SettingsStore third(defaults, path.u8string());
    third.load();
    check(!third.auto_plan(true), "auto_plan, once turned off, stays off across a restart");
    third.set_launch_auto_plan(true);
    check(third.auto_plan(false), "--auto at launch holds for this run over the saved choice");
    SettingsStore fresh(defaults, path.u8string());
    fresh.load();
    check(!fresh.auto_plan(true), "and is never saved");
    third.set_auto_plan(false);
    check(!third.auto_plan(true), "a person's choice replaces what the server was launched with");

    // A value saved by an earlier run is under the flags of this one: -m / -c at start win.
    third.set_launch_values({{"temp", "0.2"}});
    check(third.config().sampling.temp == 0.2f, "a launch flag overrides the saved value of its key");
    check(third.planning_config().sampling.temp == 0.2f, "and the planning config sees the launch flag too");

    // An API client that says nothing about thinking gets it on, unless the person set it (#448).
    check(!third.config().think && third.api_config().think, "unset: off for the apps, on for an API client");
    third.set_launch_values({{"think", "false"}});
    check(!third.api_config().think, "a --no-think launch holds for the API too");
    third.set_launch_values({});
    third.apply(json{{"think", false}}, {});
    check(!third.api_config().think, "and so does a saved off");

    // A saved model whose file is gone names nothing to load or to plan for: forgotten, and the
    // forgetting persists. One that is there, or one the server was launched with, stays.
    const auto present = [](const std::string &) { return true; };
    const auto gone = [](const std::string &) { return false; };
    third.apply(json{{"model", "/models/a.gguf"}}, {});
    check(!third.forget_missing_model(present) && third.config().model_path == "/models/a.gguf",
          "a saved model whose file is there stays selected");
    check(third.forget_missing_model(gone) && third.config().model_path.empty(),
          "a saved model whose file is gone is forgotten");
    check(!third.forget_missing_model(gone), "and there is nothing left to forget");
    SettingsStore fourth(defaults, path.u8string());
    fourth.load();
    check(fourth.config().model_path.empty(), "the forgetting persists across a restart");
    fourth.set_launch_values({{"model", "/models/b.gguf"}});
    check(!fourth.forget_missing_model(gone) && fourth.config().model_path == "/models/b.gguf",
          "a model the server was launched with is the operator's word: never forgotten here");
    fourth.set_launch_values({});
    fourth.apply(json{{"threads", 3}}, {});
    check(!fourth.forget_missing_model(gone) && fourth.config().n_threads == 3,
          "with no saved model nothing else is touched");

    std::filesystem::remove(path, ec);
}

static void planning_config_tests() {
    const std::string path = (std::filesystem::temp_directory_path() / "bmoe_server_test_plan.json").string();
    std::filesystem::remove(path);
    RunConfig defaults;
    defaults.moe.enabled = true;
    SettingsStore store(defaults, path);
    store.apply(json{{"threads", 6}}, {});
    store.apply_plan({{"cache-mb", "1333"}, {"force-cache", "true"}}, json::array(), "");
    check(store.config().moe.cache_mb == 1333 && store.config().moe.force_cache && store.config().n_threads == 6,
          "the plan layer is in the config");
    const RunConfig base = store.planning_config();
    check(base.moe.cache_mb == defaults.moe.cache_mb && !base.moe.force_cache && base.n_threads == 6,
          "the planning config leaves the plan layer out and keeps the person's values");
    // What a second plan would do: its values are what differ from the planning config, so a
    // choice it repeats is still a value, and replacing the layer keeps it.
    std::map<std::string, std::string> second;
    RunConfig planned = base;
    planned.moe.cache_mb = 1233;
    planned.moe.force_cache = true;
    for (const ParamDesc & d : params())
        if (d.get(planned) != d.get(base)) second[d.key] = d.get(planned);
    check(second.count("force-cache") == 1 && second.count("cache-mb") == 1, "a repeated choice is still a value");
    store.apply_plan(second, json::array(), "");
    // (validate() wants a model path too; the cache rule is the one this guards.)
    check(store.config().moe.cache_mb == 1233 && store.config().moe.force_cache &&
              validate(store.config()).error.find("pathological") == std::string::npos,
          "the second plan applies whole, and the cache rule is satisfied");
    std::filesystem::remove(path);
}

// #718: a plan's values are placement for the model it was made for, so the layer is in force only
// while the settings name that model, and a plan that could not be made leaves none behind.
static void plan_layer_model_tests() {
    const std::string path = (std::filesystem::temp_directory_path() / "bmoe_server_test_plan_model.json").string();
    std::filesystem::remove(path);
    RunConfig defaults;
    defaults.moe.enabled = true;
    SettingsStore store(defaults, path);
    store.apply(json{{"model", "/models/a.gguf"}}, {});
    store.apply_plan({{"cache-mb", "1333"}, {"threads", "6"}}, json::array({"a's decisions"}), "/models/a.gguf");
    check(store.config().moe.cache_mb == 1333 && store.config().n_threads == 6 && !store.plan_decisions().is_null(),
          "the plan is in force for the model it was made for");
    store.apply(json{{"model", "/models/b.gguf"}}, {});
    const RunConfig other = store.config();
    check(other.model_path == "/models/b.gguf" && other.moe.cache_mb == defaults.moe.cache_mb &&
              other.n_threads == defaults.n_threads && store.plan_decisions().is_null(),
          "another model opens with none of that plan's values or decisions");
    store.apply(json{{"model", "/models/a.gguf"}}, {});
    check(store.config().moe.cache_mb == 1333, "back on the plan's model, its plan is in force again");
    store.set_launch_values({{"model", "/models/b.gguf"}});
    check(store.config().moe.cache_mb == defaults.moe.cache_mb, "a launch flag naming another model leaves it out");
    store.set_launch_values({});
    store.clear_plan();
    check(store.config().moe.cache_mb == defaults.moe.cache_mb && store.plan_decisions().is_null(),
          "a cleared plan leaves no layer behind");
    std::filesystem::remove(path);
}

// #975: settings and auto_plan persist per model (keyed by content fingerprint, fallback to path),
// migrate cleanly from v1, isolate model switches and restores, and redact paths in value_text().
static void per_model_settings_tests() {
    namespace fs = std::filesystem;
    std::error_code ec;
    const fs::path root = fs::temp_directory_path() / "bmoe_per_model_settings_test";
    fs::remove_all(root, ec);
    fs::create_directories(root, ec);
    const fs::path file_a = root / "model-q4.gguf";
    const fs::path file_a_moved = root / "renamed-q4.gguf";
    const fs::path file_b = root / "model-q2.gguf";
    const fs::path settings_path = root / "settings.json";
    {
        std::ofstream(file_a, std::ios::binary) << std::string(4096, 'A');
        std::ofstream(file_a_moved, std::ios::binary) << std::string(4096, 'A');
        std::ofstream(file_b, std::ios::binary) << std::string(4096, 'B');
    }

    RunConfig defaults;
    defaults.moe.enabled = true;
    {
        SettingsStore s(defaults, settings_path.u8string());
        const std::string key_a = s.model_key(file_a.u8string());
        const std::string key_a_moved = s.model_key(file_a_moved.u8string());
        const std::string key_b = s.model_key(file_b.u8string());
        check(key_a.rfind("fp:", 0) == 0 && key_a == key_a_moved,
              "per-model: copied/renamed file resolves to the same fingerprint key");
        check(key_b.rfind("fp:", 0) == 0 && key_a != key_b,
              "per-model: different contents/quants get distinct fingerprint keys");

        // Setting model + params in one apply() writes to the new model's profile.
        s.apply(json{{"model", file_a.u8string()}, {"ctx-size", 8192}, {"temp", 0.3}}, {});
        s.set_auto_plan(false);
        check(s.config().n_ctx == 8192 && std::abs(s.config().sampling.temp - 0.3f) < 1e-6f && !s.auto_plan(true),
              "per-model: model A stores its settings and auto_plan override");

        // Switch to model B: clean defaults, empty operator keys, inherits fallback auto_plan.
        s.apply(json{{"model", file_b.u8string()}}, {});
        check(s.config().n_ctx == defaults.n_ctx && s.config().sampling.temp == defaults.sampling.temp &&
                  s.operator_keys().empty() && s.auto_plan(true),
              "per-model: switching to model B does not inherit model A's pins or auto_plan");
        s.apply(json{{"ctx-size", 4096}, {"temp", 0.9}}, {});
        s.set_auto_plan(true);

        // Reset on B does not affect A.
        s.apply(json::object(), {"ctx-size"});
        check(s.config().n_ctx == defaults.n_ctx, "per-model: reset clears key on active model B");
        s.apply(json{{"model", file_a.u8string()}}, {});
        check(s.config().n_ctx == 8192 && !s.auto_plan(true), "per-model: model A kept its profile intact");

        // Moved/renamed copy of model A loads the same profile.
        s.apply(json{{"model", file_a_moved.u8string()}}, {});
        check(s.config().n_ctx == 8192 && std::abs(s.config().sampling.temp - 0.3f) < 1e-6f && !s.auto_plan(true),
              "per-model: moved/renamed model A keeps its saved profile");

        // Launch flags still outrank the active model's profile.
        s.set_launch_values({{"ctx-size", "16384"}});
        check(s.config().n_ctx == 16384, "per-model: launch flag outranks model profile");
        s.set_launch_values({});

        // restore_model replaces only the target model's settings and auto_plan.
        const auto all_settable = [](const std::string &) { return true; };
        check(s.restore_model(file_a.u8string(), json{{"temp", 0.1}}, all_settable, true).empty(),
              "per-model: restore_model accepts valid values");
        check(s.config().n_ctx == defaults.n_ctx && std::abs(s.config().sampling.temp - 0.1f) < 1e-6f &&
                  s.auto_plan(false),
              "per-model: restore_model resets omitted keys and restores auto_plan on model A");
        s.apply(json{{"model", file_b.u8string()}}, {});
        check(std::abs(s.config().sampling.temp - 0.9f) < 1e-6f && s.auto_plan(false),
              "per-model: restore_model on A leaves model B's profile untouched");

        // Launch --no-auto/--auto outranks restore_model and leaves the profile's saved auto_plan intact.
        s.set_launch_auto_plan(false);
        check(s.restore_model(file_a.u8string(), json{{"temp", 0.1}}, all_settable, false).empty() &&
                  !s.auto_plan(true),
              "per-model: launch auto_plan outranks restore_model");
        {
            SettingsStore check_a(defaults, settings_path.u8string());
            check_a.load();
            check_a.apply(json{{"model", file_a.u8string()}}, {});
            check(check_a.auto_plan(false),
                  "per-model: restore_model does not overwrite saved auto_plan while launch auto_plan is pinned");
        }
        // Restore selection to B before persistence check below.
        s.apply(json{{"model", file_b.u8string()}}, {});
    }

    // Persistence across restart (settings.json v2).
    {
        SettingsStore reloaded(defaults, settings_path.u8string());
        check(reloaded.load().empty(), "per-model: v2 settings reload without warnings");
        check(reloaded.config().model_path == file_b.u8string() &&
                  std::abs(reloaded.config().sampling.temp - 0.9f) < 1e-6f,
              "per-model: selected model and its profile persist across restart");
        reloaded.apply(json{{"model", file_a.u8string()}}, {});
        check(std::abs(reloaded.config().sampling.temp - 0.1f) < 1e-6f,
              "per-model: other model profile persists across restart");
    }

    // Legacy v1 migration.
    {
        const fs::path v1_path = root / "settings_v1.json";
        const json v1 = {{"version", 1},
                         {"auto_plan", false},
                         {"values", {{"model", file_a.u8string()}, {"ctx-size", 12288}, {"temp", 0.6}}}};
        std::ofstream(v1_path, std::ios::binary) << v1.dump();
        SettingsStore migrated(defaults, v1_path.u8string());
        check(migrated.load().empty(), "per-model: legacy v1 migrates without warnings");
        check(migrated.config().model_path == file_a.u8string() && migrated.config().n_ctx == 12288 &&
                  std::abs(migrated.config().sampling.temp - 0.6f) < 1e-6f && !migrated.auto_plan(true),
              "per-model: v1 values migrate into the saved model's profile");
        migrated.apply(json{{"model", file_b.u8string()}}, {});
        check(migrated.config().n_ctx == defaults.n_ctx && !migrated.auto_plan(true),
              "per-model: migrated model A values do not leak into model B, global auto_plan inherited");
    }

    // value_text redacts local directories on path/companion parameters.
    check(value_text(Decision{"mtp-head", "/secret/dir/head.gguf", Source::Derived, "", ""}) == "head.gguf" &&
              value_text(Decision{"mmproj", "/secret/dir/mmproj.gguf", Source::Derived, "", ""}) == "mmproj.gguf" &&
              value_text(Decision{"lora", "/secret/dir/adapter.gguf", Source::Derived, "", ""}) == "adapter.gguf",
          "value_text returns filename only for path and companion parameters");

    // RunLog persists cache_hit_pct from measured().
    {
        RunLog log;
        log.begin({{"model", "a.gguf"}, {"path", "/m/a.gguf"}});
        log.measured("/m/a.gguf", {{"s_per_token", 0.05}, {"tokens", 64}, {"cache_hit_pct", 82.5}},
                     RunLog::Keep::when_read);
        check(std::abs(log.list()[0].value("cache_hit_pct", -1.0) - 82.5) < 1e-9,
              "runs: cache_hit_pct is recorded from last turn");
    }

    fs::remove_all(root, ec);
}

static void json_tests() {
    std::string s;
    check(value_to_param_string(json(true), s) && s == "true", "bool to parameter string");
    check(value_to_param_string(json(4), s) && s == "4", "int to parameter string");
    check(value_to_param_string(json(4.0), s) && s == "4", "integral float is an int");
    check(value_to_param_string(json(0.95), s) && s == "0.95", "float keeps its value");
    check(value_to_param_string(json("auto"), s) && s == "auto", "string passes through");
    check(!value_to_param_string(json::array(), s), "an array is not a parameter value");

    const ParamDesc * cache = find_param("cache-mb");
    check(param_string_to_value(*cache, "auto") == json("auto") && param_string_to_value(*cache, "2000") == json(2000),
          "an accepts-auto int renders as auto or a number");
    check(param_string_to_value(*find_param("moe-stream"), "true") == json(true), "bool renders as a JSON bool");

    // What a write to the API must declare. The three types a form can send are the ones to refuse.
    check(is_json_content_type("application/json") && is_json_content_type("Application/JSON; charset=utf-8") &&
              is_json_content_type(" application/json ;charset=UTF-8"),
          "JSON is JSON in any case, with or without parameters");
    check(!is_json_content_type("") && !is_json_content_type("text/plain") &&
              !is_json_content_type("application/x-www-form-urlencoded") &&
              !is_json_content_type("multipart/form-data; boundary=x"),
          "what a form can send is not JSON, and neither is no type at all");
    check(!is_json_content_type("application/jsonp") && !is_json_content_type("text/plain; application/json") &&
              !is_json_content_type("application/json, text/plain"),
          "a type that only contains the word is not JSON");

    const std::string object = u8"{\"city\":\"北京\",\"emoji\":\"🙂𐍈\",\"accent\":\"é\"}";
    const std::string reasoning = u8"城市是北京，réponse 🙂。";
    const ChatResponseMeta meta{"chatcmpl-utf8", 5, "m.gguf"};
    for (const auto & field : {std::pair<const char *, std::string>{"content", object},
                               std::pair<const char *, std::string>{"reasoning_content", reasoning}}) {
        std::string sent, reconstructed;
        bool exact = true;
        for (size_t count = 1; count <= field.second.size(); ++count) {
            const std::string raw = field.second.substr(0, count);
            const std::string visible = raw.substr(0, complete_utf8_prefix_size(raw));
            const std::string delta = visible.substr(sent.size());
            try {
                const json chunk = chunk_json(meta, json{{field.first, delta}}, nullptr);
                // Strict serialization must also work: replacement must never be needed for a
                // completed code point, even when every byte arrived from a different token.
                const std::string strict = chunk.dump();
                const std::string replacing = chunk.dump(-1, ' ', false, json::error_handler_t::replace);
                exact = exact && strict == replacing;
                reconstructed += json::parse(replacing)["choices"][0]["delta"][field.first].get<std::string>();
            } catch (const std::exception &) {
                exact = false;
            }
            sent = visible;
        }
        check(exact && reconstructed == field.second,
              std::string("SSE ") + field.first + " reconstructs Chinese, emoji and accented text across byte tokens");
    }
    check(complete_utf8_prefix_size("") == 0 && complete_utf8_prefix_size("ASCII") == 5 &&
              complete_utf8_prefix_size(std::string("a\xE4\xB8", 3)) == 1 &&
              complete_utf8_prefix_size(std::string("a\xF0\x9F\x99", 4)) == 1,
          "incomplete final code points wait without hiding complete ASCII");
    check(complete_utf8_prefix_size(std::string("a\xC0\x80", 3)) == 1 &&
              complete_utf8_prefix_size(std::string("a\xED\xA0\x80", 4)) == 1 &&
              complete_utf8_prefix_size(std::string("a\xF4\x90\x80\x80", 5)) == 1 &&
              complete_utf8_prefix_size(std::string("a\xE4x", 3)) == 1 &&
              complete_utf8_prefix_size(std::string("a\xF4\x8F\xBF\xBF", 5)) == 5,
          "UTF-8 boundaries reject invalid, overlong, surrogate and out-of-range encodings");
}

static void llama_compat_tests() {
    RunSummary s;
    // A prompt of 80 tokens, 50 of them already in the context, and an answer of 30.
    s.n_prompt = 30;
    s.n_past = 110;
    s.n_generated = 30;
    s.prefill_seconds = 0.5;
    s.gen_seconds = 2.0;
    const json t = timings_json(s);
    check(t["cache_n"] == 50 && t["prompt_n"] == 30 && t["predicted_n"] == 30 && t["prompt_ms"] == 500.0 &&
              t["predicted_per_second"] == 15.0 && t["prompt_per_second"] == 60.0,
          "timings: the cached part of the prompt, and each phase's tokens, time and rate");
    RunSummary empty;
    check(timings_json(empty)["predicted_per_second"] == 0.0 && timings_json(empty)["prompt_per_token_ms"] == 0.0,
          "timings of a turn with nothing timed are zeros, not a division by zero");

    const json p = prompt_progress_json(PrefillProgress{100, 20, 40, 0.25});
    check(p["total"] == 100 && p["cache"] == 20 && p["processed"] == 40 && p["time_ms"] == 250.0,
          "prompt_progress is llama-server's object, time in milliseconds");

    ServeTotals tot;
    tot.add(s);
    tot.add(s);
    std::string m = metrics_text(tot, 1, 2);
    check(m.find("llamacpp:prompt_tokens_total 60\n") != std::string::npos &&
              m.find("llamacpp:prompt_tokens_cached_total 100\n") != std::string::npos &&
              m.find("llamacpp:tokens_predicted_total 60\n") != std::string::npos &&
              m.find("# TYPE llamacpp:requests_deferred gauge\nllamacpp:requests_deferred 2\n") != std::string::npos &&
              m.find("llamacpp:predicted_tokens_seconds 15\n") != std::string::npos,
          "metrics: counters sum the turns, gauges are the window's rates and the line's lengths");

    TokenizeRequest tr;
    std::string err;
    check(parse_tokenize_request(json{{"content", "hi"}}, tr, err) && tr.content == "hi" && !tr.add_special &&
              tr.parse_special && !tr.with_pieces,
          "tokenize: llama-server's defaults (no BOS, special text parsed, ids only)");
    check(!parse_tokenize_request(json{{"content", json::array({"a", 12})}}, tr, err) &&
              !parse_tokenize_request(json{{"content", "a"}, {"with_pieces", "yes"}}, tr, err),
          "tokenize: a mixed content array and a non-boolean flag are refused");
    std::vector<int32_t> ids;
    check(parse_detokenize_request(json{{"tokens", {1, 2, 3}}}, ids, err) && ids.size() == 3 &&
              !parse_detokenize_request(json{{"tokens", {1, -2}}}, ids, err) &&
              !parse_detokenize_request(json{{"tokens", "1 2"}}, ids, err),
          "detokenize: an array of non-negative ids, nothing else");
    check(token_piece_json("ab") == json("ab") && token_piece_json(std::string("\xE4", 1)) == json::array({0xE4}),
          "a piece that splits a code point goes out as its bytes");
    check(slots_json(4096, true, SlotProgress{})[0]["is_processing"] == true &&
              !slots_json(4096, true, SlotProgress{})[0].contains("n_prompt_tokens") &&
              props_json(PropsFacts{})["total_slots"] == 1,
          "one slot: the server answers one turn at a time, with no turn fields before its first");
    {
        SlotProgress p;
        p.id_task = 3;
        p.n_prompt = 54036;
        p.cached = 36;
        p.processed = 12500;
        const json in_prompt = slots_json(131072, true, p)[0];
        check(in_prompt["id_task"] == 3 && in_prompt["n_prompt_tokens"] == 54036 &&
                  in_prompt["n_prompt_tokens_processed"] == 12500 && in_prompt["n_prompt_tokens_cache"] == 36 &&
                  in_prompt["n_past"] == 12536 && in_prompt["next_token"][0]["n_decoded"] == 0 &&
                  in_prompt["next_token"][0]["n_remain"] == -1,
              "slot: a prompt going in reads its llama-server counters");
        p.processed = 54000;
        p.n_decoded = 10;
        p.n_predict = 256;
        const json answering = slots_json(131072, true, p)[0];
        check(answering["n_past"] == 54046 && answering["next_token"][0]["n_remain"] == 246 &&
                  answering["next_token"][0]["has_next_token"] == true,
              "slot: an answer under way counts its tokens and what is left of its budget");
    }
    PropsFacts penalized;
    penalized.presence_penalty = 1.5f;
    penalized.repeat_last_n = -1;
    const json pp = props_json(penalized)["default_generation_settings"]["params"];
    check(pp["presence_penalty"] == 1.5 && pp["frequency_penalty"] == 0.0 && pp["repeat_penalty"] == 1.0 &&
              pp["repeat_last_n"] == -1,
          "/props reports the session's penalties beside its sampling");
}

static void text_completion_tests() {
    RunConfig cfg;
    cfg.n_predict = 64;
    TextCompletionRequest r;
    std::string err;
    const auto parse = [&](const json & body, CompletionDialect d) {
        r = TextCompletionRequest{};
        err.clear();
        return parse_text_completion(body, d, cfg, r, err);
    };
    check(parse(json{{"prompt", "Once upon"}, {"n_predict", 8}, {"temperature", 0.5}, {"stop", {"\n"}}},
                CompletionDialect::Llama) &&
              r.turn.raw && r.turn.prompt == "Once upon" && r.turn.n_predict == 8 && r.turn.sampling &&
              r.turn.sampling->temp == 0.5f && r.turn.stop_text == std::vector<std::string>{"\n"} &&
              r.turn.messages.empty() && !r.turn.think && !r.stream,
          "completion: a raw prompt with its budget, sampling and stop text");
    check(parse(json{{"prompt", "x"}, {"n_predict", -1}}, CompletionDialect::Llama) && r.turn.n_predict == 64,
          "completion: n_predict -1 is the session's budget");
    check(parse(json{{"prompt", json::array({"x"})},
                     {"max_tokens", 5},
                     {"stream", true},
                     {"stream_options", {{"include_usage", true}}}},
                CompletionDialect::OpenAi) &&
              r.turn.prompt == "x" && r.turn.n_predict == 5 && r.stream && r.include_usage,
          "v1/completions: one prompt in an array, max_tokens, a stream with usage");
    check(parse(json{{"prompt", "x"}, {"max_tokens", 5}, {"logprobs", nullptr}, {"echo", false}},
                CompletionDialect::OpenAi),
          "v1/completions: a null logprobs and echo false are no request");
    check(!parse(json{{"prompt", json::array({"a", "b"})}}, CompletionDialect::OpenAi) &&
              err.find("one string") != std::string::npos,
          "v1/completions: several prompts are several choices, refused");
    check(!parse(json{{"prompt", json::array({1, 2, 3})}}, CompletionDialect::Llama) &&
              err.find("token ids") != std::string::npos,
          "completion: a prompt of token ids is refused");
    check(!parse(json{{"prompt", ""}}, CompletionDialect::Llama) && !parse(json::object(), CompletionDialect::Llama),
          "completion: no prompt, or an empty one, is refused");
    check(!parse(json{{"prompt", "x"}, {"grammar", "root ::= \"a\""}}, CompletionDialect::Llama) &&
              err.find("grammar") != std::string::npos,
          "completion: a grammar is refused, not ignored");
    check(!parse(json{{"prompt", "x"}, {"n_probs", 3}}, CompletionDialect::Llama) &&
              !parse(json{{"prompt", "x"}, {"logprobs", 2}}, CompletionDialect::OpenAi),
          "completion: logprobs are refused, not computed and dropped");
    check(!parse(json{{"prompt", "x"}, {"echo", true}}, CompletionDialect::OpenAi) &&
              !parse(json{{"prompt", "x"}, {"suffix", "y"}}, CompletionDialect::OpenAi) &&
              !parse(json{{"prompt", "x"}, {"n", 2}}, CompletionDialect::OpenAi),
          "v1/completions: echo, suffix and n > 1 are refused");

    RunResult res;
    res.ok = true;
    res.generated_text = "a tale\n";
    res.summary.n_prompt = 3;
    res.summary.n_generated = 4;
    res.summary.n_past = 7;
    res.summary.n_predict = 8;
    ChatResponseMeta meta{"cmpl-1", 1, "m"};
    const json l = text_completion_json(CompletionDialect::Llama, meta, res, "stop", "Once");
    check(l["content"] == "a tale\n" && l["stop"] == true && l["stop_type"] == "eos" && l["tokens_predicted"] == 4 &&
              l["tokens_evaluated"] == 3 && l["prompt"] == "Once" && l["has_new_line"] == true && l.contains("timings"),
          "completion: llama-server's answer");
    const json o = text_completion_json(CompletionDialect::OpenAi, meta, res, "length", "Once");
    check(o["object"] == "text_completion" && o["choices"][0]["text"] == "a tale\n" &&
              o["choices"][0]["finish_reason"] == "length" && o["usage"]["completion_tokens"] == 4,
          "v1/completions: OpenAI's answer");
    check(text_completion_chunk(CompletionDialect::Llama, meta, "a")["stop"] == false &&
              text_completion_chunk(CompletionDialect::OpenAi, meta, "a")["choices"][0]["text"] == "a",
          "completion: a streamed piece in each shape");
    const json last = text_completion_last_chunk(CompletionDialect::Llama, meta, res, "length", "Once", false);
    check(last["stop"] == true && last["content"] == "" && last["stop_type"] == "limit",
          "completion: the stream ends at stop:true with no text of its own");
    const json olast = text_completion_last_chunk(CompletionDialect::OpenAi, meta, res, "stop", "Once", true);
    check(olast["choices"][0]["finish_reason"] == "stop" && olast["usage"]["total_tokens"] == 7,
          "v1/completions: the last chunk names the finish and, asked, the usage");
}

static void request_sampling_tests() {
    const auto parse = [](const json & body, SamplingDialect d, ChatRequest & t, std::string & e) {
        t = ChatRequest{};
        return parse_request_sampling(body, d, t, e);
    };
    ChatRequest t;
    std::string err;
    check(parse(json::object(), SamplingDialect::Chat, t, err) && !t.sampling && t.stop_text.empty() &&
              t.grammar.empty() && !t.logprobs,
          "sampling: a request that names nothing samples as the session does");
    check(parse(json{{"temperature", 0.2}, {"top_p", 0.5}, {"top_k", 7}, {"min_p", 0.1}, {"seed", 9}},
                SamplingDialect::Chat, t, err) &&
              t.sampling && *t.sampling->temp == 0.2f && *t.sampling->top_p == 0.5f && *t.sampling->top_k == 7 &&
              *t.sampling->min_p == 0.1f && *t.sampling->seed == 9u,
          "sampling: OpenAI's and llama-server's fields, each read");
    check(parse(json{{"seed", -1}}, SamplingDialect::Chat, t, err) && *t.sampling->seed == SamplingConfig::seed_random,
          "sampling: seed -1 is a fresh seed, as in llama-server");
    // A penalty left out stays unset, so the session's penalty parameters fill it (#715).
    check(parse(json{{"presence_penalty", 1.5}, {"repeat_last_n", -1}}, SamplingDialect::Chat, t, err) &&
              *t.sampling->presence_penalty == 1.5f && *t.sampling->penalty_last_n == -1 &&
              !t.sampling->frequency_penalty && !t.sampling->repeat_penalty &&
              parse(json{{"repeat_penalty", 1.05}, {"frequency_penalty", -0.5}}, SamplingDialect::Chat, t, err) &&
              *t.sampling->repeat_penalty == 1.05f && *t.sampling->frequency_penalty == -0.5f &&
              !t.sampling->presence_penalty && !t.sampling->penalty_last_n &&
              parse(json{{"repeat_penalty", 0.001}}, SamplingDialect::Chat, t, err) &&
              !parse(json{{"repeat_penalty", 0.0005}}, SamplingDialect::Chat, t, err),
          "sampling: each penalty is read, and one left out keeps the session's");
    check(!parse(json{{"temperature", -0.1}}, SamplingDialect::Chat, t, err) &&
              !parse(json{{"top_p", 1.5}}, SamplingDialect::Chat, t, err) &&
              !parse(json{{"top_k", 2.5}}, SamplingDialect::Chat, t, err) &&
              !parse(json{{"presence_penalty", 3}}, SamplingDialect::Chat, t, err) &&
              !parse(json{{"temperature", "hot"}}, SamplingDialect::Chat, t, err),
          "sampling: a value out of its range or of the wrong type is refused, not clamped");
    check(parse(json{{"logit_bias", {{"15", -100}, {"7", false}}}}, SamplingDialect::Chat, t, err) &&
              t.sampling->logit_bias.size() == 2 &&
              t.sampling->logit_bias[0] == std::pair<int32_t, float>{15, -100.0f} &&
              std::isinf(t.sampling->logit_bias[1].second) &&
              parse(json{{"logit_bias", json::array({json::array({3, 1.5})})}}, SamplingDialect::Chat, t, err) &&
              t.sampling->logit_bias[0].first == 3 &&
              !parse(json{{"logit_bias", {{"Hello", 1}}}}, SamplingDialect::Chat, t, err),
          "sampling: logit_bias by id, as an object or pairs; false forbids; a token's text is refused");
    check(parse(json{{"stop", "END"}}, SamplingDialect::Chat, t, err) &&
              t.stop_text == std::vector<std::string>{"END"} &&
              parse(json{{"stop", {"a", "", "b"}}}, SamplingDialect::Chat, t, err) && t.stop_text.size() == 2 &&
              !parse(json{{"stop", 3}}, SamplingDialect::Chat, t, err),
          "sampling: stop is a string or a list of them, empty ones dropped");
    check(parse(json{{"stop_sequences", {"Human:"}}, {"top_k", 5}}, SamplingDialect::Messages, t, err) &&
              t.stop_text.size() == 1 && *t.sampling->top_k == 5 &&
              parse(json{{"stop", {"x"}}, {"seed", 3}}, SamplingDialect::Messages, t, err) && t.stop_text.empty() &&
              !t.sampling,
          "sampling: Messages reads Anthropic's names and not OpenAI's");
    check(parse(json{{"temperature", 0.5}, {"top_k", 5}, {"stop", "x"}}, SamplingDialect::Responses, t, err) &&
              !t.sampling->top_k && t.stop_text.empty(),
          "sampling: Responses reads temperature and top_p");
    check(parse(json{{"logprobs", true}, {"top_logprobs", 3}}, SamplingDialect::Chat, t, err) && t.logprobs &&
              t.top_logprobs == 3 && parse(json{{"n_probs", 4}}, SamplingDialect::Chat, t, err) && t.logprobs &&
              t.top_logprobs == 4 && !parse(json{{"top_logprobs", 21}}, SamplingDialect::Chat, t, err),
          "sampling: logprobs, top_logprobs, and llama-server's n_probs");
    check(parse(json{{"n", 1}}, SamplingDialect::Chat, t, err) && !parse(json{{"n", 2}}, SamplingDialect::Chat, t, err),
          "sampling: one choice per request");
    check(parse(json{{"grammar", "root ::= \"a\""}}, SamplingDialect::Chat, t, err) && !t.grammar.empty(),
          "sampling: a GBNF grammar is read");
    OpenAiChatRequest cr;
    check(!parse_chat_request(json{{"messages", {{{"role", "user"}, {"content", "hi"}}}},
                                   {"grammar", "root ::= \"a\""},
                                   {"response_format", {{"type", "json_object"}}}},
                              RunConfig{}, cr, err),
          "sampling: a grammar beside a response format is refused");
}

static void access_tests() {
    check(is_api_path("/api/info") && is_api_path("/v1/chat/completions") && !is_api_path("/") &&
              !is_api_path("/assets/app.js") && !is_api_path("/apix"),
          "the API is /api/* and /v1/*, nothing else");
    check(is_api_path("/health") && is_api_path("/tokenize") && is_api_path("/chat/completions") &&
              is_api_path("/chat/completions/input_tokens") && is_api_path("/models") && is_api_path("/metrics") &&
              !is_api_path("/healthz") && !is_api_path("/modelsx") && !is_api_path("/index.html"),
          "llama-server's unprefixed paths are the engine, under the same key and origin rules");
    check(is_api_path("/completion") && is_api_path("/completions") && is_api_path("/v1/completions") &&
              !is_api_path("/completionx"),
          "the text completion paths are the engine too");
    check(is_loopback_host("127.0.0.1") && is_loopback_host("localhost:8765") && is_loopback_host("[::1]:8765") &&
              is_loopback_host("::1") && !is_loopback_host("0.0.0.0") && !is_loopback_host("example.com:8765") &&
              !is_loopback_host("192.168.1.10"),
          "loopback host names, with or without a port");
    check(browse_url("127.0.0.1", 8765) == "http://127.0.0.1:8765/" &&
              browse_url("0.0.0.0", 8765) == "http://127.0.0.1:8765/" &&
              browse_url("::", 8765) == "http://[::1]:8765/" && browse_url("::1", 1) == "http://[::1]:1/" &&
              browse_url("[::1]", 1) == "http://[::1]:1/" && browse_url("fe80::2", 80) == "http://[fe80::2]:80/" &&
              browse_url("localhost", 80) == "http://localhost:80/",
          "the URL a person opens: a wildcard bind through loopback, an IPv6 literal in brackets");

    check(bearer_matches("Bearer s3cret", "s3cret") && bearer_matches("bearer s3cret", "s3cret"),
          "a bearer token matches the key, the scheme in either case");
    check(!bearer_matches("Bearer s3cre", "s3cret") && !bearer_matches("Bearer s3cret1", "s3cret") &&
              !bearer_matches("Bearer S3CRET", "s3cret") && !bearer_matches("s3cret", "s3cret") &&
              !bearer_matches("Basic s3cret", "s3cret") && !bearer_matches("", "s3cret"),
          "a shorter, longer, differently cased, bare or basic token does not");
    check(!bearer_matches("Bearer ", "") && !bearer_matches("", ""), "an empty key matches nothing");

    AccessPolicy local;
    local.loopback = true;
    local.origins = {"http://127.0.0.1:8765"};
    auto req = [](const char * method, const char * path) {
        RequestFacts f;
        f.method = method;
        f.path = path;
        f.host = "127.0.0.1:8765";
        return f;
    };
    check(check_access(local, req("GET", "/api/info")).allowed(), "a local program's GET is answered");
    {
        RequestFacts f = req("POST", "/api/cancel");
        f.content_type = "application/json";
        check(check_access(local, f).allowed(), "a local program's JSON write is answered");
        f.content_type = "text/plain";
        check(check_access(local, f).status == 415, "a write that is not JSON is refused with 415");
    }
    {
        RequestFacts f = req("GET", "/api/info");
        f.host = "evil.example:8765";
        check(check_access(local, f).status == 403, "a loopback server refuses a foreign host name");
        AccessPolicy open = local;
        open.loopback = false;
        check(check_access(open, f).allowed(), "a server bound beyond loopback answers to its name");
    }
    {
        RequestFacts f = req("GET", "/api/plan");
        f.has_origin = true;
        f.origin = "http://evil.example";
        check(check_access(local, f).status == 403, "a cross-origin GET to the API is refused");
        f.origin = "http://127.0.0.1:8765";
        check(check_access(local, f).allowed(), "the UI's own origin is answered");
        RequestFacts g = req("GET", "/api/events");
        g.sec_fetch_site = "cross-site";
        check(check_access(local, g).status == 403, "a cross-site read with no Origin is refused too");
        RequestFacts h = req("GET", "/assets/app.js");
        h.sec_fetch_site = "cross-site";
        check(check_access(local, h).allowed(), "the UI's files are not the API");
        // Another port of the same host is the same site, and exactly where a hostile local page is.
        for (const char * site : {"same-site", "cross-site", "something-new"}) {
            RequestFacts s = req("GET", "/api/plan");
            s.sec_fetch_site = site;
            check(check_access(local, s).status == 403,
                  std::string("Sec-Fetch-Site: ") + site + " is refused on the API");
        }
        for (const char * site : {"same-origin", "none", ""}) {
            RequestFacts s = req("GET", "/api/plan");
            s.sec_fetch_site = site;
            check(check_access(local, s).allowed(),
                  std::string("Sec-Fetch-Site: '") + site + "' (this page, the person, or no browser) is answered");
        }
        RequestFacts so = req("GET", "/api/plan");
        so.sec_fetch_site = "same-site";
        so.has_origin = true;
        so.origin = "http://127.0.0.1:8765";
        check(check_access(local, so).allowed(), "an Origin the server knows decides over Sec-Fetch-Site");
    }
    {
        // The UI opened from another machine on the network (#783): its origin is the address the
        // request was sent to, which is not one of the loopback origins known at launch.
        AccessPolicy open = local;
        open.loopback = false;
        RequestFacts f = req("POST", "/v1/chat/completions");
        f.content_type = "application/json";
        f.host = "gandalf:8765";
        f.has_origin = true;
        f.origin = "http://gandalf:8765";
        // Without a key a name is refused: a DNS-rebinding page shows exactly this Host and Origin.
        check(check_access(open, f).status == 403,
              "a server open without a key does not take a name's page as its own");
        AccessPolicy keyed_open = open;
        keyed_open.api_key = "s3cret";
        f.authorization = "Bearer s3cret";
        check(check_access(keyed_open, f).allowed(),
              "with a key, the UI opened through the server's network name is its own page");
        f.authorization.clear();
        check(check_access(keyed_open, f).status == 401, "and the key still gates it");
        f.host = "[fe80::1]:8765";
        f.origin = "http://[fe80::1]:8765";
        check(check_access(open, f).allowed(), "an IPv6 literal names no domain to rebind");
        f.host = "192.168.1.20:8765";
        f.origin = "http://192.168.1.20:8765";
        check(check_access(open, f).allowed(), "and through its LAN address");
        f.origin = "http://192.168.1.20:5173";
        check(check_access(open, f).status == 403, "another port on that address is still another origin");
        f.origin = "https://192.168.1.20:8765";
        check(check_access(open, f).status == 403, "and so is another scheme");
        f.origin = "http://evil.example";
        check(check_access(open, f).status == 403, "a foreign page is refused beyond loopback too");
        RequestFacts l = req("GET", "/api/plan");
        l.host = "127.0.0.1:8765";
        l.has_origin = true;
        l.origin = "http://127.0.0.1:9000";
        check(check_access(local, l).status == 403, "a page on another local port is not this server's own");
    }
    {
        AccessPolicy keyed = local;
        keyed.api_key = "s3cret";
        RequestFacts f = req("GET", "/v1/models");
        const AccessDecision d = check_access(keyed, f);
        check(d.status == 401, "with a key set, an API request without it gets 401");
        f.authorization = "Bearer s3cret";
        check(check_access(keyed, f).allowed(), "and is answered with it");
        f.authorization = "Bearer wrong";
        check(check_access(keyed, f).status == 401, "a wrong key is 401");
        RequestFacts a = req("POST", "/v1/messages");
        a.content_type = "application/json";
        a.x_api_key = "s3cret";
        check(check_access(keyed, a).allowed(), "the key is also taken as X-Api-Key, as Anthropic clients send it");
        a.x_api_key = "s3cre";
        check(check_access(keyed, a).status == 401, "and a wrong one there is 401");
        RequestFacts page = req("GET", "/index.html");
        check(check_access(keyed, page).allowed(), "the key gates the API, not the UI's files");
        check(check_access(keyed, req("GET", "/health")).allowed() &&
                  check_access(keyed, req("HEAD", "/health")).allowed() &&
                  check_access(keyed, req("GET", "/v1/health")).allowed() &&
                  check_access(keyed, req("HEAD", "/v1/health")).allowed(),
              "/health answers without the key, as llama-server's does");
        check(check_access(keyed, req("GET", "/props")).status == 401 &&
                  check_access(keyed, req("GET", "/health/x")).status == 401 &&
                  check_access(keyed, req("GET", "/v1/health/x")).status == 401 &&
                  check_access(keyed, req("POST", "/health")).status == 401,
              "only reads of exactly /health and /v1/health skip the key: other routes, sub-paths and writes keep it");
        RequestFacts h = req("GET", "/health");
        h.has_origin = true;
        h.origin = "http://evil.example";
        check(check_access(keyed, h).status == 403, "an open /health is still refused to a foreign page");
        h.has_origin = false;
        h.sec_fetch_site = "cross-site";
        check(check_access(keyed, h).status == 403, "and to one that loads it without an Origin, as an image does");
        RequestFacts w = req("PUT", "/api/config");
        w.authorization = "Bearer s3cret";
        check(check_access(keyed, w).status == 415, "the key does not excuse a write from naming JSON");
        RequestFacts x = req("POST", "/v1/chat/completions");
        x.has_origin = true;
        x.origin = "http://evil.example";
        x.authorization = "Bearer s3cret";
        check(check_access(keyed, x).status == 403, "a foreign origin is refused before the key is looked at");
    }

    check(launch_refusal("127.0.0.1", "", false).empty() && launch_refusal("localhost", "", false).empty() &&
              launch_refusal("::1", "", false).empty(),
          "loopback needs no key");
    check(!launch_refusal("0.0.0.0", "", false).empty() && !launch_refusal("192.168.1.10", "", false).empty(),
          "beyond loopback without a key the server does not start");
    check(launch_refusal("0.0.0.0", "s3cret", false).empty() && launch_refusal("0.0.0.0", "", true).empty(),
          "a key, or --no-api-key, lets it");

    check(is_loopback_peer("127.0.0.1") && is_loopback_peer("127.8.9.10") && is_loopback_peer("::1") &&
              is_loopback_peer("::ffff:127.0.0.1"),
          "a loopback peer, IPv4, IPv6 or mapped");
    check(!is_loopback_peer("192.168.1.10") && !is_loopback_peer("::ffff:10.0.0.2") && !is_loopback_peer("") &&
              !is_loopback_peer("fe80::1") && !is_loopback_peer("1127.0.0.1"),
          "anything else is the network");

    const auto csp = [] {
        for (const auto & h : security_headers())
            if (h.first == "Content-Security-Policy") return h.second;
        return std::string();
    }();
    check(csp.find("img-src 'self' data:;") != std::string::npos &&
              csp.find("frame-ancestors 'none'") != std::string::npos &&
              csp.find("script-src 'self';") != std::string::npos && csp.find("unsafe-") == std::string::npos,
          "the page loads images from itself or data: only, runs no inline script and cannot be framed");
    std::set<std::string> names;
    for (const auto & h : security_headers())
        names.insert(h.first);
    check(names.count("X-Content-Type-Options") && names.count("Referrer-Policy"), "no sniffing, no referrer");
    check(csp.find("frame-src 'self' blob:;") != std::string::npos,
          "the page may frame this server's previews and nothing else");

    check(is_preview_path("/api/conversations/abc/file") && !is_preview_path("/api/conversations//file") &&
              !is_preview_path("/api/conversations/a/b/file") && !is_preview_path("/api/conversations/abc") &&
              !is_preview_path("/api/conversations/abc/files"),
          "a preview is one conversation's file route");
    const auto preview_csp = [](bool network) {
        for (const auto & h : preview_headers(network))
            if (h.first == "Content-Security-Policy") return h.second;
        return std::string();
    };
    const std::string pcsp = preview_csp(false), ncsp = preview_csp(true);
    // Either way: sandboxed in an opaque origin, never this server (an http origin, and no 'self'),
    // no form, no frame of its own, and only the UI frames it.
    for (const std::string & c : {pcsp, ncsp})
        check(c.rfind("sandbox allow-scripts;", 0) == 0 && c.find("allow-same-origin") == std::string::npos &&
                  c.find("'self';") == std::string::npos && c.find("http:") == std::string::npos &&
                  c.find("frame-src") == std::string::npos && c.find("form-action 'none'") != std::string::npos &&
                  c.find("frame-ancestors 'self'") != std::string::npos,
              "a preview runs sandboxed, apart from this server, and only the UI frames it");
    check(pcsp.find("connect-src 'none'") != std::string::npos && pcsp.find("https:") == std::string::npos,
          "without the network a preview loads nothing from anywhere");
    check(ncsp.find("script-src 'unsafe-inline' 'unsafe-eval' blob: https:") != std::string::npos &&
              ncsp.find("connect-src https: wss:") != std::string::npos &&
              ncsp.find("img-src data: blob: https:") != std::string::npos,
          "with it a preview reaches https hosts for every kind of load, as any page does");
    check(preview_network_for("auto", true) && !preview_network_for("auto", false) &&
              preview_network_for("on", false) && !preview_network_for("off", true),
          "auto follows where the server listens; on and off are the operator's");
}

static void file_tests() {
    namespace fs = std::filesystem;
    const fs::path dir = fs::temp_directory_path() / ("bmoe-server-test-" + std::to_string(std::rand()));
    fs::create_directories(dir / "models" / "sub");
    const auto write = [](const fs::path & p, const char * s) {
        std::error_code ec;
        fs::create_directories(p.parent_path(), ec);
        std::FILE * f = std::fopen(p.u8string().c_str(), "wb");
        check(f != nullptr, "the test can write its fixture");
        if (!f) return;
        std::fputs(s, f);
        std::fclose(f);
    };

    std::string key, err;
    write(dir / "key", "s3cret\r\n");
    check(read_api_key_file((dir / "key").u8string(), key, err) && key == "s3cret",
          "a key file is read without its trailing line break");
    write(dir / "blank", " \n\n");
    key = "kept";
    check(!read_api_key_file((dir / "blank").u8string(), key, err) && !err.empty() && key == "kept",
          "a key file with no key is refused");
    check(!read_api_key_file((dir / "absent").u8string(), key, err) && !err.empty(), "and so is a missing one");

    const std::vector<std::string> models = {(dir / "models").u8string()};
    write(dir / "models" / "a.gguf", "");
    write(dir / "secret.gguf", "");
    std::string out;
    check(confine_model_path((dir / "models" / "a.gguf").u8string(), models, out, err) &&
              fs::equivalent(fs::u8path(out), dir / "models" / "a.gguf"),
          "a model in the models folder is opened");
    check(confine_model_path("sub/b.gguf", models, out, err) &&
              fs::u8path(out).lexically_relative(fs::weakly_canonical(dir / "models")) == fs::path("sub/b.gguf"),
          "a relative path is taken inside the models folder");
    check(!confine_model_path((dir / "secret.gguf").u8string(), models, out, err) && !err.empty(),
          "a file outside it is refused");
    check(!confine_model_path((dir / "models" / ".." / "secret.gguf").u8string(), models, out, err),
          "and so is a way out through ..");
    check(!confine_model_path("../secret.gguf", models, out, err), "relative too");
    check(!confine_model_path(models.front(), models, out, err), "the folder itself is not a model");
    std::error_code ec;
    fs::create_symlink(dir / "secret.gguf", dir / "models" / "link.gguf", ec);
    if (!ec)
        check(!confine_model_path((dir / "models" / "link.gguf").u8string(), models, out, err),
              "a link inside the folder to a file outside it is refused");
    check(confine_model_path("", models, out, err) && out.empty(), "no model is no path to confine");
    // A folder the server lists models from beside the models folder (--scan-dir) is a root too, and
    // only the models folder takes relative paths.
    write(dir / "elsewhere" / "c.gguf", "");
    const std::vector<std::string> roots = {models.front(), (dir / "elsewhere").u8string()};
    check(confine_model_path((dir / "elsewhere" / "c.gguf").u8string(), roots, out, err) &&
              fs::equivalent(fs::u8path(out), dir / "elsewhere" / "c.gguf"),
          "a model in a scanned folder is opened");
    check(!confine_model_path((dir / "elsewhere" / "c.gguf").u8string(), models, out, err),
          "and refused where that folder is not listed");
    check(!confine_model_path((dir / "secret.gguf").u8string(), roots, out, err), "a second root widens nothing else");
    check(!confine_model_path("x.gguf", {}, out, err) && !err.empty(), "no folder at all opens nothing");

    // The scan goes one folder deep (a split set kept in a folder of its own), and no further: not
    // into a folder inside that one, and not through a link to a folder, which could loop or lead
    // out of the root. What the listing shows is still opened only through the confinement.
    write(dir / "models" / "set" / "big-00001-of-00002.gguf", "");
    write(dir / "models" / "set" / "big-00002-of-00002.gguf", "");
    write(dir / "models" / "set" / "deeper" / "hidden.gguf", "");
    write(dir / "outside" / "far.gguf", "");
    fs::create_directory_symlink(dir / "outside", dir / "models" / "linked", ec);
    const bool linked = !ec;
    const std::vector<ModelFiles> scanned = scan_model_files(models.front());
    const auto listed = [&](const std::string & folder, const std::string & first) {
        for (const ModelFiles & m : scanned)
            if (m.folder == folder && m.first == first) return &m;
        return (const ModelFiles *) nullptr;
    };
    check(listed("", "a.gguf") != nullptr, "scan: a model in the folder itself is listed");
    const ModelFiles * set = listed("set", "big-00001-of-00002.gguf");
    check(set && set->complete() && set->files.size() == 2, "scan: a split set in a subfolder is one model, complete");
    check(!listed("set/deeper", "hidden.gguf") && !listed("deeper", "hidden.gguf"),
          "scan: a folder inside a subfolder is not entered");
    if (linked) {
        check(!listed("linked", "far.gguf"), "scan: a link to a folder is not followed");
        check(!confine_model_path("linked/far.gguf", models, out, err) &&
                  !confine_model_path((dir / "models" / "linked" / "far.gguf").u8string(), models, out, err),
              "scan: and a model through it, named by hand, is refused by the confinement");
    }
    check(confine_model_path("set/big-00001-of-00002.gguf", models, out, err) &&
              fs::equivalent(fs::u8path(out), dir / "models" / "set" / "big-00001-of-00002.gguf"),
          "scan: a model in a subfolder opens through the confinement");
    check(!confine_model_path("set/../../secret.gguf", models, out, err) &&
              !confine_model_path((dir / "models" / "set" / ".." / ".." / "secret.gguf").u8string(), models, out, err),
          "scan: a way out through the subfolder is refused");

    // A reading of a split set takes every shard's header, so what it is kept against covers every
    // shard present: one that lands, or changes, after the first is unchanged makes it differ.
    const fs::path half = dir / "models" / "half";
    write(half / "big-00001-of-00002.gguf", "first");
    const std::vector<FileStamp> one = model_set_stamp((half / "big-00001-of-00002.gguf").u8string());
    check(one.size() == 1 && one.front().name == "big-00001-of-00002.gguf" && one.front().size == 5,
          "stamp: a set with one shard here is that shard");
    write(half / "big-00002-of-00002.gguf", "second");
    const std::vector<FileStamp> both = model_set_stamp((half / "big-00001-of-00002.gguf").u8string());
    check(both.size() == 2 && both != one, "stamp: the second shard landing changes it, the first unchanged");
    write(half / "big-00002-of-00002.gguf", "second, longer");
    check(model_set_stamp((half / "big-00001-of-00002.gguf").u8string()) != both,
          "stamp: a shard that changes changes it");
    write(half / "other.gguf", "x");
    check(model_set_stamp((half / "big-00001-of-00002.gguf").u8string()).size() == 2,
          "stamp: another model in the folder is not part of it");
    const std::vector<FileStamp> lone = model_set_stamp((half / "other.gguf").u8string());
    check(lone.size() == 1 && lone.front().name == "other.gguf" && lone.front().size == 1,
          "stamp: a single-file model is itself");
    fs::remove_all(dir, ec);
}

static void decide_tests() {
    DecideRequest r;
    std::string err;
    check(parse_decide_request(json::parse(R"({"prefix":"p","suffix":"s","choices":["A","B"]})"), r, err) &&
              r.prefix == "p" && r.suffix == "s" && r.choices.size() == 2 && r.choices[1] == "B" && r.reuse_prefix,
          "a decide body is read whole, reuse_prefix defaulting to true");
    check(parse_decide_request(json::parse(R"({"choices":["A"],"reuse_prefix":false})"), r, err) && r.prefix.empty() &&
              !r.reuse_prefix,
          "prefix and suffix may be left out; reuse_prefix may be turned off");
    check(!parse_decide_request(json::parse(R"({"prefix":"p"})"), r, err) && err.find("choices") != std::string::npos,
          "no choices is refused");
    check(!parse_decide_request(json::parse(R"({"choices":["A",1]})"), r, err),
          "a choice that is not a string is refused");
    check(!parse_decide_request(json::parse(R"({"choices":["A"],"prefix":3})"), r, err),
          "a prefix that is not a string is refused");
    check(!parse_decide_request(json::parse(R"({"choices":["A"],"reuse_prefix":"yes"})"), r, err),
          "reuse_prefix must be a boolean");
    check(!parse_decide_request(json::parse(R"([1])"), r, err), "a body that is not an object is refused");

    DecideResult d;
    d.ok = true;
    d.best = 1;
    d.choice_logp = {-3.25, -0.5, -std::numeric_limits<double>::infinity()};
    d.n_tokens = 10;
    d.n_reused = 4;
    d.n_prefilled = 6;
    d.prefill.seconds = 0.5;
    d.prefix_state_bytes = 2 * 1024 * 1024;
    const json j = decide_json(d);
    check(j["best"] == 1 && j["choice_logp"].size() == 3 && j["choice_logp"][0] == -3.25 &&
              j["choice_logp"][2].is_null(),
          "the answer carries best and the log-probabilities, null for a choice with no mass");
    check(j["n_tokens"] == 10 && j["n_reused"] == 4 && j["n_prefilled"] == 6 && j["prefill_s"] == 0.5 &&
              j["prefix_state_mib"] == 2.0 && j["cancelled"] == false,
          "the counts, the prefill figures and the kept state travel with it");
}

static void model_files_tests() {
    ShardName sh;
    check(parse_shard_name("Qwen3-235B-A22B-Q2_K-00002-of-00005.gguf", sh) && sh.stem == "Qwen3-235B-A22B-Q2_K" &&
              sh.index == 2 && sh.count == 5,
          "a gguf-split name parses into stem, index and count");
    check(parse_shard_name("m-00001-OF-00002.GGUF", sh) && sh.stem == "m" && sh.index == 1 && sh.count == 2,
          "the separator and the extension match in any case");
    check(!parse_shard_name("model.gguf", sh) && !parse_shard_name("-00001-of-00002.gguf", sh) &&
              !parse_shard_name("m-0001-of-00002.gguf", sh) && !parse_shard_name("m-00001-of-0002.gguf", sh) &&
              !parse_shard_name("m-000a1-of-00002.gguf", sh) && !parse_shard_name("m-00001_of-00002.gguf", sh) &&
              !parse_shard_name("m-00001-of-00002.gguf.part", sh),
          "anything else is not a shard: no stem, a digit short, a letter, another separator, a partial file");
    check(!parse_shard_name("m-00000-of-00002.gguf", sh) && !parse_shard_name("m-00003-of-00002.gguf", sh) &&
              !parse_shard_name("m-00001-of-00000.gguf", sh),
          "an index of 0, past the count, or a count of 0 cannot be a shard");
    check(shard_file_name("m", 1, 12) == "m-00001-of-00012.gguf", "a shard's name, as gguf-split writes it");
    check(is_gguf_name("a.GGUF") && !is_gguf_name("a.gguf.part") && !is_gguf_name("gguf"), "what a gguf file is");

    const std::vector<ModelFiles> g =
        group_model_files({"b-00002-of-00003.gguf", "a.gguf", "notes.txt", "b-00001-of-00003.gguf",
                           "c-00002-of-00002.gguf", "a.gguf.part"});
    check(g.size() == 3, "three models: a file, a set, and a set without its first shard");
    check(g.size() == 3 && g[0].first == "a.gguf" && g[0].count == 1 && g[0].complete(), "a single file is complete");
    check(g.size() == 3 && g[1].first == "b-00001-of-00003.gguf" && g[1].count == 3 && !g[1].complete() &&
              g[1].files == std::vector<std::string>{"b-00001-of-00003.gguf", "b-00002-of-00003.gguf"},
          "a set is listed by its first shard, with the files present in shard order");
    check(g.size() == 3 && g[2].first == "c-00001-of-00002.gguf" && g[2].files.size() == 1 && !g[2].complete(),
          "a set missing its first shard is still listed under the first shard's name, incomplete");

    {
        // The model beside its plan: the facts its check gave before the download, and what stays in
        // memory without the table the graph reads a row at a time.
        ModelProfile m;
        m.arch = "qwen3moe";
        m.file_bytes = 1000;
        m.dense_bytes = 300;
        m.expert_bytes = 700;
        m.is_moe = true;
        m.n_layer = 48;
        m.n_moe_layer = 47;
        GroupDemand & emb = m.group(WeightGroup::Embedding);
        emb.bytes = 100;
        emb.row_gatherable = true;
        const json v = model_view(m);
        check(v["arch"] == "qwen3moe" && v["n_layer"] == 48 && v["n_moe_layer"] == 47 && v["resident_bytes"] == 200,
              "model view: its architecture, its layers and what stays in memory");
        emb.row_gatherable = false;
        check(resident_bytes(m) == 300, "model view: a table the graph reads whole stays in memory");
    }

    // What a file is for, from its header. The facts mirror three companion files of one released
    // repository and a model that carries its own prediction head.
    GgufHeaderFacts h;
    check(file_role(h) == FileRole::Unknown && std::string(file_role_name(file_role(h))).empty(),
          "role: an unreadable header says nothing");
    h.ok = true;
    h.arch = "clip";
    h.type = "mmproj";
    check(file_role(h) == FileRole::Projector, "role: a projector says so in general.type");
    h.type.clear();
    check(file_role(h) == FileRole::Projector, "role: and an older one by its projector architecture");
    {
        // The projector that goes with a model: one as wide as the model reads; the name breaks a tie.
        GgufHeaderFacts model;
        model.ok = true;
        model.arch = "qwen35moe";
        model.type = "model";
        model.n_block = 40;
        model.n_embd = 2048;
        model.name = "Qwen3.6 35B A3B";
        auto proj = [](const std::string & name, int width) {
            GgufHeaderFacts p;
            p.ok = true;
            p.arch = "clip";
            p.type = "mmproj";
            p.name = name;
            p.n_embd = width;
            p.reads_media = true;
            return p;
        };
        GgufHeaderFacts other = model;
        other.name = "Other 7B";
        other.n_embd = 4096;
        const std::vector<CompanionFile> folder = {{"/m/other.gguf", other},
                                                   {"/m/mmproj-other.gguf", proj("Other 7B", 4096)},
                                                   {"/m/mmproj-qwen.gguf", proj("Qwen3.6-35B-A3B", 2048)}};
        check(companion_for(CompanionKind::Projector, model, folder) == "/m/mmproj-qwen.gguf",
              "pairing: the projector as wide as the model reads");
        check(companion_for(CompanionKind::Projector, other, folder) == "/m/mmproj-other.gguf",
              "pairing: each model finds its own");
        GgufHeaderFacts renamed = model;
        renamed.name = "Qwen3.6 35B A3B (smart Q4_0, QAT-lossless)";
        check(companion_for(CompanionKind::Projector, renamed,
                            {{"/m/mmproj-F16.gguf", proj("Qwen3.6-35B-A3B", 2048)}}) == "/m/mmproj-F16.gguf",
              "pairing: a model its conversion renamed keeps its base's projector (#912)");
        check(
            companion_for(CompanionKind::Projector, model, {{"/m/mmproj.gguf", proj("Qwen3.6-35B-A3B", 4096)}}).empty(),
            "pairing: a projector of another width is never the model's, whatever it is called");
        check(companion_for(CompanionKind::Projector, model, {{"/m/mmproj.gguf", proj("Qwen3.6-35B-A3B", 0)}}).empty(),
              "pairing: nor one that says no width");
        check(companion_for(CompanionKind::Projector, renamed,
                            {{"/m/a.gguf", proj("Family A", 2048)}, {"/m/b.gguf", proj("Family B", 2048)}})
                  .empty(),
              "pairing: two different projectors that fit and none naming the model are the person's choice");
        check(companion_for(CompanionKind::Projector, model,
                            {{"/m/a.gguf", proj("Family A", 2048)}, {"/m/qwen.gguf", proj("Qwen3.6-35B-A3B", 2048)}}) ==
                  "/m/qwen.gguf",
              "pairing: of two that fit, the one naming the model");

        // Fitting is not belonging: three families of one width in one folder (a phone's), one projector.
        {
            GgufHeaderFacts minicpm = model;
            minicpm.arch = "minicpm";
            minicpm.name = "MiniCPM5 15B A2.5B";
            const std::vector<CompanionFile> flat = {{"/m/minicpm.gguf", minicpm},
                                                     {"/m/mmproj-qwen.gguf", proj("Qwen3.6-35B-A3B", 2048)}};
            check(companion_for(CompanionKind::Projector, minicpm, {{"/m/qwen.gguf", model}, flat[1]}).empty(),
                  "pairing: a projector of another model is never taken by itself, however well it fits");
            check(companion_for(CompanionKind::Projector, model, flat) == "/m/mmproj-qwen.gguf",
                  "pairing: ...and is still its own model's beside the others");
            check(companion_fits(CompanionKind::Projector, minicpm, flat[1].header),
                  "pairing: it still fits the other, so a person may choose it");
            check(companion_used(CompanionKind::Projector, minicpm, flat[1], {}) == "/m/mmproj-qwen.gguf",
                  "pairing: ...and once chosen it is used");
            // A model alone in its folder: what sits beside it was put there for it, whatever it is called.
            const CompanionFile tower{"/g/mmproj-F16.gguf", proj("Vision Tower", 2048)};
            GgufHeaderFacts q8 = model;
            q8.name = "Qwen3.6-35B-A3B";
            check(companion_for(CompanionKind::Projector, minicpm, {tower}) == tower.path,
                  "pairing: the projector beside a model alone in its folder (#912)");
            check(companion_for(CompanionKind::Projector, model, {tower, {"/g/q8.gguf", q8}}) == tower.path,
                  "pairing: ...where the other models there are the same one");
            check(companion_for(CompanionKind::Projector, model, {tower, {"/g/minicpm.gguf", minicpm}}).empty(),
                  "pairing: ...and not where another model shares the folder");
            check(one_model_name("gemma-4-26B-A4B-it", "gemma-4-26B-A4B-it-qat") &&
                      one_model_name("Qwen3.6 35B A3B", "Qwen3.6-35B-A3B"),
                  "names: a tuning of a model, and one name spelled two ways, are one model");
            check(!one_model_name("Qwen3", "Qwen3.6 35B A3B") && !one_model_name("Qwen4 35B A3B", "Qwen3.6 35B A3B") &&
                      !one_model_name("", "Qwen3.6"),
                  "names: a version going on, another family, or no name, are not");
        }

        // One projector in several precisions: the smallest, of those that name the model where any do.
        check(companion_for(CompanionKind::Projector, model,
                            {{"/m/f32.gguf", proj("Qwen3.6-35B-A3B", 2048), 900},
                             {"/m/f16.gguf", proj("Qwen3.6-35B-A3B", 2048), 450},
                             {"/m/bf16.gguf", proj("Other 7B", 2048), 10}}) == "/m/f16.gguf",
              "pairing: of two that name the model, the smallest");
        check(companion_for(CompanionKind::Projector, renamed,
                            {{"/m/f32.gguf", proj("Qwen3.6-35B-A3B", 2048), 900},
                             {"/m/f16.gguf", proj("Qwen3.6-35B-A3B", 2048), 450}}) == "/m/f16.gguf",
              "pairing: ...and of one projector's precisions where none names the model");
        {
            // The width as a projector file writes it: under the encoder it carries, vision or audio alone.
            namespace fs = std::filesystem;
            const fs::path dir = fs::temp_directory_path() / ("bmoe-proj-test-" + std::to_string(std::rand()));
            fs::create_directories(dir);
            auto write_projector = [&](const std::string & file, const std::string & modality) {
                gguf_context * g = gguf_init_empty();
                gguf_set_val_str(g, "general.architecture", "clip");
                gguf_set_val_str(g, "general.type", "mmproj");
                gguf_set_val_bool(g, ("clip.has_" + modality + "_encoder").c_str(), true);
                gguf_set_val_u32(g, ("clip." + modality + ".projection_dim").c_str(), 2048);
                gguf_set_val_u32(g, ("clip." + modality + ".embedding_length").c_str(), 1152);
                const std::string path = (dir / file).string();
                gguf_write_to_file(g, path.c_str(), false);
                gguf_free(g);
                return probe_gguf_header(path.c_str());
            };
            const GgufHeaderFacts vision = write_projector("vision.gguf", "vision");
            const GgufHeaderFacts audio = write_projector("audio.gguf", "audio");
            check(vision.ok && vision.n_embd == 2048, "header: a vision projector's width is what it hands the model");
            check(audio.ok && audio.n_embd == 2048, "header: ...and an audio-only one's");
            check(vision.reads_media && companion_fits(CompanionKind::Projector, model, vision),
                  "pairing: a vision projector of the model's width fits it");
            check(!audio.reads_media && !companion_fits(CompanionKind::Projector, model, audio),
                  "pairing: an audio-only one does not, since the engine reads no audio");
            fs::remove_all(dir);
        }
        {
            const CompanionFile named{"/m/tuned.gguf", proj("A Fine-tune", 2048)};
            check(companion_used(CompanionKind::Projector, model, named, folder) == "/m/tuned.gguf",
                  "pairing: a projector the person named that fits is the one used");
            GgufHeaderFacts wide = model;
            wide.n_embd = 4096;
            check(companion_used(CompanionKind::Projector, wide, named, {}).empty(),
                  "pairing: a projector named for another model is left out, not failed on");
        }
        // A LoRA adapter: of the model's architecture, and never one nobody chose.
        {
            GgufHeaderFacts lora;
            lora.ok = true;
            lora.arch = model.arch;
            lora.type = "adapter";
            const CompanionFile named{"/m/lora.gguf", lora};
            check(companion_fits(CompanionKind::Adapter, model, lora) &&
                      !companion_fits(CompanionKind::Projector, model, lora),
                  "pairing: an adapter of the model's architecture fits it, as an adapter");
            check(companion_for(CompanionKind::Adapter, model, {named}).empty(),
                  "pairing: an adapter beside the model is not applied unasked");
            check(companion_used(CompanionKind::Adapter, model, named, {}) == named.path,
                  "pairing: the adapter the person chose is");
            GgufHeaderFacts other_arch = model;
            other_arch.arch = "otherarch";
            check(companion_used(CompanionKind::Adapter, other_arch, named, {named}).empty(),
                  "pairing: ...and is left out for a model of another architecture");
        }

        // The draft model that goes with a model: by the facts the speculative driver checks, never by a
        // name. The vocabulary (its count and its tokens' hash), the hidden width, and target layers the
        // model has; exactly one file passing all three.
        GgufHeaderFacts target = model;
        target.n_embd = 2048;
        target.n_vocab = 248320;
        target.vocab_hash = 0x5eedull;
        auto drafter = [&](const std::string & name) {
            GgufHeaderFacts d;
            d.ok = true;
            d.arch = "dflash";
            d.type = "model";
            d.n_block = 5;
            d.reads_target = true;
            d.n_target_layers = 5;
            d.target_layer_max = 37;
            d.n_embd = target.n_embd;
            d.n_vocab = target.n_vocab;
            d.vocab_hash = target.vocab_hash;
            d.name = name;
            return d;
        };
        GgufHeaderFacts head = target;
        head.n_block = 1;
        head.n_nextn = 1;
        const CompanionFile real{"/m/qwen-dflash.gguf", drafter("Qwendflash")};
        check(companion_for(CompanionKind::Drafter, target, {real}) == real.path,
              "drafter pairing: a name unlike the model's ('Qwendflash') pairs on the facts");
        check(companion_for(CompanionKind::Drafter, target,
                            {{"/m/head.gguf", head}, {"/m/mmproj-qwen.gguf", proj("Qwen3.6-35B-A3B", 2048)}, real}) ==
                  real.path,
              "drafter pairing: a head file or a projector beside it is no draft model");
        GgufHeaderFacts other_vocab = drafter("Qwen3.6-35B-A3B-DFlash");
        other_vocab.vocab_hash = 0xbadull;
        GgufHeaderFacts other_count = drafter("Qwen3.6-35B-A3B-DFlash");
        other_count.n_vocab = 151936;
        GgufHeaderFacts other_width = drafter("Qwen3.6-35B-A3B-DFlash");
        other_width.n_embd = 4096;
        GgufHeaderFacts too_deep = drafter("Qwen3.6-35B-A3B-DFlash");
        too_deep.target_layer_max = target.n_block;
        check(companion_for(CompanionKind::Drafter, target, {{"/m/a.gguf", other_vocab}}).empty(),
              "drafter pairing: another vocabulary, the name matching, is no pairing");
        check(companion_for(CompanionKind::Drafter, target, {{"/m/a.gguf", other_count}}).empty(),
              "drafter pairing: another token count is none");
        check(companion_for(CompanionKind::Drafter, target, {{"/m/a.gguf", other_width}}).empty(),
              "drafter pairing: another hidden width is none");
        check(companion_for(CompanionKind::Drafter, target, {{"/m/a.gguf", too_deep}}).empty(),
              "drafter pairing: a layer read past the model's blocks is none");
        check(companion_for(CompanionKind::Drafter, target, {{"/m/a.gguf", other_width}, real}) == real.path,
              "drafter pairing: the one file that fits among others that do not");
        check(companion_for(CompanionKind::Drafter, target, {real, {"/m/b.gguf", drafter("DSpark")}}).empty(),
              "drafter pairing: two draft models that fit is the person's choice");
        GgufHeaderFacts no_vocab = target;
        no_vocab.n_vocab = 0;
        check(companion_for(CompanionKind::Drafter, no_vocab, {real}).empty(),
              "drafter pairing: a model without a vocabulary to check pairs none");
        // A prediction head in a file of its own: the same vocabulary and width, the same architecture.
        const CompanionFile head_file{"/m/head.gguf", head};
        check(companion_for(CompanionKind::DraftHead, target, {head_file, real}) == head_file.path,
              "head pairing: the file that is nothing but this model's prediction blocks");
        GgufHeaderFacts whole = target;
        whole.n_nextn = 1;
        check(companion_for(CompanionKind::DraftHead, whole, {head_file}).empty() &&
                  companion_fits(CompanionKind::DraftHead, whole, head),
              "head pairing: a model with its own head takes no file unasked, and may be given one");
        GgufHeaderFacts other_arch = head;
        other_arch.arch = "otherarch";
        GgufHeaderFacts other_head = head;
        other_head.vocab_hash = 0xbadull;
        check(companion_for(CompanionKind::DraftHead, target,
                            {{"/m/a.gguf", other_arch}, {"/m/b.gguf", other_head}, real})
                  .empty(),
              "head pairing: another architecture, another vocabulary or a draft model is none");
        check(companion_for(CompanionKind::Projector, model, {{"/m/draft.gguf", other}}).empty(),
              "pairing: a folder without a projector");
        check(name_key("Qwen3.6-35B-A3B") == "qwen3635ba3b" && name_key("Qwen3.6 35B A3B") == "qwen3635ba3b",
              "pairing: the name key keeps letters and digits only");
    }
    {
        ChatImage img;
        std::string err;
        check(image_from_data_url("data:image/jpeg;base64,/9j/4AAQ", img, err) && img.mime == "image/jpeg" &&
                  img.bytes.size() == 6 && (unsigned char) img.bytes[0] == 0xFF,
              "image part: a data URL gives the bytes and the type");
        check(!image_from_data_url("data:image/png,abc", img, err) && err.find("base64") != std::string::npos,
              "image part: a data URL that is not base64 is refused");
        check(!image_from_data_url("http://x/y.png", img, err) && err.find("fetches no URLs") != std::string::npos,
              "image part: an http URL is refused with the reason");
        check(!image_from_base64("image/png", "", img, err), "image part: an empty body is refused");
        std::string content = "see";
        place_images(content, 2);
        check(content == std::string("see\n") + image_marker() + "\n" + image_marker(),
              "image part: markers are placed one per image, on their own lines");
    }
    h = {};
    h.ok = true;
    h.arch = "dflash";
    h.type = "model";
    h.n_block = 5;
    h.reads_target = true;
    check(file_role(h) == FileRole::Draft, "role: a file that reads another model's layers is a draft");
    h.arch = "gemma4-assistant";
    h.reads_target = false;
    h.n_block = 4;
    h.n_nextn = 4;
    check(file_role(h) == FileRole::Draft, "role: a file of prediction heads and nothing else is a draft");
    h.arch = "glm4moe";
    h.n_block = 47;
    h.n_nextn = 1;
    check(file_role(h) == FileRole::Model, "role: a model with its own prediction head is a model");
    // The head cut out of its model with the model's block count kept (#931): its tensors start at the head.
    h.first_block = 46;
    check(file_role(h) == FileRole::Draft, "role: a file whose tensors are its prediction head's alone is a draft");
    h.split_count = 2;
    check(file_role(h) == FileRole::Model, "role: but a split's file is not judged by the blocks it holds");
    h.split_count = 0;
    h.first_block = 0;
    h.type.clear();
    check(file_role(h) == FileRole::Model, "role: and so is one with no general.type");
    h.n_block = 0;
    h.n_nextn = 0;
    check(file_role(h) == FileRole::Other, "role: no transformer blocks is no language model");
    h.n_block = 10;
    h.type = "adapter";
    check(file_role(h) == FileRole::Adapter && std::string(file_role_name(FileRole::Adapter)) == "adapter",
          "role: a LoRA adapter says so in general.type");
    h.type = "imatrix";
    check(file_role(h) == FileRole::Other && std::string(file_role_name(FileRole::Other)) == "other",
          "role: another file type is not a model");
    check(file_role_hint("mmproj-gemma-4-26B-A4B-it-Q8_0.gguf") == FileRole::Projector &&
              file_role_hint("sub/Model-MMPROJ-f16.gguf") == FileRole::Projector &&
              file_role_hint("mtp-gemma-4-26B-A4B-it-Q8_0.gguf") == FileRole::Draft &&
              file_role_hint("dflash-x-BF16.gguf") == FileRole::Draft &&
              file_role_hint("my-LoRA-F16.gguf") == FileRole::Adapter &&
              file_role_hint("Explorator-7B-Q4_0.gguf") == FileRole::Model &&
              file_role_hint("gemma-4-26B-A4B-it-Q4_0.gguf") == FileRole::Model,
          "role: a name only hints, for ordering a listing whose headers are unread");
}

// A repository as a person types it, what a listing holds, and the catalog entry a model becomes.
static void hf_tests() {
    HfRef r;
    std::string err;
    check(parse_hf_ref("ggml-org/gemma-4-26B-A4B-it-GGUF", r, err) && r.repo == "ggml-org/gemma-4-26B-A4B-it-GGUF" &&
              r.revision == "main" && r.file.empty(),
          "hf: an id is owner/name on main");
    check(parse_hf_ref("  https://huggingface.co/unsloth/Qwen3.8-Flash-Next-GGUF/tree/main/UD-IQ3_XXS ", r, err) &&
              r.repo == "unsloth/Qwen3.8-Flash-Next-GGUF" && r.revision == "main" && r.file.empty(),
          "hf: a tree URL names the repository and no file");
    check(parse_hf_ref("https://hf.co/a/b/resolve/v2/sub/model-Q4_0.gguf?download=true", r, err) && r.repo == "a/b" &&
              r.revision == "v2" && r.file == "sub/model-Q4_0.gguf",
          "hf: a resolve URL names the file, the revision, and drops the query");
    check(!parse_hf_ref("https://example.com/a/b", r, err), "hf: another host is refused");
    check(!parse_hf_ref("onlyowner", r, err), "hf: one segment is refused");
    check(!parse_hf_ref("a/b/blob/main/../x.gguf", r, err), "hf: a path that climbs is refused");
    check(!parse_hf_ref("a/b c", r, err), "hf: a space in the id is refused");
    check(!parse_hf_ref("a/b/resolve/main/x%2F..%2Fy.gguf", r, err), "hf: an escaped path is refused");

    check(quant_from_name("Qwen3.6-35B-A3B-Q4_K_M.gguf") == "Q4_K_M", "hf: quant Q4_K_M");
    check(quant_from_name("UD-IQ3_XXS/Qwen3.8-Flash-Next-UD-IQ3_XXS-00001-of-00003.gguf") == "UD-IQ3_XXS",
          "hf: quant with the unsloth prefix, off a shard name");
    check(quant_from_name("gemma-4-26B-A4B-it-BF16.gguf") == "BF16", "hf: quant BF16");
    check(quant_from_name("mmproj-gemma-4-26B-A4B-it.gguf").empty(), "hf: no quant token is empty");

    const json tree = json::parse(R"([
      {"type":"file","path":"README.md","size":467},
      {"type":"file","path":"Qwen3.6-35B-A3B-Q4_K_M.gguf","size":20419565568,
       "lfs":{"oid":"9f86d081884c7d659a2feaa0c55ad015a3bf4f1b2b0b822cd15d6c15b0f00a08","size":20419565568}},
      {"type":"file","path":"mmproj-Qwen3.6-35B-A3B-Q8_0.gguf","size":614194304},
      {"type":"file","path":"mtp-Qwen3.6-35B-A3B-Q8_0.gguf","size":4194304},
      {"type":"file","path":"Q2_K/big-Q2_K-00002-of-00003.gguf","size":200},
      {"type":"file","path":"Q2_K/big-Q2_K-00001-of-00003.gguf","size":100},
      {"type":"directory","path":"Q2_K"}
    ])");
    std::vector<HfModel> models;
    check(parse_hf_tree(tree, models, err) && models.size() == 4, "hf: a listing's gguf files, shards grouped");
    check(models.size() == 4 && models[0].role == "model" && models[1].role == "model" && models[2].role == "draft" &&
              models[3].role == "projector",
          "hf: what the names suggest are models come first, the companion files after them");
    check(models[0].name == "Q2_K/big-Q2_K-00001-of-00003.gguf" && models[0].count == 3 &&
              models[0].files.size() == 2 && !models[0].complete() && models[0].bytes == 300 &&
              models[0].files[0].bytes == 100,
          "hf: a split set is listed by its first shard, in shard order, with the shards it has");
    check(models[1].name == "Qwen3.6-35B-A3B-Q4_K_M.gguf" && models[1].quant == "Q4_K_M" && models[1].complete() &&
              models[1].bytes == 20419565568ull,
          "hf: a lone file is a complete model of one");
    // A set whose missing shard is kept once under another name, which its header declares.
    {
        const json shared = json::parse(R"([
          {"type":"file","path":"M-IQ3_XXS-00001-of-00002.gguf","size":1000},
          {"type":"file","path":"M-IQ2_S-00001-of-00002.gguf","size":900},
          {"type":"file","path":"ngram/M-ngram-BF16.gguf","size":400},
          {"type":"file","path":"ngram/M-ngram-Q8_0.gguf","size":200},
          {"type":"file","path":"mmproj-M-BF16.gguf","size":50}
        ])");
        std::vector<HfModel> ms;
        check(parse_hf_tree(shared, ms, err) && ms.size() == 5, "hf: shared shard listing parses");
        const std::vector<HfFile> cands = hf_stand_in_candidates(ms, 16);
        check(cands.size() == 3, "hf: with a set missing a shard, every lone file is a candidate");
        check(hf_stand_in_candidates(models, 16).size() == 3 &&
                  hf_stand_in_candidates(std::vector<HfModel>{models[1]}, 16).empty(),
              "hf: a listing with no incomplete set reads no header");
        std::vector<HfSplitPart> parts;
        for (const HfFile & f : cands)
            if (f.path.rfind("ngram/", 0) == 0) parts.push_back({f, 1, 2}); // the projector declares no split
        complete_split_sets(ms, parts, 8);
        std::vector<std::string> names;
        for (const HfModel & m : ms)
            names.push_back(m.name);
        check(ms.size() == 5 && std::find(names.begin(), names.end(), "ngram/M-ngram-BF16.gguf") == names.end(),
              "hf: each set completed both ways, the stand-ins no longer listed as models");
        const auto it = std::find_if(ms.begin(), ms.end(), [](const HfModel & m) {
            return m.name == "M-IQ3_XXS-00001-of-00002.gguf+ngram/M-ngram-Q8_0.gguf";
        });
        check(it != ms.end() && it->complete() && it->bytes == 1200 && it->files.size() == 2 &&
                  hf_file_name(it->files[1]) == "M-IQ3_XXS-00002-of-00002.gguf" && it->quant == "IQ3_XXS + Q8_0",
              "hf: the stand-in is saved as the missing shard");
        if (it != ms.end()) {
            const CatalogEntry ce = hf_catalog_entry("https://huggingface.co", r, *it);
            check(ce.title == "M-IQ3_XXS" && ce.files.size() == 2 &&
                      ce.files[0].name == "M-IQ3_XXS-00001-of-00002.gguf" &&
                      ce.files[1].name == "M-IQ3_XXS-00002-of-00002.gguf" &&
                      ce.files[1].url.find("/ngram/M-ngram-Q8_0.gguf") != std::string::npos,
                  "hf: its catalog entry downloads the stand-in under the shard's name");
        }
        std::vector<HfModel> other;
        parse_hf_tree(shared, other, err);
        complete_split_sets(other, {{cands[0], 2, 3}}, 8);
        check(other.size() == 5 && !other[0].complete(), "hf: a part of another split shape completes nothing");
    }
    // The projector downloaded with a model: the repository's, by the names in its listing.
    {
        const json vision = json::parse(R"([
          {"type":"file","path":"M-Q4_K_M.gguf","size":1000},
          {"type":"file","path":"big/M-Q8_0.gguf","size":2000},
          {"type":"file","path":"mmproj-F32.gguf","size":90},
          {"type":"file","path":"mmproj-F16.gguf","size":45},
          {"type":"file","path":"big/mmproj-BF16.gguf","size":46},
          {"type":"file","path":"other/mmproj-F16.gguf","size":5}
        ])");
        HfRef repo;
        parse_hf_ref("owner/M-GGUF", repo, err);
        std::vector<HfModel> ms;
        check(parse_hf_tree(vision, ms, err) && ms.size() == 6, "hf: a vision repository's listing");
        pair_projectors(repo, ms);
        const auto named = [](const std::vector<HfModel> & all, const std::string & name) {
            return *std::find_if(all.begin(), all.end(), [&](const HfModel & m) { return m.name == name; });
        };
        check(named(ms, "M-Q4_K_M.gguf").projector.path == "mmproj-F16.gguf",
              "hf: a model's projector is the smallest beside it, never one of a folder it is not in");
        check(named(ms, "big/M-Q8_0.gguf").projector.path == "big/mmproj-BF16.gguf",
              "hf: ...and the one in its own folder before one above");
        const CatalogEntry with = hf_catalog_entry("https://huggingface.co", repo, named(ms, "M-Q4_K_M.gguf"));
        check(with.files.size() == 2 && with.shards() == 1 && with.files[1].beside &&
                  with.files[1].name == "owner_M-GGUF-mmproj-F16.gguf" && with.files[1].bytes == 45,
              "hf: it is downloaded after the model, under its repository's name");
        const CatalogEntry alone = hf_catalog_entry("https://huggingface.co", repo, named(ms, "mmproj-F16.gguf"));
        check(alone.files.size() == 1 && alone.files[0].name == with.files[1].name,
              "hf: the projector downloaded on its own is the same file");
        // A repository of two models: each gets the projector that names it, whatever the sizes.
        const json two = json::parse(R"([
          {"type":"file","path":"Foo-9B-Q4_K_M.gguf","size":1000},
          {"type":"file","path":"Bar-2B-Q4_K_M.gguf","size":500},
          {"type":"file","path":"mmproj-Foo-9B-F16.gguf","size":80},
          {"type":"file","path":"Bar-2B-mmproj-F16.gguf","size":20}
        ])");
        parse_hf_tree(two, ms, err);
        pair_projectors(repo, ms);
        check(named(ms, "Foo-9B-Q4_K_M.gguf").projector.path == "mmproj-Foo-9B-F16.gguf" &&
                  named(ms, "Bar-2B-Q4_K_M.gguf").projector.path == "Bar-2B-mmproj-F16.gguf",
              "hf: of two models in one repository, each its own");
    }
    std::vector<HfModel> none;
    check(!parse_hf_tree(json{{"error", "Repository not found"}}, none, err) && err == "Repository not found" &&
              none.empty(),
          "hf: the site's error object is the reason, and the listing is empty");

    check(hf_tree_url("https://huggingface.co", r) == "https://huggingface.co/api/models/a/b/tree/v2?recursive=true",
          "hf: the listing URL");
    check(hf_search_url("https://huggingface.co", "gemma 4 26B/it", 20) ==
              "https://huggingface.co/api/"
              "models?search=gemma%204%2026B%2Fit&filter=gguf&sort=downloads&direction=-1&limit=20"
              "&expand%5B%5D=downloads&expand%5B%5D=likes&expand%5B%5D=lastModified&expand%5B%5D=gated",
          "hf: the search URL, the query percent-encoded and every field a hit carries asked for");
    std::vector<HfRepoHit> hits;
    check(parse_hf_search(json::parse(R"([
            {"id":"unsloth/gemma-4-26B-A4B-it-GGUF","downloads":886490,"likes":1224,"lastModified":"2026-10-01T00:00:00.000Z","gated":false},
            {"id":"google/gemma-4-26B-A4B-it-qat-q4_0-gguf","downloads":229421,"likes":194,"gated":"auto"},
            {"id":"bad id with spaces","downloads":1},
            {"downloads":5}
          ])"),
                          hits, err) &&
              hits.size() == 2 && hits[0].id == "unsloth/gemma-4-26B-A4B-it-GGUF" && hits[0].downloads == 886490 &&
              hits[0].likes == 1224 && !hits[0].gated && hits[1].gated && hits[0].modified.rfind("2026-10-01", 0) == 0,
          "hf: a search answer's repositories, a gated one marked, an invalid id and a nameless entry dropped");
    check(!parse_hf_search(json{{"error", "Bad request"}}, hits, err) && err == "Bad request",
          "hf: the site's search error");
    HfRef g;
    parse_hf_ref("ggml-org/gemma-4-26B-A4B-it-GGUF", g, err);
    const CatalogEntry e = hf_catalog_entry("https://huggingface.co", g, models[1]);
    check(e.id == "hf:ggml-org/gemma-4-26B-A4B-it-GGUF/Qwen3.6-35B-A3B-Q4_K_M.gguf" &&
              e.title == "Qwen3.6-35B-A3B-Q4_K_M" && e.quant == "Q4_K_M" && e.files.size() == 1 &&
              e.files[0].name == "Qwen3.6-35B-A3B-Q4_K_M.gguf" &&
              e.files[0].url == "https://huggingface.co/ggml-org/gemma-4-26B-A4B-it-GGUF/resolve/main/"
                                "Qwen3.6-35B-A3B-Q4_K_M.gguf?download=true" &&
              e.files[0].bytes == 20419565568ull && is_hf_catalog_id(e.id) &&
              e.files[0].sha256 == "9f86d081884c7d659a2feaa0c55ad015a3bf4f1b2b0b822cd15d6c15b0f00a08",
          "hf: the catalog entry a model becomes, with the LFS oid as the file's digest");
    check(models[0].files[0].sha256.empty(), "hf: a file the listing gives no oid for has no digest");
    const CatalogEntry split = hf_catalog_entry("https://mirror.example", g, models[0]);
    check(split.files.size() == 2 && split.files[1].name == "big-Q2_K-00002-of-00003.gguf" &&
              split.files[1].url == "https://mirror.example/ggml-org/gemma-4-26B-A4B-it-GGUF/resolve/main/Q2_K/"
                                    "big-Q2_K-00002-of-00003.gguf?download=true",
          "hf: shards keep their names and their folder in the URL, on the endpoint given");

    FitInputs in;
    in.file_bytes = 10ull << 30;
    in.disk_free = 4ull << 30;
    in.readable = true;
    in.is_moe = true;
    in.streamable = true;
    in.dense_bytes = 1ull << 30;
    in.token_cycle = 512ull << 20;
    in.budget = 6ull << 30;
    FitVerdict v = fit_verdict(in);
    check(!v.downloadable && v.disk.find("6144 MiB short") != std::string::npos && v.mode == "streams",
          "hf: a disk too small is the one thing that refuses the download, and says by how much");
    in.disk_free = 40ull << 30;
    in.present_bytes = 2ull << 30;
    v = fit_verdict(in);
    check(v.downloadable && v.disk.find("needs 8192 MiB") != std::string::npos &&
              v.memory.find("fits in the 6144 MiB") != std::string::npos,
          "hf: what is already on disk is not downloaded again, and the floor against the budget");
    in.budget = 1ull << 30;
    check(fit_verdict(in).memory.find("more than the 1024 MiB") != std::string::npos,
          "hf: a floor past the budget says so");
    // A per-layer table gathered by row can be most of the dense bytes; the plan leaves it mapped.
    in.dense_bytes = 31ull << 30;
    in.mapped_bytes = 27ull << 30;
    in.budget = 9ull << 30;
    v = fit_verdict(in);
    check(v.fit == "fits" && v.memory.find("4096 MiB stays resident") != std::string::npos &&
              v.memory.find("27648 MiB of tables") != std::string::npos,
          "hf: tables read a row at a time are not counted resident");
    in.mapped_bytes = 0;
    check(fit_verdict(in).fit == "will_not_fit", "hf: without them the same dense bytes do not fit");
    in.dense_bytes = 1ull << 30;
    in.budget = 1ull << 30;
    in.is_moe = false;
    in.streamable = false;
    check(fit_verdict(in).mode == "plain mmap", "hf: a dense model runs as plain mmap");
    in.is_moe = true;
    in.refusal = "layer 1 names {ffn_up_exps} where layer 0 names more";
    v = fit_verdict(in);
    check(v.mode == "plain mmap" && v.memory.find(in.refusal) != std::string::npos,
          "hf: a refused MoE carries the reason");
    in.readable = false;
    check(fit_verdict(in).mode == "not readable", "hf: an unreadable header is a fact, not a guess");

    in.readable = true;
    in.refusal.clear();
    in.role = "projector";
    v = fit_verdict(in);
    check(v.mode == "not a model" && v.downloadable && v.memory.find("beside the model") != std::string::npos,
          "hf: a projector is not a model to chat with, and is offered for download beside its model");
    // The engine pairs a draft file with its model by their headers and the plan weighs it (#931).
    in.role = "draft";
    v = fit_verdict(in);
    check(v.mode == "not a model" && v.downloadable && v.fit == "companion" &&
              v.memory.find("beside the model") != std::string::npos,
          "hf: a draft head or draft model is not a model to chat with, and is offered for download beside it");
    in.role = "other";
    check(fit_verdict(in).mode == "not a model", "hf: nor a file with no transformer blocks");
    in.role = "adapter";
    check(fit_verdict(in).fit == "companion" && fit_verdict(in).headline.find("LoRA") != std::string::npos,
          "hf: a LoRA adapter is said to be one, and may be downloaded");

    // The model loaded now is given back: loading this one unloads it first (#285). The figures are
    // the measured case: 450 MiB free with a session holding ~8.6 GB, 9323 MiB once it was unloaded.
    in.role = "model";
    in.is_moe = true;
    in.streamable = true;
    in.disk_free = 40ull << 30;
    in.file_bytes = 14ull << 30;
    in.dense_bytes = 2ull << 30;
    in.token_cycle = 600ull << 20;
    in.budget = 450ull << 20;
    v = fit_verdict(in);
    check(v.memory.find("more than the 450 MiB") != std::string::npos && v.budget == (450ull << 20),
          "hf: with nothing loaded, the budget is what is free now");
    in.session_model = "Qwen3.6-35B-A3B-Q4_K_M.gguf";
    v = fit_verdict(in);
    check(v.budget == (450ull << 20) &&
              v.memory.find("measured with Qwen3.6-35B-A3B-Q4_K_M.gguf loaded") != std::string::npos,
          "hf: a session with no ledger cannot be given back, and the verdict says the figure is with it loaded");
    in.session_held = 8873ull << 20;
    v = fit_verdict(in);
    check(v.budget == (9323ull << 20) && v.memory.find("fits in the 9323 MiB") != std::string::npos &&
              v.memory.find("8873 MiB of it held now by Qwen3.6-35B-A3B-Q4_K_M.gguf") != std::string::npos,
          "hf: the session's ledger is given back, and the verdict says how much and by whom");
    in.memory_total = 8ull << 30;
    check(fit_verdict(in).budget == (8ull << 30), "hf: never more than the machine has");
    in.is_moe = false;
    in.streamable = false;
    check(fit_verdict(in).memory.find("held now by") != std::string::npos,
          "hf: a dense model's verdict is given the same budget");

    // The verdict's code and headline, which a UI shows and colours by without a threshold of its own.
    FitInputs f;
    f.file_bytes = 10ull << 30;
    f.disk_free = 40ull << 30;
    f.readable = f.is_moe = f.streamable = true;
    f.dense_bytes = 1ull << 30;
    f.token_cycle = 512ull << 20;
    f.budget = 6ull << 30;
    check(fit_verdict(f).fit == "fits" && !fit_verdict(f).headline.empty(), "hf: a floor under the budget fits");
    f.budget = 1ull << 30;
    check(fit_verdict(f).fit == "will_not_fit", "hf: a floor past the budget will not fit");
    f.budget = 0;
    check(fit_verdict(f).fit == "unknown" && fit_verdict(f).headline.find("could not be read") != std::string::npos,
          "hf: an unknown budget is no fit claimed: the code is unknown, the headline says why");
    f.streamable = false;
    check(fit_verdict(f).fit == "no_streaming", "hf: a MoE this build does not stream runs without streaming");
    f.is_moe = false;
    check(fit_verdict(f).fit == "no_streaming", "hf: so does a dense model");
    f.disk_free = 1ull << 30;
    check(fit_verdict(f).fit == "no_disk" && !fit_verdict(f).downloadable, "hf: a disk too small comes first");
    f.role = "other";
    check(fit_verdict(f).fit == "not_a_model", "hf: but a file that is no model says that first");
    f.role = "draft";
    check(fit_verdict(f).fit == "no_disk", "hf: a companion the disk cannot take says the disk");

    // The same answer for a person: a sentence with no engine term, and the tone a UI colours it by.
    const auto plain = [](const FitVerdict & w) {
        for (const char * term : {"stream", "flash", "mmap", "resident", "expert", "MiB", "process"})
            if (w.summary.find(term) != std::string::npos) return false;
        return !w.summary.empty();
    };
    FitInputs s;
    s.file_bytes = 10ull << 30;
    s.disk_free = 40ull << 30;
    s.readable = s.is_moe = s.streamable = true;
    s.dense_bytes = 1ull << 30;
    s.token_cycle = 512ull << 20;
    s.budget = 6ull << 30;
    v = fit_verdict(s);
    check(v.tone == "ok" && plain(v) && v.summary.find("larger than the memory free now") != std::string::npos,
          "summary: a model that streams runs here, and is said to read what it needs from storage");
    s.budget = 12ull << 30;
    check(fit_verdict(s).tone == "ok" && fit_verdict(s).summary.find("within the memory") != std::string::npos,
          "summary: one that is smaller than what is free is said to be within it");
    s.budget = 1ull << 30;
    check(fit_verdict(s).tone == "err" && plain(fit_verdict(s)),
          "summary: a floor past the budget is too large, in red");
    s.budget = 0;
    check(fit_verdict(s).tone.empty() && plain(fit_verdict(s)), "summary: an unknown budget claims no tone");
    s.is_moe = s.streamable = false;
    s.budget = 12ull << 30;
    check(fit_verdict(s).tone == "ok" && fit_verdict(s).summary.find("whole in memory") != std::string::npos,
          "summary: a dense model that fits what is free is the fastest");
    s.budget = 4ull << 30;
    check(fit_verdict(s).tone == "warn" && plain(fit_verdict(s)),
          "summary: a dense model past it is slow, and said so");
    s.disk_free = 1ull << 30;
    check(fit_verdict(s).tone == "err" && fit_verdict(s).summary.find("storage") != std::string::npos,
          "summary: a disk too small comes first here too");
    s.readable = false;
    s.disk_free = 40ull << 30;
    check(fit_verdict(s).tone.empty() && plain(fit_verdict(s)), "summary: an unreadable header claims nothing");
    f.readable = false;
    check(fit_verdict(f).fit == "no_disk", "hf: an unreadable file on a full disk is still refused for the disk");
    f.disk_free = 40ull << 30;
    check(fit_verdict(f).fit == "unknown", "hf: and with room, it is unknown");
}

// A synthetic machine and plan: the view is pure, so it is driven with the facts alone.
static ComputeDevice device(const char * name, bool cpu = false) {
    ComputeDevice d;
    d.name = name;
    d.is_cpu = cpu;
    return d;
}

static const json * device_named(const json & view, const std::string & name) {
    for (const json & d : view["devices"])
        if (d.value("name", "") == name) return &d;
    return nullptr;
}

static void plan_view_tests() {
    {
        // Which held plan answers a read with a model loaded: the load's own while nothing was
        // measured after it; the last measured for the same model only when a held one was asked
        // for; nothing for another model, or with nothing held.
        PlanRead r;
        r.model = "/m/a.gguf";
        check(held_plan(r) == HeldPlan::None, "held plan: nothing held, nothing answers");
        r.load_model = "/m/a.gguf";
        r.load_seq = 1;
        r.last_model = "/m/a.gguf";
        r.last_seq = 1;
        check(held_plan(r) == HeldPlan::Runs, "held plan: the load's plan, which is the last measured");
        r.want_cached = true;
        check(held_plan(r) == HeldPlan::Runs, "held plan: the same when a held one is asked for");
        r.last_seq = 2;
        check(held_plan(r) == HeldPlan::Last, "held plan: a measurement after the load is the last one");
        r.want_cached = false;
        check(held_plan(r) == HeldPlan::None, "held plan: ...but only when a held one was asked for");
        r.want_cached = true;
        r.last_model = "/m/b.gguf";
        check(held_plan(r) == HeldPlan::None, "held plan: a plan for another model does not answer");
        r.last_seq = 0;
        r.last_model.clear();
        check(held_plan(r) == HeldPlan::Runs, "held plan: the load's plan with no measurement held");
        r.model = "/m/b.gguf";
        check(held_plan(r) == HeldPlan::None, "held plan: the load's plan for another model does not");
    }
    // A phone: the NPU is armed for the prompt, a GPU is slower, another gave the wrong results,
    // one did not survive its probe, and the device slots take turns with the cache.
    HardwareProfile hw;
    hw.backends_looked = true;
    hw.backends_placeable = 3;
    hw.host_wide_matmul_gibs = 30;
    hw.host_bandwidth_gibs = 30;
    hw.devices.push_back(device("CPU", true));
    ComputeDevice npu = device("NPU0");
    npu.wide_matmul_gibs = 1200;
    npu.wide_identity_ok = Tri::Yes;
    hw.devices.push_back(npu);
    ComputeDevice gpu = device("GPU0");
    gpu.wide_matmul_gibs = 180;
    gpu.wide_identity_ok = Tri::Yes;
    hw.devices.push_back(gpu);
    ComputeDevice wrong = device("GPU1");
    wrong.wide_matmul_gibs = 300;
    wrong.wide_identity_ok = Tri::No;
    hw.devices.push_back(wrong);
    ComputeDevice dead = device("GPU2");
    dead.usable = Tri::No;
    dead.unusable_reason = "the probe ended without an answer";
    hw.devices.push_back(dead);
    Plan plan;
    plan.regime = Regime::ExpertsStream;
    plan.config.prefill.device = "NPU0";
    plan.allocation.cache_bytes = 2ull << 30;
    plan.allocation.seconds_per_token = 0.3;
    plan.allocation.seconds_worst_case = 1.2;
    plan.allocation.cache_hit_credited = 0.2;
    plan.allocation.ledger.holdable_cap = 5ull << 30;
    plan.allocation.ledger.rows = {{LedgerKind::Dense, "dense", 1ull << 30, true, false},
                                   {LedgerKind::ExpertCache, "expert cache", 2ull << 30, true, false},
                                   {LedgerKind::DeviceSlots, "device slots", 1ull << 29, true, true}};
    json v = plan_view(hw, plan);
    check(v["summary"]["sentence"] == "Experts stream from flash, with a 2.0 GiB cache.", "plan view: the sentence");
    check(v["summary"]["lanes"][0]["on"] == json::array({"NPU0"}) && v["summary"]["lanes"][0]["label"] == "Prompt",
          "plan view: the prompt lane names the armed device");
    check(v["summary"]["lanes"][1]["on"] == json::array({"CPU"}), "plan view: tokens stay on the host");
    check(v["predicted"]["s_per_token"] == 0.3 && v["predicted"]["cache_hit_pct"] == 20.0 &&
              v["predicted"]["s_per_token_worst"] == 1.2,
          "plan view: the prediction the CLI prints, its credited hits and its bound");
    const json * c = device_named(v, "CPU");
    check(c && (*c)["uses"] == json::array({"tokens"}) && (*c)["badge"] == "Tokens" &&
              (*c)["rate_text"] == "The reference",
          "plan view: the host decodes, the prompt went to a device");
    const json * n = device_named(v, "NPU0");
    check(n && (*n)["status"] == "used" && (*n)["badge"] == "Prompt" && (*n)["rate_text"] == "40x the host on a prompt",
          "plan view: the armed device, with its rate");
    const json * g = device_named(v, "GPU0");
    check(g && (*g)["status"] == "unused" && (*g)["badge"] == "Not used" &&
              (*g)["why"].get<std::string>().find("NPU0") != std::string::npos,
          "plan view: a slower device says which one was armed");
    const json * w = device_named(v, "GPU1");
    check(w && (*w)["status"] == "refused" && (*w)["badge"] == "Wrong results", "plan view: wrong results refuse");
    const json * d = device_named(v, "GPU2");
    check(d && (*d)["status"] == "unusable" && (*d)["why"] == "the probe ended without an answer",
          "plan view: a device that died says why");
    check(v["devices_none"] == "" && v["devices_none_text"] == "", "plan view: devices, so no none line");
    const json & pools = v["memory"]["pools"];
    check(pools.size() == 1 && pools[0]["label"] == "This process" && pools[0]["rows"].size() == 3 &&
              pools[0]["rows"][1]["label"] == "Expert cache" && pools[0]["rows"][2]["in_turn"] == true,
          "plan view: one pool, the ledger rows worded, the slots in turn");
    check(pools[0]["lockable_cap_known"] == true && pools[0]["cache_lock_unverified"] == false,
          "plan view: a measured lock ceiling retains its known status");
    Plan unknown_lock = plan;
    unknown_lock.allocation.ledger.lockable_cap_known = false;
    unknown_lock.allocation.cache_lock_unverified = true;
    const json uncertain_memory = plan_view(hw, unknown_lock)["memory"]["pools"][0];
    check(uncertain_memory["lockable_cap_known"] == false && uncertain_memory["cache_lock_unverified"] == true &&
              uncertain_memory["cap_bytes"] == pools[0]["cap_bytes"],
          "plan view: an unmeasured lock ceiling and pending grant stay distinct from process capacity");

    // The same view on a desktop whose card holds layers in memory of its own: a second pool, and
    // the card on the tokens lane beside the host.
    HardwareProfile desk;
    desk.backends_looked = true;
    desk.devices.push_back(device("CPU", true));
    ComputeDevice card = device("CUDA0");
    card.shares_host_memory = Tri::No;
    card.memory_total = 12ull << 30;
    desk.devices.push_back(card);
    Plan dp;
    dp.regime = Regime::ExpertsStream;
    dp.placement.fitted = true;
    dp.placement.device_bytes = 9ull << 30;
    dp.placement.device_compute_bytes = 1ull << 30;
    dp.placement.projected_devices = {"CUDA0"};
    dp.placement.projected_compute_bytes = {1ull << 30};
    v = plan_view(desk, dp);
    check(v["memory"]["pools"].size() == 2 && v["memory"]["pools"][1]["name"] == "CUDA0" &&
              v["memory"]["pools"][1]["rows"][0]["bytes"] == (8ull << 30) &&
              v["memory"]["pools"][1]["estimated"] == false,
          "plan view: a device's own memory is its own pool");
    check(v["summary"]["lanes"][1]["on"] == json::array({"CPU", "CUDA0"}), "plan view: layers put the card on tokens");
    // A prompt's wide matmuls go to the card that holds layers, the host's weights copied over for the
    // pass: the prompt lane says so, as the session loads (offloads_wide_matmuls).
    check(v["summary"]["lanes"][0]["on"] == json::array({"CUDA0"}) &&
              (*device_named(v, "CUDA0"))["badge"] == "Layers, prompt and tokens" &&
              (*device_named(v, "CPU"))["badge"] == "Tokens",
          "plan view: layers on a card put the prompt there too");
    Plan overlapped = dp; // a run that gives the offload up keeps the prompt on the host
    overlapped.config.moe.enabled = true;
    overlapped.config.moe.overlap = true;
    overlapped.config.n_gpu_layers = 12;
    const json ov = plan_view(desk, overlapped);
    check(ov["summary"]["lanes"][0]["on"] == json::array({"CPU"}) &&
              (*device_named(ov, "CUDA0"))["badge"] == "Layers and tokens",
          "plan view: under overlap the prompt stays on the host");
    dp.placement.shared_memory_placement = true;
    v = plan_view(desk, dp);
    check(v["memory"]["pools"].size() == 1, "plan view: a declined placement holds nothing on the device");

    // A laptop whose GPU reads its own memory, the whole model moved there by the shared-device
    // decision: the GPU runs the prompt and the tokens, the host neither.
    HardwareProfile lap;
    lap.backends_looked = true;
    lap.devices.push_back(device("CPU", true));
    ComputeDevice igpu = device("Vulkan0");
    igpu.shares_host_memory = Tri::Yes;
    lap.devices.push_back(igpu);
    Plan sp;
    sp.regime = Regime::Fits;
    sp.placement.shared_memory_placement = true;
    sp.config.n_gpu_layers = 49;
    sp.config.device_split = {{"Vulkan0", 49}};
    const json sv = plan_view(lap, sp);
    check(sv["summary"]["lanes"][0]["on"] == json::array({"Vulkan0"}) &&
              sv["summary"]["lanes"][1]["on"] == json::array({"Vulkan0"}),
          "plan view: a model moved onto a shared-memory GPU runs its prompt and tokens there");
    check((*device_named(sv, "Vulkan0"))["badge"] == "Layers, prompt and tokens" &&
              (*device_named(sv, "CPU"))["badge"] == "Not used",
          "plan view: the GPU's row says it runs the model, the host's that it does not");
    sp.config.n_gpu_layers = 0;
    sp.config.device_split.clear();
    const json kept = plan_view(lap, sp);
    check(kept["summary"]["lanes"][1]["on"] == json::array({"CPU"}) &&
              (*device_named(kept, "Vulkan0"))["badge"] == "Not used",
          "plan view: on the cores, the shared-memory GPU is not used");

    // A device expert cache is one total: on several cards the row says so and the brief gives each
    // card's share, by its layers; on one card the value already says it all.
    HardwareProfile trio = desk;
    for (const char * name : {"CUDA1", "CUDA2"}) {
        ComputeDevice more = card;
        more.name = name;
        trio.devices.push_back(more);
    }
    Plan cp;
    cp.config.moe.device_cache_mb = 20480;
    cp.config.device_split = {{"CUDA0", 24}, {"CUDA1", 12}, {"CUDA2", 12}};
    const auto cache_row = [&](const Plan & p) {
        json ds = json::array({{{"knob", "cache-mb"}, {"brief", "a"}}, {{"knob", "device-cache-mb"}, {"brief", "b."}}});
        name_cache_cards(ds, trio, p);
        check(!ds[0].contains("now_text"), "plan view: the RAM cache's row is left alone");
        return ds[1];
    };
    const json shared_cache = cache_row(cp);
    const std::string shares = shared_cache.value("brief", "");
    check(shared_cache.value("now_text", "") == "20.0 GiB over 3 devices" &&
              shares.find("10.0 GiB") != std::string::npos && shares.find("5.0 GiB") != std::string::npos,
          "plan view: a cache over three cards says its total and each card's share");
    cp.config.device_split = {{"CUDA0", 48}, {"CUDA1", 0}};
    check(!cache_row(cp).contains("now_text"), "plan view: one card's cache needs no share");
    cp.config.device_split = {{"CUDA0", 24}, {"CUDA1", 24}};
    cp.config.moe.device_cache_mb = 0;
    check(!cache_row(cp).contains("now_text"), "plan view: no cache, no shares");

    // What a UI shows in the open: all the plan changed, decided on or kept for the person, at any
    // level but debug, in the table's order; a note is no setting.
    const json settled =
        settled_keys(json{{"device-cache-read-ahead", 10}, {"device-cache-mb", 736}, {"tensor-overrides", "x"}},
                     json::array({{{"knob", "cache-mb"}, {"group", "kept"}}, {{"knob", "regime"}, {"group", "notes"}}}),
                     {"io-two-wave"});
    const std::set<std::string> open(settled.begin(), settled.end());
    check(open == std::set<std::string>{"device-cache-read-ahead", "device-cache-mb", "cache-mb", "io-two-wave"},
          "plan view: what the plan settled is shown, the debug rows and the notes are not");

    // The cores alone: three answers to "no device", kept apart.
    HardwareProfile cpu;
    cpu.devices.push_back(device("CPU", true));
    check(plan_view(cpu, Plan{})["devices_none"] == "not_probed", "plan view: nobody looked");
    cpu.backends_looked = true;
    check(plan_view(cpu, Plan{})["devices_none"] == "build", "plan view: the build carries no backend");
    cpu.backends_placeable = 1;
    json cv = plan_view(cpu, Plan{});
    check(cv["devices_none"] == "machine" && !cv["devices_none_text"].get<std::string>().empty(),
          "plan view: a backend found nothing here");
    check(plan_view(cpu, Plan{})["summary"]["sentence"] == "The model could not be read.",
          "plan view: an unread model says so");

    // Decisions: who decided, and what.
    Decision dec{"cache-mb", "2048", Source::Measured, "r"};
    json dj = decision_json(dec);
    check(dj["group"] == "set" && !dj["label"].get<std::string>().empty(), "plan view: a decided setting, labelled");
    dec.source = Source::Operator;
    check(decision_json(dec)["group"] == "kept", "plan view: the person's value is kept");
    dec.source = Source::Unprobed;
    check(decision_json(dec)["group"] == "kept", "plan view: an unmeasured value is kept");
    {
        // Measured against predicted, worded once for every UI: a percentage while the two are
        // within 2x, a ratio once they are further apart, and an expected rate never rounded to 0.0.
        const json close = speed_check(0.302, 0.24);
        check(close["badge"] == "+26%" && close["against"] == "against the 3.3 expected" && close["tone"] == "ok",
              "speed check: close reads as a percentage");
        const json behind = speed_check(0.25, 0.3);
        check(behind["badge"] == "-17%" && behind["tone"] == "warn", "speed check: behind the plan warns");
        // Measured on a phone: 1.7 tok/s against a prediction of ~0.02, once shown as "+8314%".
        const json fast = speed_check(49.5, 0.588);
        check(fast["badge"] == "84x" && fast["against"] == "the 0.020 expected" && fast["tone"] == "ok",
              "speed check: far ahead reads as a ratio");
        const json slow = speed_check(0.25, 0.8);
        check(slow["badge"] == "0.31x" && slow["against"] == "the 4.0 expected" && slow["tone"] == "warn",
              "speed check: far behind reads as a ratio");
        check(speed_check(0.25, 0.5)["badge"] == "0.50x" && speed_check(1.0, 0.5)["badge"] == "2.0x",
              "speed check: 2x apart is a ratio");
        check(speed_check(0, 0.5).is_null() && speed_check(0.5, 0).is_null(), "speed check: none without both");
        check(decode_rate_text(1.7) == "1.7" && decode_rate_text(0.0202) == "0.020" &&
                  decode_rate_text(0.0049) == "0.0049" && decode_rate_text(0) == "-",
              "speed check: a rate as a person reads it");
    }
    check(value_text(Decision{"cache-mb", "4737", Source::Derived, "r", "b"}) == "4.6 GiB" &&
              value_text(Decision{"dense-weights", "pinned", Source::Derived, "r", "b"}) == "pinned in memory" &&
              value_text(Decision{"o-direct", "true", Source::Measured, "r", "b"}) == "on" &&
              value_text(Decision{"memory-ledger", "7265 MiB", Source::Derived, "r", "b"}) == "7.1 GiB" &&
              value_text(Decision{"regime", "experts-stream", Source::Derived, "r", "b"}) == "experts stream" &&
              value_text(Decision{"shared-memory", "-", Source::Derived, "r", "b"}).empty() &&
              value_text(Decision{"ubatch", "0", Source::Derived, "r", "b"}) ==
                  "as wide as the context, up to " + std::to_string(RunConfig::ubatch_auto_max),
          "plan view: a value as a person reads it");
    check(decision_json(Decision{"storage-rate", "6.3 GiB/s", Source::Derived, "r", "b"})["group"] == "notes",
          "plan view: a cost model's note is a note");
    check(decision_json(Decision{"regime", "experts-stream", Source::Derived, "r"})["label"] == "Streaming mode",
          "plan view: a note is titled by its topic");
    check(decision_json(Decision{"some-new-topic", "-", Source::Derived, "r"})["label"] == "Some new topic",
          "plan view: a topic it does not know is titled from its key");
    check(decision_json(Decision{"regime", "-", Source::Derived, "the reason"})["brief"] == "the reason",
          "plan view: a decision without a brief shows its reason");

    // A real plan, through the wire form: every line says itself in one sentence, and every note has a
    // name to be read under.
    {
        ModelProfile m;
        m.arch = "qwen3moe";
        m.is_moe = m.ok = true;
        m.n_layer = m.n_moe_layer = 48;
        m.n_expert = 256;
        m.n_expert_used = 8;
        m.n_expert_projections = 3;
        m.expert_slice_bytes = 530432;
        m.token_cycle_bytes = 48ull * 8 * 3 * 530432;
        m.file_bytes = 21ull << 30;
        m.expert_bytes = 18ull << 30;
        m.dense_bytes = 3ull << 30;
        m.largest_dense_tensor = 243ull << 20;
        m.group(WeightGroup::Attention) = {1400ull << 20, 1400ull << 20, false, false};
        m.group(WeightGroup::Output) = {700ull << 20, 700ull << 20, false, false};
        m.group(WeightGroup::Experts) = {18ull << 30, m.token_cycle_bytes, false, true};
        HardwareProfile h;
        h.residency_budget = 12ull << 30;
        h.memory_total = 16ull << 30;
        h.anon_overflow = Overflow::Compress;
        h.host_bandwidth_gibs = 60;
        h.storage.direct_ok = Tri::Yes;
        h.storage.refault_mibs = 40;
        h.storage.rate_curve = {{576u << 10, 1, 1600.0}, {576u << 10, 4, 6400.0}};
        h.devices.push_back(device("CPU", true));
        ComputeDevice gpu = device("GPU0");
        gpu.shares_host_memory = Tri::Yes;
        h.devices.push_back(gpu);
        const Plan p = plan_run(RunConfig{}, h, m, PlanRequest{});
        bool briefs = !p.decisions.empty(), labels = true, any_note = false;
        std::string bad;
        for (const Decision & d : p.decisions) {
            const json j = decision_json(d);
            const std::string brief = j["brief"];
            if (d.brief.empty() || brief.size() > 120) briefs = false, bad += d.knob + " ";
            if (j["group"] == "notes") {
                any_note = true;
                if (j["label"].get<std::string>().empty()) labels = false, bad += d.knob + " ";
            }
        }
        check(briefs, "plan view: every decision of a plan has a brief of one line" + (bad.empty() ? "" : ": " + bad));
        check(any_note && labels, "plan view: every note of a plan has a label" + (bad.empty() ? "" : ": " + bad));
    }
    check(plan_step_label("rules") == "Decisions" && plan_step_label("future") == "Future",
          "plan view: stage words, and a stage it does not know");
}

// The shipped catalog names each file at a commit, never at a branch: a branch moves when its
// owner uploads again, and the catalog's size and SHA-256 then refuse the new file at the end of a
// download, on every release already out (#663). A commit's file never changes, so its size and
// digest stay true.
static void catalog_tests() {
    std::ifstream in(BMOE_CATALOG_PATH);
    json cat;
    try {
        cat = json::parse(in);
    } catch (const std::exception & e) {
        check(false, std::string("catalog: models.json parses: ") + e.what());
        return;
    }
    const auto is_commit = [](const std::string & s) {
        return s.size() == 40 &&
               std::all_of(s.begin(), s.end(), [](char c) { return (c >= '0' && c <= '9') || (c >= 'a' && c <= 'f'); });
    };
    std::string bad;
    size_t files = 0;
    for (const auto & m : cat.value("models", json::array())) {
        for (const auto & f : m.value("files", json::array())) {
            ++files;
            const std::string url = f.value("url", "");
            static const std::string mark = "/resolve/";
            const size_t at = url.find(mark);
            const size_t end = at == std::string::npos ? at : url.find('/', at + mark.size());
            const std::string rev =
                end == std::string::npos ? "" : url.substr(at + mark.size(), end - at - mark.size());
            if (!is_commit(rev) || f.value("sha256", "").size() != 64) bad += " " + f.value("name", "?");
        }
    }
    check(files > 0 && bad.empty(), "catalog: every file is named at a commit and carries its SHA-256" +
                                        (bad.empty() ? std::string() : ":" + bad));
}

static void download_tests() {
    namespace fs = std::filesystem;
    check(is_transient_curl_exit(18) && is_transient_curl_exit(56) && is_transient_curl_exit(7) &&
              is_transient_curl_exit(28),
          "downloads: a short body, a reset, a refused connection and a stall are retried");
    check(!is_transient_curl_exit(0) && !is_transient_curl_exit(22) && !is_transient_curl_exit(23) &&
              !is_transient_curl_exit(33),
          "downloads: an HTTP error, a write error (full disk) and a refused range are not");
    check(download_retry_delay(1) == k_download_retry_first_delay &&
              download_retry_delay(2) == 2 * k_download_retry_first_delay,
          "downloads: the wait doubles after each failed attempt");
    check(download_retry_delay(1000) == k_download_retry_max_delay, "downloads: and stops at its cap");
    bool rising = true;
    for (int i = 2; i <= k_download_max_attempts; ++i)
        rising = rising && download_retry_delay(i) >= download_retry_delay(i - 1);
    check(rising, "downloads: never shorter than the one before");

    check(bytes_still_needed(47, 33) == 14 && bytes_still_needed(10, 12) == 0,
          "downloads: a resume needs only what the partial file lacks");
    check(free_space_refusal(14'000'000'000ull, 20'000'000'000ull).empty(),
          "downloads: 14 GB still to fetch fits in 20 GB free, whatever the whole model weighs");
    const std::string no = free_space_refusal(14'000'000'000ull, 3'000'000'000ull);
    check(no == "needs 14.0 GB more, only 3.0 GB free", "downloads: and a disk too small says by how much: " + no);
    check(free_space_refusal(14'000'000'000ull, 0).empty(), "downloads: unknown free space refuses nothing");

    const fs::path dir = fs::temp_directory_path() / ("bmoe-dl-test-" + std::to_string(std::rand()));
    const fs::path models = dir / "models";
    fs::create_directories(models);
    const auto write = [](const fs::path & p, const char * s) {
        std::FILE * f = std::fopen(p.u8string().c_str(), "wb");
        if (!f) return;
        std::fputs(s, f);
        std::fclose(f);
    };
    std::string out;
    check(partial_file_path(models.u8string(), "m.gguf", out) && fs::u8path(out) == models / "m.gguf.part",
          "downloads: a file's partial is <name>.part in the models folder");
    for (const char * bad : {"../m.gguf", "a/b.gguf", "a\\b.gguf", "..", ".", "", "C:m.gguf"})
        check(!partial_file_path(models.u8string(), bad, out),
              std::string("downloads: '") + bad + "' names no partial");

    check(is_plain_file_name("m-00001-of-00003.gguf") && !is_plain_file_name("../m.gguf") &&
              !is_plain_file_name("sub/m.gguf") && !is_plain_file_name("..") && !is_plain_file_name("") &&
              !is_plain_file_name(std::string("m\0.gguf", 7)),
          "downloads: a catalog file name is a bare name or nothing");
    const std::string url = "https://huggingface.co/a/b/resolve/main/m.gguf";
    const std::string hf = "https://huggingface.co";
    check(catalog_file_refusal("m.gguf", url, "", hf).empty() &&
              catalog_file_refusal("m.gguf", url, std::string(64, 'a'), hf).empty(),
          "downloads: a plain name with an https URL is offered, with or without a digest");
    check(!catalog_file_refusal("../m.gguf", url, "", hf).empty() &&
              !catalog_file_refusal("C:m.gguf", url, "", hf).empty(),
          "downloads: a catalog row whose name leaves the models folder is refused at load");
    check(!catalog_file_refusal("m.gguf", "-o/etc/passwd", "", hf).empty() &&
              !catalog_file_refusal("m.gguf", "file:///etc/passwd", "", hf).empty(),
          "downloads: a URL that is not http(s), or reads as an option, is refused");
    check(!catalog_file_refusal("m.gguf", url, "abc", hf).empty() &&
              !catalog_file_refusal("m.gguf", url, std::string(64, 'G'), hf).empty(),
          "downloads: a digest that is not 64 hex digits is refused");
    const std::string mirror = "http://mirror.lan";
    check(curl_protocols(url, hf) == "=https" && curl_protocols(url, mirror) == "=https" &&
              curl_protocols("ftp://x", mirror).empty(),
          "downloads: https stays https on every redirect, whatever the endpoint");
    check(curl_protocols("http://mirror.lan/a/b/resolve/main/m.gguf", mirror) == "=http,https",
          "downloads: plain http is let through under the http mirror the operator named");
    check(curl_protocols("http://huggingface.co/a/b/resolve/main/m.gguf", hf).empty() &&
              curl_protocols("http://mirror.lan/x", hf).empty() &&
              curl_protocols("http://mirror.lan.example.com/x", mirror).empty() &&
              curl_protocols("http://mirror.lan@elsewhere/x", mirror).empty() &&
              curl_protocols("http://mirror.lan", mirror).empty(),
          "downloads: any other http URL is refused, a lookalike host or a userinfo trick included");
    check(!catalog_file_refusal("m.gguf", "http://elsewhere/m.gguf", "", mirror).empty() &&
              catalog_file_refusal("m.gguf", "http://mirror.lan/a/b/resolve/main/m.gguf", "", mirror).empty() &&
              !catalog_file_refusal("m.gguf", "http://mirror.lan/a/b/resolve/main/m.gguf", "", hf).empty(),
          "downloads: a catalog row over http is offered only under the http mirror the server was given");

    check(Sha256().hex_digest() == "e3b0c44298fc1c149afbf4c8996fb92427ae41e4649b934ca495991b7852b855",
          "sha256: the empty input");
    Sha256 abc;
    abc.update("abc", 3);
    check(abc.hex_digest() == "ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad", "sha256: \"abc\"");
    Sha256 two_blocks;
    const std::string nist = "abcdbcdecdefdefgefghfghighijhijkijkljklmklmnlmnomnopnopq";
    two_blocks.update(nist.data(), 10);
    two_blocks.update(nist.data() + 10, nist.size() - 10);
    check(two_blocks.hex_digest() == "248d6a61d20638b8e5c026930c3e6039a33ce45964ff2167f6ecedd419db06c1",
          "sha256: a two-block input fed in pieces");
    Sha256 million;
    const std::string as(1000, 'a');
    for (int i = 0; i < 1000; ++i)
        million.update(as.data(), as.size());
    check(million.hex_digest() == "cdc76e5c9914fb9281a1c7e284d73e67f1809a48a497200e046d39ccc7112cd0",
          "sha256: a million 'a's");

    write(models / "a.gguf.part", "12345");
    write(models / "b.gguf.part", "678");
    write(models / "a.gguf", "whole");
    write(dir / "outside.part", "keep");
    uint64_t freed = 0;
    std::string err;
    check(delete_partial_files(models.u8string(), {"a.gguf", "b.gguf", "absent.gguf"}, freed, err) && freed == 8 &&
              !fs::exists(models / "a.gguf.part") && !fs::exists(models / "b.gguf.part"),
          "downloads: deleting a partial download removes its .part files, a missing one included");
    check(fs::exists(models / "a.gguf"), "downloads: and never the finished file beside them");
    check(!delete_partial_files(models.u8string(), {"../outside"}, freed, err) && !err.empty() &&
              fs::exists(dir / "outside.part"),
          "downloads: a name that walks out of the models folder deletes nothing");
    write(models / "ok.gguf.part", "x");
    check(!delete_partial_files(models.u8string(), {"ok.gguf", "../outside"}, freed, err) &&
              fs::exists(models / "ok.gguf.part") && fs::exists(dir / "outside.part"),
          "downloads: one bad name refuses the whole request before anything is deleted");
    std::error_code ec;
    fs::create_symlink(dir / "outside.part", models / "link.gguf.part", ec);
    if (!ec)
        check(delete_partial_files(models.u8string(), {"link.gguf"}, freed, err) && fs::exists(dir / "outside.part") &&
                  !fs::exists(fs::symlink_status(models / "link.gguf.part")),
              "downloads: a link named like a partial is removed as the link, its target kept");
    write(models / "abc.gguf.part", "abc");
    std::string hex;
    check(sha256_file((models / "abc.gguf.part").u8string(), hex, err) &&
              hex == "ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad" &&
              digest_refusal(hex, hex).empty() && digest_refusal("", hex).empty(),
          "downloads: a finished file whose digest is the catalog's is accepted");
    check(!digest_refusal(std::string(64, '0'), hex).empty(), "downloads: and one whose digest differs is not");
    {
        // Past the reader's chunk, so its seams are crossed: the file's digest is the one of its bytes.
        std::string big(9u << 20, '\0');
        for (size_t i = 0; i < big.size(); ++i)
            big[i] = (char) (i * 2654435761u >> 13);
        std::FILE * f = std::fopen((models / "big.part").u8string().c_str(), "wb");
        if (f) {
            std::fwrite(big.data(), 1, big.size(), f);
            std::fclose(f);
        }
        Sha256 want;
        want.update(big.data(), 7);
        want.update(big.data() + 7, big.size() - 7);
        check(sha256_file((models / "big.part").u8string(), hex, err) && hex == want.hex_digest(),
              "downloads: a file longer than one read hashes as its bytes do");
    }
    check(!sha256_file((models / "absent").u8string(), hex, err) && !err.empty(),
          "downloads: a file that cannot be read has no digest");
    check(gb_label(47'000'000'000ull) == "47.0 GB", "downloads: sizes are decimal GB, as the Android app writes them");
    fs::remove_all(dir, ec);
}

// The event fan-out: a bounded number of streams, each a worker held for its lifetime.
static void event_bus_tests() {
    EventBus bus(2);
    auto a = bus.subscribe();
    auto b = bus.subscribe();
    check(a && b && !bus.subscribe(), "events: past the cap a stream is refused, not held");
    bus.unsubscribe(a);
    auto c = bus.subscribe();
    check(c != nullptr, "events: a stream that ends gives its place back");
    bus.publish("state", json{{"x", 1}});
    std::string f;
    check(EventBus::next(*b, f, std::chrono::milliseconds(0)) && f.find("event: state") == 0 &&
              EventBus::next(*c, f, std::chrono::milliseconds(0)) && f.find("event: state") == 0,
          "events: every subscriber gets the frame");
    check(EventBus::next(*b, f, std::chrono::milliseconds(0)) && f.empty(), "events: nothing new is an empty frame");
    bus.close_all();
    check(!EventBus::next(*c, f, std::chrono::milliseconds(0)), "events: a closed bus ends every stream");
    check(k_max_event_streams > 0 && EventBus().subscribe() != nullptr, "events: the default bus takes a stream");
}

static void url_entry_tests() {
    UrlModel m;
    std::string err;
    check(parse_model_url("  https://example.org/models/Some-Model-Q4_K_M.gguf?download=true#x ", m, err) &&
              m.files.size() == 1 && m.files[0].name == "Some-Model-Q4_K_M.gguf" &&
              m.files[0].url == "https://example.org/models/Some-Model-Q4_K_M.gguf?download=true" &&
              m.host == "example.org",
          "url: a direct link names one file, its query kept, its fragment and blanks dropped: " + err);
    check(parse_model_url("HTTPS://example.org/a%2Bb.gguf", m, err) && m.files[0].name == "a+b.gguf" &&
              m.files[0].url == "https://example.org/a%2Bb.gguf",
          "url: the scheme in any case, an escape in the name decoded for the file and kept in the link");
    for (const char * bad :
         {"http://example.org/m.gguf", "ftp://example.org/m.gguf", "example.org/m.gguf",
          "https://user:pw@example.org/m.gguf", "https:///m.gguf", "https://example.org", "https://example.org/",
          "https://example.org/m.bin", "https://example.org/m%2F..%2Fx.gguf", "https://example.org/..%2Fm.gguf",
          "https://example.org/.hidden.gguf", "https://example.org/-o.gguf", "https://example.org/a b.gguf",
          "https://example.org/m.gguf\"", "https://example.org/a%2.gguf", "https://example.org/caf%C3%A9.gguf",
          "https://example.org/m.gguf?\x01"})
        check(!parse_model_url(bad, m, err) && !err.empty(), std::string("url: refused: ") + bad);

    check(parse_model_url("https://example.org/r/Big-00002-of-00003.gguf", m, err) && m.files.size() == 3 &&
              m.files[0].name == "Big-00001-of-00003.gguf" && m.files[2].name == "Big-00003-of-00003.gguf" &&
              m.files[1].url == "https://example.org/r/Big-00002-of-00003.gguf",
          "url: a link to any shard names the whole split set, every shard beside it");
    check(!parse_model_url("https://example.org/r/Big%2D00001-of-00002.gguf", m, err),
          "url: a shard link spelled with escapes is refused rather than guessed");
    check(
        parse_model_url("https://example.org/r/Big-00001-of-00" + std::to_string(k_max_url_shards) + ".gguf", m, err) &&
            (int) m.files.size() == k_max_url_shards,
        "url: a set of the most shards a link may name is taken");
    check(!parse_model_url("https://example.org/r/x-00001-of-99999.gguf", m, err) &&
              err.find(std::to_string(k_max_url_shards)) != std::string::npos,
          "url: a link naming more shards than that is refused before anything is fetched: " + err);

    // The sizes, against a fake host and a fake clock: each answer takes 50 s.
    struct FakeHost : HttpFetch {
        std::chrono::steady_clock::time_point t{};
        int asked = 0;
        int missing = -1; // the index of a file the host says is not there
        bool get(const std::string &, uint64_t, uint64_t, const std::string &, std::string &, std::string &) override {
            return false;
        }
        bool size(const std::string &, uint64_t & bytes, std::string & error) override {
            t += std::chrono::seconds(50);
            if (asked++ == missing) {
                error = "the link answered HTTP 404";
                return false;
            }
            bytes = 1000;
            return true;
        }
    };
    FakeHost host;
    const auto clock = [&host] { return host.t; };
    std::vector<uint64_t> sizes;
    bool timed_out = false;
    parse_model_url("https://example.org/r/Big-00001-of-00002.gguf", m, err);
    check(fetch_url_sizes(host, m, k_url_size_deadline, sizes, timed_out, err, clock) && sizes.size() == 2 &&
              sizes[1] == 1000 && !timed_out,
          "url: every shard is asked for its size, in order");
    parse_model_url("https://example.org/r/Big-00001-of-00010.gguf", m, err);
    host = FakeHost{};
    check(!fetch_url_sizes(host, m, k_url_size_deadline, sizes, timed_out, err, clock) && timed_out &&
              host.asked < 10 && host.asked * 50 <= k_url_size_deadline.count() + 50,
          "url: asking stops at the deadline, and the entry is not made from half its sizes: " + err);
    host = FakeHost{};
    host.missing = 1;
    check(!fetch_url_sizes(host, m, k_url_size_deadline, sizes, timed_out, err, clock) && !timed_out &&
              host.asked == 2 && err.find("404") != std::string::npos,
          "url: a shard the host says is not there refuses the link");

    check(parse_model_url("https://example.org/r/Big-00001-of-00002.gguf", m, err), "url: a split set parses");
    const CatalogEntry e = url_catalog_entry(m, {10, 20});
    check(e.id == "url:Big-00001-of-00002.gguf" && e.title == "Big" && e.files.size() == 2 && e.files[0].bytes == 10 &&
              e.files[1].bytes == 20 && is_url_catalog_id(e.id) && !is_url_catalog_id("hf:a/b"),
          "url: the entry is keyed by its first file, titled by the set, sized per file");
    parse_model_url("https://example.org/x-Q8_0.gguf", m, err);
    const CatalogEntry one = url_catalog_entry(m, {});
    check(one.title == "x-Q8_0" && one.quant == "Q8_0" && one.files[0].bytes == 0,
          "url: one file is titled without its extension; a size not given is unknown");

    HeadAnswer a = head_answer("HTTP/1.1 302 Found\r\ncontent-length: 5\r\nlocation: x\r\n\r\n"
                               "HTTP/2 200\r\nContent-Length:  47000000000\r\n\r\n");
    check(a.status == 200 && a.length == 47000000000ull, "url: the size is the last response's, after a redirect");
    a = head_answer("HTTP/1.1 302 Found\r\nContent-Length: 5\r\n\r\nHTTP/2 200\r\n\r\n");
    check(a.status == 200 && a.length == 0, "url: and unknown when the last response has none");
    a = head_answer("HTTP/2 307 \r\ncontent-length: 93\r\n\r\nHTTP/2 404 \r\ncontent-length: 15\r\n\r\n");
    check(a.status == 404, "url: a missing file is the last response's status, whatever curl exits with");
    check(head_answer("HTTP/2 200\r\ncontent-length: 12x\r\n").length == 0, "url: a malformed length is none");
    check(head_answer("").status == 0, "url: no answer at all is no status");

#ifndef _WIN32
    // A server with no curl to ask with (a phone's) makes the entry with the size unknown, as for a
    // host that answers no HEAD: the client that downloads for itself then fetches it. PATH is set
    // to an empty folder for the call, so no curl can be found, and put back after.
    namespace fs = std::filesystem;
    const fs::path empty = fs::temp_directory_path() / ("bmoe-nocurl-" + std::to_string(std::rand()));
    fs::create_directories(empty);
    const char * old_path = std::getenv("PATH");
    const std::string saved = old_path ? old_path : "";
    setenv("PATH", empty.string().c_str(), 1);
    uint64_t bytes = 1;
    std::string why;
    const bool ok = curl_fetch((empty / "scratch").string(), "")->size("https://example.invalid/x.gguf", bytes, why);
    if (old_path)
        setenv("PATH", saved.c_str(), 1);
    else
        unsetenv("PATH");
    std::error_code ec;
    fs::remove_all(empty, ec);
    check(ok && bytes == 0, "url: with no curl on PATH the size is unknown, and the link is not refused");
#endif
}

// The Hugging Face cache (#908): the layout huggingface_hub writes, its bytes under hashes and its
// names as links, one blob in the repository's own folder and one shared between repositories.
static void hf_cache_tests() {
    namespace fs = std::filesystem;
    std::error_code ec;
    const fs::path dir =
        fs::weakly_canonical(fs::temp_directory_path()) / ("bmoe-hf-test-" + std::to_string(std::rand()));
    const auto write = [](const fs::path & p, const char * s) {
        fs::create_directories(p.parent_path());
        std::ofstream(p, std::ios::binary) << s;
    };
    const fs::path hub = dir / "hub", repo = hub / "models--unsloth--Big-GGUF", snaps = repo / "snapshots";

    check(hf_cache_repo(snaps / "c1" / "Q4" / "x.gguf").id == "unsloth/Big-GGUF" && hf_cache_repo(snaps).dir == repo,
          "hf cache: a path in a snapshot names its repository");
    check(hf_cache_repo(repo / "blobs" / "b0").id.empty() && hf_cache_repo(hub).id.empty() &&
              hf_cache_repo(dir / "snapshots" / "x.gguf").id.empty(),
          "hf cache: any other path names none");

    write(repo / "blobs" / "b0", "one");
    write(hub / "blobs" / "ab" / "b1", "shard 1");
    write(hub / "blobs" / "ab" / "b2", "shard 2");
    write(repo / "refs" / "main", "c2");
    write(dir / "secret.gguf", "secret");
    write(hub / "datasets--a--b" / "snapshots" / "c1" / "data.gguf", "not a model repository");
    for (const char * c : {"c1", "c2"})
        fs::create_directories(snaps / c / "Q4");
    fs::create_symlink("../../blobs/b0", snaps / "c1" / "one.gguf", ec);
    if (ec) { // Windows without the right to make links
        fs::remove_all(dir, ec);
        return;
    }
    fs::create_symlink("../../blobs/b0", snaps / "c2" / "one.gguf", ec);
    for (const char * n : {"1", "2"}) {
        const std::string blob = std::string("b") + n;
        fs::create_symlink("../../blobs/ab/" + blob, repo / "blobs" / blob, ec);
        fs::create_symlink("../../../blobs/" + blob,
                           snaps / "c2" / "Q4" / ("S-0000" + std::string(n) + "-of-00002.gguf"), ec);
    }
    fs::create_symlink(dir / "secret.gguf", snaps / "c2" / "out.gguf", ec);

    const auto found = [](const fs::path & root, const std::string & folder, const std::string & first) {
        for (const ModelFiles & m : scan_model_files(root.u8string()))
            if (m.folder == folder && m.first == first) return m.complete();
        return false;
    };
    const std::string in_hub = "models--unsloth--Big-GGUF/snapshots/";
    check(found(hub, in_hub + "c2", "one.gguf") && found(hub, in_hub + "c2/Q4", "S-00001-of-00002.gguf"),
          "hf cache: the cache itself lists its models, a split set in a folder of its own too");
    check(found(repo, "snapshots/c2/Q4", "S-00001-of-00002.gguf") && found(snaps, "c2/Q4", "S-00001-of-00002.gguf") &&
              found(snaps / "c2", "Q4", "S-00001-of-00002.gguf"),
          "hf cache: so do one repository, its snapshots and one commit");
    const std::vector<std::string> folders = hf_snapshot_folders(hub);
    check(!folders.empty() && folders.front() == in_hub + "c2", "hf cache: the commit main is at comes first");
    check(std::none_of(folders.begin(), folders.end(),
                       [](const std::string & f) { return f.find("datasets--") != std::string::npos; }),
          "hf cache: a dataset is not entered");
    int once = 0;
    for (const ModelFiles & m : scan_model_files(snaps.u8string()))
        once += m.folder == "c2" && m.first == "one.gguf";
    check(once == 1, "hf cache: a commit's folder is read once");

    const std::vector<std::string> models = {(dir / "models").u8string(), hub.u8string()};
    const std::vector<std::string> narrow = {(dir / "models").u8string(), snaps.u8string()};
    const fs::path shard = snaps / "c2" / "Q4" / "S-00001-of-00002.gguf";
    std::string out, err;
    for (const auto & roots : {models, narrow})
        check(confine_model_path(shard.u8string(), roots, out, err) && out == shard.u8string(),
              "hf cache: a shard opens by its own name, beside the others: " + err);
    check(!confine_model_path(shard.u8string(), {models.front()}, out, err), "hf cache: not where it is not listed");
    check(!confine_model_path((repo / "blobs" / "b0").u8string(), narrow, out, err),
          "hf cache: a blob named by hand is not opened through the snapshots");
    for (const auto & roots : {models, narrow})
        check(!confine_model_path((snaps / "c2" / "out.gguf").u8string(), roots, out, err),
              "hf cache: a link in a snapshot to anything but a blob is refused");

    // The same folders added through a link under another name.
    const fs::path alias = dir / "mine";
    fs::create_directory_symlink(snaps, alias, ec);
    check(found(alias, "c2/Q4", "S-00001-of-00002.gguf") &&
              hf_cached_repo_id(alias / "c2" / "one.gguf") == "unsloth/Big-GGUF",
          "hf cache: it is recognised through a link to it");

    ModelDeletion d;
    bool not_found = false;
    for (const auto & [root, rel] :
         {std::pair{alias, std::string("c2/one.gguf")}, std::pair{hub, in_hub + "c2/one.gguf"},
          std::pair{snaps, std::string("c2/one.gguf")}, std::pair{snaps / "c2", std::string("one.gguf")}})
        check(!find_model_to_delete(root.u8string(), rel, d, not_found, err) && !not_found && d.paths.empty() &&
                  err.find("unsloth/Big-GGUF") != std::string::npos,
              "hf cache: a model in it is not deleted from here: " + err);
    fs::remove_all(dir, ec);
}

#if !defined(_WIN32)
// Where the cache is, by the environment entries Hugging Face's tools read, in their order.
static void hf_hub_dir_tests() {
    const char * names[] = {"HOME", "HF_HUB_CACHE", "HF_HOME", "XDG_CACHE_HOME"};
    std::map<std::string, std::string> saved;
    for (const char * n : names) {
        if (const char * v = std::getenv(n)) saved[n] = v;
        unsetenv(n);
    }
    check(frontend::hf_hub_dir().empty(), "hf cache: no home, no cache");
    setenv("HOME", "/h", 1);
    check(frontend::hf_hub_dir() == "/h/.cache/huggingface/hub", "hf cache: in the home folder by default");
    setenv("XDG_CACHE_HOME", "/x", 1);
    check(frontend::hf_hub_dir() == "/x/huggingface/hub", "hf cache: XDG_CACHE_HOME moves it");
    setenv("HF_HOME", "~/hf", 1);
    check(frontend::hf_hub_dir() == "/h/hf/hub", "hf cache: HF_HOME before it, ~ as the home folder");
    setenv("HF_HUB_CACHE", "/c", 1);
    check(frontend::hf_hub_dir() == "/c", "hf cache: HF_HUB_CACHE before all");
    for (const char * n : names) {
        const auto it = saved.find(n);
        if (it == saved.end())
            unsetenv(n);
        else
            setenv(n, it->second.c_str(), 1);
    }
}
#endif

static void model_delete_tests() {
    namespace fs = std::filesystem;
    const fs::path dir = fs::temp_directory_path() / ("bmoe-del-test-" + std::to_string(std::rand()));
    const fs::path models = dir / "models";
    fs::create_directories(models / "set");
    const auto write = [](const fs::path & p, const char * s) {
        std::FILE * f = std::fopen(p.u8string().c_str(), "wb");
        if (!f) return;
        std::fputs(s, f);
        std::fclose(f);
    };
    write(models / "one.gguf", "12345");
    write(models / "two.gguf", "12");
    write(models / "set" / "S-00001-of-00002.gguf", "abc");
    write(models / "set" / "S-00002-of-00002.gguf", "defg");
    write(dir / "outside.gguf", "keep");

    ModelDeletion d;
    bool not_found = false;
    std::string err;
    for (const char * bad : {"../outside.gguf", "set/../one.gguf", "a/b/c.gguf", "", "/one.gguf", "..", "C:one.gguf",
                             "set\\S-00001-of-00002.gguf"})
        check(!find_model_to_delete(models.u8string(), bad, d, not_found, err) && !not_found,
              std::string("delete: '") + bad + "' names no model");
    check(!find_model_to_delete(models.u8string(), "absent.gguf", d, not_found, err) && not_found,
          "delete: a plain name that is not there is not found");
    check(!find_model_to_delete(models.u8string(), "set/S-00002-of-00002.gguf", d, not_found, err) && not_found,
          "delete: a split set is named by its first shard, as the listing names it");
    check(find_model_to_delete(models.u8string(), "set/S-00001-of-00002.gguf", d, not_found, err) &&
              d.paths.size() == 2 && d.folder == "set",
          "delete: a split set is every shard the scan grouped: " + err);
    check(deletion_touches(d, (models / "set" / "S-00001-of-00002.gguf").u8string()) &&
              deletion_touches(d, (models / "set" / ".." / "set" / "S-00002-of-00002.gguf").u8string()) &&
              !deletion_touches(d, (models / "one.gguf").u8string()) && !deletion_touches(d, ""),
          "delete: the loaded model is recognised whatever its spelling, and only it");
    uint64_t freed = 0;
    check(delete_model_files(models.u8string(), d, freed, err) && freed == 7 && !fs::exists(models / "set"),
          "delete: every shard goes, and the emptied folder with them");
    check(find_model_to_delete(models.u8string(), "one.gguf", d, not_found, err) && d.paths.size() == 1 &&
              delete_model_files(models.u8string(), d, freed, err) && freed == 5 && !fs::exists(models / "one.gguf") &&
              fs::exists(models / "two.gguf") && fs::exists(dir / "outside.gguf"),
          "delete: one file goes, its neighbours and anything outside stay");
    std::error_code ec;
    fs::create_symlink(dir / "outside.gguf", models / "link.gguf", ec);
    if (!ec)
        check(find_model_to_delete(models.u8string(), "link.gguf", d, not_found, err) &&
                  delete_model_files(models.u8string(), d, freed, err) && fs::exists(dir / "outside.gguf") &&
                  !fs::exists(fs::symlink_status(models / "link.gguf")),
              "delete: a link in the models folder is removed as the link, its target kept");

    // All or nothing: a file that cannot be moved aside (here a directory where a shard should be,
    // as a file held open is on Windows) puts back the ones moved before it and deletes nothing.
    write(models / "A-00001-of-00002.gguf", "abc");
    fs::create_directories(models / "A-00002-of-00002.gguf");
    ModelDeletion half;
    half.names = {"A-00001-of-00002.gguf", "A-00002-of-00002.gguf"};
    half.paths = {(models / half.names[0]).u8string(), (models / half.names[1]).u8string()};
    check(!delete_model_files(models.u8string(), half, freed, err) && freed == 0 &&
              fs::exists(models / "A-00001-of-00002.gguf") && !fs::exists(models / "A-00001-of-00002.gguf.deleting") &&
              err.find("nothing was deleted") != std::string::npos,
          "delete: a set that cannot go whole is left whole, and the reason says so: " + err);
    fs::remove_all(dir, ec);
}

// The CPU temperature is the mean of the sensors, and a threshold published as a zone is not one
// (#311, #465): a fake thermal directory with a trip zone and moving sensors.
static void model_folders_tests() {
    namespace fs = std::filesystem;
    std::error_code ec;
    const fs::path root = fs::temp_directory_path() / "bmoe_server_test_folders";
    fs::remove_all(root, ec);
    fs::create_directories(root / "other", ec);
    const std::string models = (root / "models").u8string();
    const std::string other = (root / "other").u8string();

    std::string dir;
    std::vector<std::string> scans;
    check(!model_folders_refusal("models", {}, dir, scans).empty(), "a relative models folder is refused");
    check(!model_folders_refusal("", {}, dir, scans).empty(), "an empty models folder is refused");
    check(!model_folders_refusal(models, {"other"}, dir, scans).empty(), "a relative scan folder is refused");
    check(!model_folders_refusal(models, {(root / "missing").u8string()}, dir, scans).empty(),
          "a scan folder that does not exist is refused");
    check(model_folders_refusal(models, {other, other, models, ""}, dir, scans).empty(), "absolute folders are taken");
    check(fs::is_directory(fs::u8path(models)), "the models folder is created when missing");
    check(scans == std::vector<std::string>{other}, "repeats, empties and the models folder leave the scan list");
    check(distinct_scan_dirs(models, {other, other + "/", (root / "other" / ".").u8string(),
                                      (root / "models").u8string()}) == std::vector<std::string>{other},
          "one folder spelled several ways is one scan folder, kept as first given (#857)");
    check(!fs::exists(fs::u8path(models) / ".bmoe-write-test"), "the write test leaves nothing behind");

    // Chosen folders are a server setting: kept across a restart, beside the parameter values.
    const fs::path path = root / "settings.json";
    RunConfig defaults;
    {
        SettingsStore s(defaults, path.u8string());
        s.load();
        check(s.model_folders().models_dir.empty() && s.model_folders().scan_dirs.empty(),
              "no folders chosen on a clean start");
        s.set_model_folders({models, {other}});
    }
    SettingsStore again(defaults, path.u8string());
    check(again.load().empty(), "saved folders reload without warnings");
    check(again.model_folders().models_dir == models &&
              again.model_folders().scan_dirs == std::vector<std::string>{other},
          "the chosen folders persist");

    // A folder the server writes to is the person's to choose, never a network client's.
    check(local_only_route("PUT", "/api/models/folders") != nullptr, "choosing the folders is local-only");
    check(local_only_route("GET", "/api/models") == nullptr, "listing the models is not");

    fs::remove_all(root, ec);
}

static void thermal_tests() {
    namespace fs = std::filesystem;
    std::error_code ec;
    const fs::path root = fs::temp_directory_path() / "bmoe_thermal_test";
    const auto zone = [&](const fs::path & r, int n, const std::string & type, int milli, std::vector<int> trips = {}) {
        const fs::path z = r / ("thermal_zone" + std::to_string(n));
        fs::create_directories(z, ec);
        std::ofstream(z / "type") << type << "\n";
        std::ofstream(z / "temp") << milli << "\n";
        for (size_t i = 0; i < trips.size(); ++i)
            std::ofstream(z / ("trip_point_" + std::to_string(i) + "_temp")) << trips[i] << "\n";
        return z;
    };
    const auto set = [](const fs::path & z, int milli) { std::ofstream(z / "temp") << milli << "\n"; };

    fs::remove_all(root, ec);
    zone(root / "a", 64, "cpu-hw-trip-0", 95000, {95000});
    zone(root / "a", 3, "cpu-0-2-1", 47000, {110000});
    zone(root / "a", 7, "cpu-0-4-1", 55000, {110000});
    check(CpuThermal((root / "a").u8string()).sample() == 51.0,
          "thermal: a zone reading its own trip point is not a sensor");

    zone(root / "b", 0, "cpu-trip", 95000);
    const fs::path a = zone(root / "b", 1, "cpu-0-0", 47000);
    const fs::path b = zone(root / "b", 2, "cpu-0-1", 50000);
    CpuThermal moving((root / "b").u8string());
    check(moving.sample() == 50.0, "thermal: before anything moves, the median, not the constant");
    set(a, 58000);
    set(b, 61000);
    check(moving.sample() == 59.5, "thermal: the mean of the sensors that moved");

    zone(root / "c", 10, "cpu-a", 52000);
    zone(root / "c", 2, "cpu-b", 52000);
    zone(root / "c", 1, "gpu", 80000);
    check(CpuThermal((root / "c").u8string()).sample() == 52.0, "thermal: only zones that name the CPU");

    zone(root / "d", 0, "battery", 30000);
    check(CpuThermal((root / "d").u8string()).sample() < 0, "thermal: no CPU zone is unknown");
    check(CpuThermal((root / "missing").u8string()).sample() < 0 && CpuThermal("").sample() < 0,
          "thermal: no thermal directory is unknown");
    fs::remove_all(root, ec);
}

// ── the server as a service (service_spec.h, log_file.h) ──
// What each init system is handed, as text, and how an install's arguments are completed.
static void service_tests() {
    check(systemd_quote("plain") == "\"plain\"", "systemd: every argument is quoted");
    check(systemd_quote("a b") == "\"a b\"", "systemd: a space stays inside the quotes");
    check(systemd_quote("say \"hi\"") == "\"say \\\"hi\\\"\"", "systemd: a quote is escaped");
    check(systemd_quote("C:\\x") == "\"C:\\\\x\"", "systemd: a backslash is escaped");
    check(systemd_quote("$HOME 5%") == "\"$$HOME 5%%\"", "systemd: $ and % arrive literally");

    check(windows_quote("plain") == "plain", "windows: a plain argument passes as is");
    check(windows_quote("a b") == "\"a b\"", "windows: a space is quoted");
    check(windows_quote("") == "\"\"", "windows: an empty argument is a pair of quotes");
    check(windows_quote("say \"hi\"") == "\"say \\\"hi\\\"\"", "windows: a quote is escaped");
    check(windows_quote("C:\\my dir\\") == "\"C:\\my dir\\\\\"",
          "windows: backslashes before the closing quote are doubled, the others not");
    check(windows_quote("x\\\\\"y") == "\"x\\\\\\\\\\\"y\"", "windows: backslashes before a quote are doubled");

    check(xml_escape("a<b>&\"c'") == "a&lt;b&gt;&amp;&quot;c&apos;", "xml: the five characters are escaped");

    ServiceSpec s;
    s.executable = "/opt/bmoe/bmoe-server";
    s.args = {"--host", "0.0.0.0", "-m", "/models/a b.gguf"};
    s.working_dir = "/opt/bmoe";
    s.log_file = "/home/u/.local/share/bigmoeonedge/logs/bmoe-server.log";

    const std::string unit = render_systemd_unit(s);
    check(unit.find("ExecStart=\"/opt/bmoe/bmoe-server\" \"--host\" \"0.0.0.0\" \"-m\" \"/models/a b.gguf\"\n") !=
              std::string::npos,
          "systemd unit: ExecStart is the executable and every argument, quoted");
    check(unit.find("WorkingDirectory=/opt/bmoe\n") != std::string::npos,
          "systemd unit: the working directory, as typed (a path setting is not unquoted)");
    check(systemd_path("/opt/100%/b") == "/opt/100%%/b", "systemd path: the specifier character is escaped");
    check(unit.find("Restart=on-failure\n") != std::string::npos &&
              unit.find("[Install]\nWantedBy=default.target\n") != std::string::npos,
          "systemd unit: restarted on failure, wanted by the user's default target");
    check(unit.find(s.log_file) == std::string::npos, "systemd unit: names no log file (the journal keeps the output)");

    const std::string plist = render_launchd_plist(s);
    check(plist.find("<key>Label</key>\n  <string>io.bigmoeonedge.server</string>") != std::string::npos,
          "launchd plist: the label");
    check(
        plist.find("<string>/opt/bmoe/bmoe-server</string>\n    <string>--host</string>\n    <string>0.0.0.0</string>\n"
                   "    <string>-m</string>\n    <string>/models/a b.gguf</string>\n  </array>") != std::string::npos,
        "launchd plist: the program and its arguments, one string each, unquoted");
    check(plist.find("<key>RunAtLoad</key>\n  <true/>") != std::string::npos &&
              plist.find("<key>SuccessfulExit</key>\n    <false/>") != std::string::npos,
          "launchd plist: run at load, kept alive after a failure only");
    check(plist.find("<key>StandardOutPath</key>\n  <string>" + s.log_file + "</string>") != std::string::npos &&
              plist.find("<key>StandardErrorPath</key>\n  <string>" + s.log_file + "</string>") != std::string::npos,
          "launchd plist: both outputs to the log file");
    ServiceSpec quiet = s;
    quiet.log_file.clear();
    check(render_launchd_plist(quiet).find("StandardOutPath") == std::string::npos,
          "launchd plist: no log file, no output paths");

    ServiceSpec w;
    w.executable = "C:\\Program Files\\BigMoeOnEdge\\bmoe-server.exe";
    w.args = {
        "--host", "0.0.0.0", "-m", "C:\\models\\a b.gguf", "--data-dir", "C:\\Users\\u\\AppData\\Local\\BigMoeOnEdge"};
    w.working_dir = "C:\\Program Files\\BigMoeOnEdge";
    const std::string task = render_task_scheduler_xml(w);
    check(task.find("<Command>C:\\Program Files\\BigMoeOnEdge\\bmoe-server.exe</Command>") != std::string::npos,
          "task xml: the command is the executable, unquoted (its own element)");
    check(task.find("<Arguments>--host 0.0.0.0 -m &quot;C:\\models\\a b.gguf&quot; --data-dir "
                    "C:\\Users\\u\\AppData\\Local\\BigMoeOnEdge</Arguments>") != std::string::npos,
          "task xml: the arguments as one command line, each quoted as Windows parses it, then XML-escaped");
    check(task.find("<LogonType>S4U</LogonType>") != std::string::npos &&
              task.find("<ExecutionTimeLimit>PT0S</ExecutionTimeLimit>") != std::string::npos &&
              task.find("<LogonTrigger>") != std::string::npos,
          "task xml: at logon, as the person with no password stored, with no time limit");
    ServiceSpec amp = w;
    amp.executable = "C:\\A&B\\bmoe-server.exe";
    check(render_task_scheduler_xml(amp).find("<Command>C:\\A&amp;B\\bmoe-server.exe</Command>") != std::string::npos,
          "task xml: a path is XML-escaped");

    const std::string D = "/home/u/.local/share/bigmoeonedge", L = D + "/logs/bmoe-server.log";
    ServiceArguments a = service_arguments({}, D, L);
    check(a.args == std::vector<std::string>{"--data-dir", D, "--log-file", L, "--autoload"} && a.key_file.empty(),
          "service args: nothing given gets the data folder, the log file and --autoload, and no key");
    a = service_arguments({"--host", "0.0.0.0"}, D, L);
    check(a.key_file == (fs::u8path(D) / "api-key").u8string(),
          "service args: a host beyond loopback with no key gets a key file");
    check(a.args.size() >= 2 && a.args[a.args.size() - 2] == "--api-key-file" && a.args.back() == a.key_file,
          "service args: ...named on the command line");
    check(service_arguments({"--host", "0.0.0.0", "--no-api-key"}, D, L).key_file.empty(),
          "service args: --no-api-key is the person's decision, no key is made");
    check(service_arguments({"--host", "0.0.0.0", "--api-key-file", "/k"}, D, L).key_file.empty(),
          "service args: a key file given is kept");
    check(service_arguments({"--host", "0.0.0.0", "--api-key", "s3cret"}, D, L).key_file.empty(),
          "service args: a key given is kept");
    check(service_arguments({"--host", "127.0.0.1"}, D, L).key_file.empty() &&
              service_arguments({"--host", "localhost"}, D, L).key_file.empty(),
          "service args: loopback needs no key");
    {
        const auto takes = [](const std::string & f) { return f == "-m" || f == "--models-dir"; };
        const auto abs = [](const std::string & p) { return p[0] == '/' ? p : "/cwd/" + p; };
        check(with_absolute_paths({"-m", "x.gguf", "--host", "0.0.0.0", "--models-dir", "/m", "-c", "4096", "-m"},
                                  takes, abs) == std::vector<std::string>{"-m", "/cwd/x.gguf", "--host", "0.0.0.0",
                                                                          "--models-dir", "/m", "-c", "4096", "-m"},
              "absolute paths: a path-valued argument is resolved, the rest and a trailing flag are as typed");
    }
    a = service_arguments({"--open", "-m", "x.gguf", "--autoload", "--data-dir", "/d2", "--log-file", "/l2"}, D, L);
    check(a.args == std::vector<std::string>{"-m", "x.gguf", "--autoload", "--data-dir", "/d2", "--log-file", "/l2"},
          "service args: --open is dropped, what was given is kept once and in its order, nothing added twice");

    // Rotation: the file moves aside at the size, replacing an older one; smaller or missing stays.
    std::error_code ec;
    const fs::path root = fs::temp_directory_path(ec) / "bmoe-log-test";
    fs::remove_all(root, ec);
    fs::create_directories(root, ec);
    const std::string log = (root / "s.log").u8string();
    std::string err;
    check(rotate_log(log, 5, err) && !fs::exists(root / "s.log.1", ec), "rotate: a missing log is nothing to do");
    { std::ofstream(log, std::ios::binary) << "abc"; }
    check(rotate_log(log, 5, err) && fs::exists(root / "s.log", ec) && !fs::exists(root / "s.log.1", ec),
          "rotate: a log under the size stays");
    { std::ofstream(log, std::ios::binary) << "0123456789"; }
    { std::ofstream(root / "s.log.1", std::ios::binary) << "old"; }
    check(rotate_log(log, 5, err) && !fs::exists(root / "s.log", ec) && fs::file_size(root / "s.log.1", ec) == 10,
          "rotate: at the size it becomes .1, replacing the older .1");
    fs::remove_all(root, ec);
}

// A streamed turn's writer (stream_keepalive.h). Timing-based: the margins are wide (a keep-alive
// interval of 30 ms checked over 400 ms; writes every 10 ms against an interval of 1 s; looks every
// 20 ms checked over 400 ms) so a loaded CI machine does not flip them.
static void keepalive_tests() {
    using namespace std::chrono_literals;
    struct Sink {
        std::mutex m;
        std::vector<std::string> frames;
        bool fail = false;
        int ok_left = -1; // writes that still go through before every one fails; -1: no limit
        void set_fail(bool v) {
            std::lock_guard<std::mutex> g(m);
            fail = v;
        }
        bool write(const std::string & f) {
            std::lock_guard<std::mutex> g(m);
            if (fail || ok_left == 0) return false;
            if (ok_left > 0) --ok_left;
            frames.push_back(f);
            return true;
        }
        int count(const std::string & f) {
            std::lock_guard<std::mutex> g(m);
            int n = 0;
            for (const auto & x : frames)
                n += x == f;
            return n;
        }
        size_t size() {
            std::lock_guard<std::mutex> g(m);
            return frames.size();
        }
    };
    {
        Sink sink;
        StreamKeepalive w([&](const std::string & f) { return sink.write(f); }, "PING", 30ms);
        check(w.write("a"), "keepalive: a write reports the client alive");
        std::this_thread::sleep_for(400ms);
        w.stop();
        const int pings = sink.count("PING");
        check(pings >= 2, "keepalive: a silent turn is pinged once per interval (" + std::to_string(pings) + ")");
        const size_t after_stop = sink.size();
        std::this_thread::sleep_for(100ms);
        check(sink.size() == after_stop, "keepalive: nothing is written once stopped");
        w.stop(); // idempotent
    }
    {
        Sink sink;
        StreamKeepalive w([&](const std::string & f) { return sink.write(f); }, "PING", 1000ms);
        for (int i = 0; i < 30; ++i) {
            w.write("t");
            std::this_thread::sleep_for(10ms);
        }
        w.write(""); // an empty frame is no write
        w.stop();
        check(sink.count("PING") == 0, "keepalive: a turn that keeps writing is never pinged");
        check(sink.size() == 30, "keepalive: an empty frame writes nothing");
    }
    {
        Sink sink;
        StreamKeepalive w([&](const std::string & f) { return sink.write(f); }, "PING", 20ms);
        sink.set_fail(true);
        check(!w.write("x"), "keepalive: a failed write marks the client gone");
        check(!w.alive(), "keepalive: and it stays gone");
        sink.set_fail(false);
        std::this_thread::sleep_for(100ms);
        check(!w.write("y") && sink.size() == 0, "keepalive: nothing is written after a failed write, ping included");
        check(w.stop_flag()->load(), "keepalive: a failed write raises the turn's stop");
    }
    {
        Sink sink;
        std::atomic<int> looks{0};
        StreamKeepalive w([&](const std::string & f) { return sink.write(f); }, "PING", 1000ms,
                          [&] {
                              ++looks;
                              return false;
                          },
                          20ms);
        std::this_thread::sleep_for(400ms);
        w.stop();
        check(looks >= 2 && sink.count("PING") == 0,
              "keepalive: a connection that reads open is looked at and gets no early ping (" +
                  std::to_string(looks.load()) + " looks)");
        check(!w.stop_flag()->load(), "keepalive: and its turn's stop stays down");
    }
    {
        // A half-close: the connection reads closed, every write goes through.
        Sink sink;
        StreamKeepalive w([&](const std::string & f) { return sink.write(f); }, "PING", 1000ms, [] { return true; },
                          20ms);
        std::this_thread::sleep_for(400ms);
        const int pings = sink.count("PING");
        check(pings == StreamKeepalive::k_probes,
              "keepalive: a connection that reads closed gets the probes and then no more (" + std::to_string(pings) +
                  ")");
        check(w.write("t") && !w.stop_flag()->load(), "keepalive: a client that only half-closed keeps its turn");
        w.stop();
    }
    {
        // A client that left: the first write after it still goes out, its reset fails the next.
        Sink sink;
        sink.ok_left = 1;
        StreamKeepalive w([&](const std::string & f) { return sink.write(f); }, "PING", 1000ms, [] { return true; },
                          20ms);
        std::this_thread::sleep_for(400ms);
        check(w.stop_flag()->load() && !w.alive() && sink.count("PING") == 1,
              "keepalive: a client that left is found by the second probe, which raises the turn's stop");
        w.stop();
    }
}

// The watch over a turn answered whole (client_watch.h). Timing-based like the keep-alive's: looks
// every 20 ms checked over 400 ms, and an end checked against a look of 1 s.
static void client_watch_tests() {
    using namespace std::chrono_literals;
    {
        std::atomic<int> looks{0};
        {
            ClientWatch w(
                [&] {
                    ++looks;
                    return false;
                },
                20ms);
            std::this_thread::sleep_for(400ms);
            check(looks >= 2 && !w.gone() && !w.stop_flag()->load(),
                  "client watch: a connection that reads open is looked at and its turn's stop stays down (" +
                      std::to_string(looks.load()) + " looks)");
        }
        const int after = looks;
        std::this_thread::sleep_for(100ms);
        check(looks == after, "client watch: nothing is looked at once it has ended");
    }
    {
        std::atomic<int> looks{0};
        ClientWatch w(
            [&] {
                ++looks;
                return true;
            },
            20ms);
        std::this_thread::sleep_for(400ms);
        check(w.gone() && w.stop_flag()->load(), "client watch: a connection that reads closed raises the turn's stop");
        check(looks == 1, "client watch: and is looked at no more (" + std::to_string(looks.load()) + " looks)");
    }
    {
        std::atomic<int> looks{0};
        const auto t0 = std::chrono::steady_clock::now();
        {
            ClientWatch w(
                [&] {
                    ++looks;
                    return true;
                },
                1000ms);
        }
        const auto took = std::chrono::steady_clock::now() - t0;
        check(took < 500ms && looks == 0, "client watch: its end does not wait for the next look");
    }
}

// The device pictures are data: the shipped table loads whole, a specific row wins over the fallback,
// and a row that would leave the UI's folder is refused.
// Models discovered at the publishers catalog/sources.json names (model_discover.h): the sources as
// data, the URL each publisher is listed by, the model a repository's listing gives, and the kept
// list, against a fake site and a fake clock. No network.
// A header's facts, kept and read back, are the facts: every field the probes fill, at a value no
// default has, comes back the same; a file another shape refuses.
void header_facts_tests() {
    RemoteHeader r;
    r.ok = true;
    GgufHeaderFacts & h = r.header;
    h.arch = "a";
    h.n_expert = 2;
    h.n_expert_used = 3;
    h.type = "model";
    h.n_block = 4;
    h.n_nextn = 5;
    h.reads_target = true;
    h.n_target_layers = 6;
    h.target_layer_max = 7;
    h.first_block = 30;
    h.split_no = 31;
    h.split_count = 32;
    h.split_tensors = 33;
    h.n_embd = 8;
    h.reads_media = true;
    h.n_vocab = 9;
    h.vocab_hash = 0xfedcba9876543210ull;
    h.name = "n";
    h.ok = true;
    ModelProfile & m = r.model;
    m.arch = "b";
    m.is_moe = true;
    m.n_layer = 11;
    m.n_block = 12;
    m.n_moe_layer = 13;
    m.moe_layers = {1, 2};
    m.n_expert = 14;
    m.n_expert_used = 15;
    m.n_swa = 16;
    m.n_embd = 17;
    m.n_vocab = 18;
    m.n_expert_projections = 19;
    m.file_bytes = 20;
    m.n_params = 21;
    m.n_params_active = 22;
    m.expert_bytes = 23;
    m.expert_params = 39;
    m.dense_bytes = 24;
    m.largest_dense_tensor = 25;
    m.draft_file_bytes = 26;
    m.mtp_block_bytes = 27;
    m.n_mtp_layer = 28;
    m.projector_bytes = 29;
    m.embedding_tensors = {"e"};
    m.expert_file = "x";
    m.largest_expert_layer_bytes = 30;
    m.largest_layer_dense_bytes = 31;
    m.layer_dense_bytes = {32, 33};
    for (int g = 0; g < (int) WeightGroup::count; ++g)
        m.groups[g] = {40ull + g, 50ull + g, g % 2 == 0, g % 2 == 1};
    m.expert_slice_bytes = 34;
    m.token_cycle_bytes = 35;
    m.expert_type_id = 36;
    m.expert_type_ids = {37};
    m.tied_output_head = true;
    m.has_mtp = true;
    m.draft_context_bytes = 38;
    m.ok = true;
    m.error = "none";
    const json kept = header_facts_json(r);
    RemoteHeader back;
    check(header_facts_from(json::parse(kept.dump()), back), "facts: a kept header reads back");
    check(header_facts_json(back) == kept, "facts: every field comes back as it was kept");
    check(back.header.vocab_hash == h.vocab_hash && back.model.groups[1].streamable &&
              back.model.layer_dense_bytes[1] == 33,
          "facts: a 64-bit hash, a group and a per-layer list come back whole");
    json broken = kept;
    broken["model"].erase("token_cycle_bytes");
    check(!header_facts_from(broken, back), "facts: a file missing a field is not read, the header is");
}

static void calibration_tests() {
    RunLog log;
    check(log.calibration("") == 0.0, "calibration: nothing measured, nothing set right");
    const auto run = [&log](const std::string & path, const std::string & regime, double predicted, double measured,
                            int tokens) {
        log.begin({{"path", path}, {"regime", regime}, {"priced_tok_s", predicted}});
        log.measured(path, {{"s_per_token", 1.0 / measured}, {"tokens", tokens}}, RunLog::Keep::when_read);
    };
    run("a", "streamed", 20.0, 14.0, 200);
    run("b", "streamed", 10.0, 7.0, 200);
    run("c", "held", 40.0, 40.0, 200);
    run("d", "held", 40.0, 4.0, 5);
    check(std::abs(log.calibration("streamed") - 0.7) < 1e-9,
          "calibration: measured over predicted, from the runs of the same regime");
    check(std::abs(log.calibration("held") - 1.0) < 1e-9, "calibration: a turn too short to time is not counted");
    check(std::abs(log.calibration("other") - 0.7) < 1e-9,
          "calibration: a regime never run takes the median of every run");
    run("e", "held", 40.0, 1.0, 200);
    run("f", "held", 40.0, 1.0, 200);
    check(log.calibration("held") == 0.25, "calibration: bounded, so odd turns do not reprice every model at will");
}

// The runs outlive the process: kept in their file at each run and at each change of what one measured,
// read back by the next server, capped, and served to clients without what loading one takes.
static void run_log_tests() {
    const std::filesystem::path path = std::filesystem::temp_directory_path() / "bmoe_server_test_runs.json";
    std::filesystem::remove(path);
    std::string first;
    {
        RunLog log;
        log.keep_in(path.u8string());
        first = log.begin({{"model", "a.gguf"},
                           {"path", "/m/a.gguf"},
                           {"settings", {{"ctx-size", "8192"}}},
                           {"plan", {{"values", {{"device-cache", "512"}}}}}});
        log.measured("/m/a.gguf", {{"s_per_token", 0.1}, {"tokens", 64}}, RunLog::Keep::when_read);
        for (int i = 0; i < (int) RunLog::k_max + 3; ++i)
            log.begin({{"model", "b.gguf"}, {"path", "/m/b.gguf"}});
        check(log.list().size() == RunLog::k_max, "runs: capped at k_max, the oldest dropped");
        check(log.find(first).is_null(), "runs: a run past the cap is gone");
    }
    {
        RunLog log;
        log.keep_in(path.u8string());
        check(log.list().size() == RunLog::k_max, "runs: read back by the next server");
        const std::string id = log.begin({{"model", "a.gguf"}, {"path", "/m/a.gguf"}, {"settings", {{"k", "v"}}}});
        check(id != first && !log.find(id).is_null(), "runs: ids are not given twice across restarts");
        const json listed = log.list()[0];
        check(!listed.contains("path") && !listed.contains("settings") && !listed.contains("plan") &&
                  listed.value("id", "") == id,
              "runs: a client reads names only, never the path, the settings or the plan");
        log.measured("/m/a.gguf", {{"s_per_token", 0.05}, {"tokens", 40}}, RunLog::Keep::when_read);
    }
    {
        RunLog log;
        log.keep_in(path.u8string());
        const json r = log.list()[0];
        check(std::abs(r.value("measured_tok_s", 0.0) - 20.0) < 1e-9 && r.value("tokens", 0) == 40,
              "runs: a run's first turn long enough to time is kept as the list is read");
        check(log.find(r.value("id", "")).value("settings", json::object()).value("k", "") == "v",
              "runs: the settings a run loads again with are kept");
        // Later turns, as the list is read, stay in memory: the file is written again only as the run ends.
        log.measured("/m/a.gguf", {{"s_per_token", 0.04}, {"tokens", 90}}, RunLog::Keep::when_read);
        check(std::abs(log.list()[0].value("measured_tok_s", 0.0) - 25.0) < 1e-9,
              "runs: the list reads the latest turn");
        RunLog peek;
        peek.keep_in(path.u8string());
        check(peek.list()[0].value("tokens", 0) == 40, "runs: a later turn read in the list is not a write");
        log.measured("/m/a.gguf", json{{"s_per_token", 0.04}, {"tokens", 90}}, RunLog::Keep::at_end);
        RunLog after;
        after.keep_in(path.u8string());
        check(after.list()[0].value("tokens", 0) == 90, "runs: what the run measured since is written as it ends");
    }
    {
        // A count that is not one: ids go on past every id kept, never one a run already has.
        std::ifstream in(path, std::ios::binary);
        json doc = json::parse(in);
        in.close();
        doc["next_id"] = "seven";
        std::ofstream(path, std::ios::binary) << doc.dump();
        RunLog log;
        log.keep_in(path.u8string());
        const size_t kept = log.list().size();
        const std::string id = log.begin({{"model", "c.gguf"}, {"path", "/m/c.gguf"}});
        int same = 0;
        for (const json & r : log.list())
            same += r.value("id", "") == id;
        check(kept == RunLog::k_max && same == 1, "runs: a damaged next id still gives a new id");
    }
    {
        std::ofstream(path, std::ios::binary) << "not json";
        RunLog log;
        log.keep_in(path.u8string());
        check(log.list().empty(), "runs: a file that does not parse is a list not kept");
    }
    std::filesystem::remove(path);
}

// The record of the last load: written when a load begins, gone when it ends quietly, a notice when it
// fails, and, found still "loading" by the next server, a load that ended the process.
static void load_notice_tests() {
    const std::filesystem::path path = std::filesystem::temp_directory_path() / "bmoe_server_test_last_load.json";
    std::filesystem::remove(path);
    {
        LoadNotice n;
        check(n.keep_in(path.u8string(), 1).is_null(), "last load: nothing to say on a first start");
        n.begun("/m/a.gguf", 10);
        check(std::filesystem::exists(path) && n.current().is_null(),
              "last load: kept while it runs, and no notice meanwhile");
        n.ended_quietly();
        check(!std::filesystem::exists(path) && n.current().is_null(), "last load: a load that opened leaves nothing");
        n.begun("/m/a.gguf", 11);
        n.failed("/m/a.gguf", "could not load the model: /m/a.gguf (out of memory)", 12);
        const json f = n.current();
        check(f.value("outcome", "") == LoadNotice::k_failed &&
                  f.value("message", "") == "could not load the model: a.gguf (out of memory)" &&
                  f.value("model", "") == "a.gguf" && !f.contains("path"),
              "last load: a failure is said, by file name, the path out of its message too");
    }
    {
        LoadNotice n;
        check(n.keep_in(path.u8string(), 20).value("outcome", "") == LoadNotice::k_failed,
              "last load: a failure is still said after a restart");
        n.dismiss();
        check(n.current().is_null() && !std::filesystem::exists(path), "last load: dismissed, it is not said again");
        n.begun("/m/b.gguf", 21);
        n.dismiss();
        check(std::filesystem::exists(path), "last load: a load under way is not dismissed");
    }
    {
        // The process ended with the load still running: the next server says so.
        LoadNotice n;
        const json e = n.keep_in(path.u8string(), 30);
        check(e.value("outcome", "") == LoadNotice::k_ended_engine && e.value("model", "") == "b.gguf",
              "last load: a load the process never saw end is one that ended it");
        LoadNotice again;
        check(again.keep_in(path.u8string(), 31).value("outcome", "") == LoadNotice::k_ended_engine,
              "last load: said until a load or a dismissal, across restarts");
    }
    {
        // A record of a kind this build does not write says nothing, and does not stop the start.
        std::ofstream(path, std::ios::binary)
            << R"({"version":1,"outcome":7,"model":"a.gguf","path":"/m/a.gguf","message":"","at":1})";
        LoadNotice n;
        check(n.keep_in(path.u8string(), 40).is_null() && !std::filesystem::exists(path),
              "last load: a damaged record is dropped");
    }
    {
        // Asked to stop while a load runs (SIGTERM, Ctrl-C): a stop, not a load that ended the engine.
        LoadNotice n;
        n.keep_in(path.u8string(), 50);
        n.begun("/m/a.gguf", 51);
        LoadNotice::forget_loading_on_stop();
#ifndef _WIN32
        check(!std::filesystem::exists(path), "last load: a stop someone asked for takes the record away");
        LoadNotice next;
        check(next.keep_in(path.u8string(), 52).is_null(), "last load: and the next start says nothing");
#endif
        n.ended_quietly();
        n.failed("/m/a.gguf", "out of memory", 53);
        LoadNotice::forget_loading_on_stop();
        check(std::filesystem::exists(path), "last load: a failure is kept through a stop");
    }
    std::filesystem::remove(path);
}

static void discover_tests() {
    std::string err;
    std::vector<std::string> warnings;
    DiscoverSources src;
    {
        std::ifstream in(BMOE_SOURCES_PATH, std::ios::binary);
        check(in.good(), "discover: catalog/sources.json is readable");
        check(parse_discover_sources(json::parse(in), src, warnings, err) && !src.publishers.empty() &&
                  warnings.empty(),
              "discover: the shipped sources parse cleanly: " + err);
    }
    check(!parse_discover_sources(json{{"version", 2}}, src, warnings, err), "discover: another version is refused");
    check(!parse_discover_sources(json::parse(R"({"version":1,"rules":{},"publishers":[]})"), src, warnings, err),
          "discover: no publisher is refused");
    warnings.clear();
    check(parse_discover_sources(json::parse(R"({"version":1,"publishers":[{"author":"a"}]})"), src, warnings, err) &&
              warnings.empty(),
          "discover: sources need no choice of model, only publishers");
    check(parse_discover_sources(json::parse(R"({"version":1,
            "rules":{"quants":["q4_k_m"],"repos_per_publisher":999,"sort":"down&loads","min_gib":1.5},
            "publishers":[{"author":"good"},{"author":"../bad"},{"author":"good"},{"author":"two","repos":3,"sort":"likes"}]})"),
                                 src, warnings, err) &&
              src.publishers.size() == 2 && src.publishers[1].repos == 3 && src.publishers[1].sort == "likes" &&
              src.rules.repos_per_publisher == 8 && src.rules.sort == "downloads" && warnings.size() == 3,
          "discover: a bad author, a duplicate, a count out of bounds and a sort that is not a field name are "
          "dropped with warnings, the rest kept, and the old choices of quantization and size ignored");

    check(hf_author_url("https://huggingface.co", "ggml-org", "downloads", 8) ==
              "https://huggingface.co/api/models?author=ggml-org&filter=gguf&sort=downloads&direction=-1&limit=8"
              "&expand%5B%5D=downloads&expand%5B%5D=likes&expand%5B%5D=lastModified&expand%5B%5D=gated"
              "&expand%5B%5D=sha&expand%5B%5D=pipeline_tag&expand%5B%5D=tags",
          "discover: a publisher's listing URL asks for the commit, the task and the tags with the other fields");

    // A repository is one family: every complete model of it, ascending by size.
    DiscoverRules rules;
    rules.originals_only = false;
    const auto model = [](const std::string & name, uint64_t bytes, int count = 1, int have = 1) {
        HfModel m;
        m.name = name;
        m.quant = quant_from_name(name);
        m.count = count;
        for (int i = 0; i < have; ++i)
            m.files.push_back({name, bytes / (uint64_t) have, "", ""});
        m.bytes = bytes;
        m.role = file_role_name(file_role_hint(name));
        return m;
    };
    {
        const std::vector<HfModel> fam =
            family_variants({model("x-Q8_0.gguf", 500), model("mmproj-x-F16.gguf", 50), model("x-Q2_K.gguf", 200),
                             model("x-Q4_K_M-00001-of-00002.gguf", 600, 2, 1), model("x-IQ4_XS.gguf", 300)});
        check(fam.size() == 3 && fam[0].name == "x-Q2_K.gguf" && fam[1].name == "x-IQ4_XS.gguf" &&
                  fam[2].name == "x-Q8_0.gguf",
              "discover: a family keeps every complete model by size, no companion and no split set with shards "
              "missing");
    }
    {
        const std::vector<HfModel> fam =
            family_variants({model("gpt-oss-20b-MXFP4.gguf", 500), model("eagle3-gpt-oss-20b-BF16.gguf", 50),
                             model("gpt-oss-20b-F16.gguf", 900)},
                            "acme/gpt-oss-20b-GGUF");
        check(fam.size() == 2 && fam[0].name == "gpt-oss-20b-MXFP4.gguf" && fam[1].name == "gpt-oss-20b-F16.gguf",
              "discover: a family is the files named as its repository; another model beside them is not a variant");
        check(family_variants({model("ggml-model-f16.gguf", 500)}, "acme/models-moved").empty(),
              "discover: a repository none of whose files bear its name offers no family");
        check(family_variants({model("Qwen4-35B-A3B-UD-Q4_K_XL.gguf", 500)}, "acme/Qwen4-35B-A3B-GGUF").size() == 1,
              "discover: the repository's name matches its files whatever the case and the -GGUF it carries");
    }

    HfRepoHit hit;
    hit.sha = "abc";
    rules.pipeline_tags = {"text-generation"};
    check(discover_hit_wanted(hit, rules), "discover: a repository that names no task is kept");
    hit.pipeline_tag = "feature-extraction";
    check(!discover_hit_wanted(hit, rules), "discover: a repository for another task is skipped");
    hit.pipeline_tag = "text-generation";
    hit.gated = true;
    check(!discover_hit_wanted(hit, rules), "discover: a gated repository is skipped (no token here)");
    hit.gated = false;
    hit.sha.clear();
    check(!discover_hit_wanted(hit, rules), "discover: a repository without a commit is skipped");
    hit.sha = "abc";
    rules.originals_only = true;
    check(!discover_hit_wanted(hit, rules),
          "discover: with originals only, a repository that names no base model is skipped (no maker known)");
    hit.base_model = "Qwen/Qwen4-35B-A3B";
    check(discover_hit_wanted(hit, rules), "discover: one that names its base model is kept for its lineage");
    hit.base_model.clear();
    rules.originals_only = false;
    check(parents_of(json::parse(R"(["base_model:Qwen/Q-Base","base_model:finetune:Qwen/Q-Base",
                                    "base_model:merge:A/x","base_model:quantized:B/y","license:apache-2.0"])")) ==
              std::vector<std::string>({"A/x", "Qwen/Q-Base"}),
          "discover: a model's parents are every base it was made from, its quantization aside");
    check(parents_of(json::parse(R"(["transformers"])")).empty() &&
              hf_model_tags_url("https://hub.test", "Qwen/Q") ==
                  "https://hub.test/api/models/Qwen/Q?expand%5B%5D=tags&expand%5B%5D=createdAt",
          "discover: a model trained from nothing has no parent; its tags are asked of its own page");
    check(base_model_of(
              json::parse(R"(["gguf","base_model:Qwen/Qwen4-35B-A3B","base_model:quantized:Qwen/Qwen4-35B-A3B"])")) ==
              "Qwen/Qwen4-35B-A3B",
          "discover: the base model is the one the repository was quantized from");
    check(base_model_of(json::parse(R"(["base_model:A/x","base_model:B/y"])")).empty() &&
              base_model_of(json::parse(R"(["base_model:finetune:A/x"])")).empty() &&
              base_model_of(json::parse(R"(["base_model:A/x"])")) == "A/x",
          "discover: a merge of several bases names none; a single plain base is the base");

    // A fake site: two publishers, one of whose repositories cannot be listed, and a third not there.
    struct FakeHub : HttpFetch {
        std::map<std::string, std::string> pages;
        int gets = 0;
        bool get(const std::string & url,
                 uint64_t,
                 uint64_t,
                 const std::string &,
                 std::string & body,
                 std::string & error) override {
            ++gets;
            const auto it = pages.find(url);
            if (it == pages.end()) {
                error = "HTTP 404";
                return false;
            }
            body = it->second;
            return true;
        }
    };
    const std::string ep = "https://hub.test";
    const std::string sha_a = "1111111111111111111111111111111111111111";
    const std::string sha_b = "2222222222222222222222222222222222222222";
    const std::string sha_c = "3333333333333333333333333333333333333333";
    FakeHub hub;
    hub.pages[hf_author_url(ep, "alpha", "downloads", 4)] =
        R"([{"id":"alpha/Big-MoE-GGUF","downloads":900,"likes":10,"lastModified":"2026-11-01T00:00:00.000Z","gated":false,"sha":")" +
        sha_a + R"(","pipeline_tag":"text-generation"},
            {"id":"alpha/Embed-GGUF","downloads":800,"gated":false,"sha":"aa","pipeline_tag":"feature-extraction"},
            {"id":"alpha/Gated-GGUF","downloads":700,"gated":"manual","sha":"bb"},
            {"id":"alpha/Broken-GGUF","downloads":600,"gated":false,"sha":")" +
        sha_c + R"("}])";
    hub.pages[ep + "/api/models/alpha/Big-MoE-GGUF/tree/" + sha_a + "?recursive=true"] = R"([
        {"type":"file","path":"Big-MoE-Q8_0.gguf","size":4000},
        {"type":"file","path":"Q4_K_M/Big-MoE-Q4_K_M-00001-of-00002.gguf","size":1000,
         "lfs":{"oid":"9f86d081884c7d659a2feaa0c55ad015a3bf4f1b2b0b822cd15d6c15b0f00a08","size":1000}},
        {"type":"file","path":"Q4_K_M/Big-MoE-Q4_K_M-00002-of-00002.gguf","size":1000}])";
    hub.pages[hf_author_url(ep, "beta", "likes", 4)] =
        R"([{"id":"beta/Small-GGUF","downloads":50,"gated":false,"sha":")" + sha_b + R"("}])";
    hub.pages[ep + "/api/models/beta/Small-GGUF/tree/" + sha_b + "?recursive=true"] =
        R"([{"type":"file","path":"Small-Q4_K_M.gguf","size":300},{"type":"file","path":"README.md","size":1}])";
    DiscoverSources s2;
    s2.rules.repos_per_publisher = 4;
    s2.rules.pipeline_tags = {"text-generation"};
    s2.rules.originals_only = false;
    s2.publishers = {{"alpha", 0, ""}, {"beta", 0, "likes"}, {"gamma", 0, ""}};
    std::atomic<bool> stop{false};
    std::vector<std::string> errors;
    std::vector<DiscoveredModel> found = discover_models(hub, ep, s2, stop, errors);
    check(found.size() == 2 && found[0].repo == "alpha/Big-MoE-GGUF" && found[1].repo == "beta/Small-GGUF" &&
              found[0].revision == sha_a && found[0].variants.size() == 2 &&
              found[0].variants[0].name == "Q4_K_M/Big-MoE-Q4_K_M-00001-of-00002.gguf" &&
              found[0].variants[0].bytes == 2000 && found[0].variants[1].name == "Big-MoE-Q8_0.gguf" &&
              found[0].downloads == 900 && found[0].publisher == "alpha",
          "discover: each wanted repository gives its family, every variant, at the commit it was listed at");
    check(errors.size() == 2 && hub.gets == 6,
          "discover: a repository and a publisher that could not be read are named, the embedding and gated "
          "repositories never listed");
    const CatalogEntry de = discovered_entry(ep, found[0], found[0].variants[0]);
    check(de.id == "hf:alpha/Big-MoE-GGUF/Q4_K_M/Big-MoE-Q4_K_M-00001-of-00002.gguf" && de.files.size() == 2 &&
              de.files[0].url == ep + "/alpha/Big-MoE-GGUF/resolve/" + sha_a +
                                     "/Q4_K_M/Big-MoE-Q4_K_M-00001-of-00002.gguf?download=true" &&
              de.files[0].sha256.size() == 64 && de.quant == "Q4_K_M",
          "discover: the entry has the id /api/hf/add gives it, and its files are pinned to the commit");
    const json dj = discovered_json(ep, found[0]);
    check(dj["id"] == "hf:alpha/Big-MoE-GGUF" && dj["bytes"] == 2000 && dj["revision"] == sha_a &&
              dj["files"].size() == 2 && dj["publisher"] == "alpha" && dj["variants"].size() == 2 &&
              dj["variants"][0]["id"] == de.id && dj["variants"][1]["quant"] == "Q8_0",
          "discover: the answer's object is the family, its shown variant's entry, every variant and where it "
          "came from");
    s2.rules.max_entries = 1;
    found = discover_models(hub, ep, s2, stop, errors);
    check(found.size() == 1 && found[0].publisher == "alpha", "discover: the list is capped at max_entries");
    s2.rules.max_entries = 32;

    // The same release from two publishers is one family, the first publisher's.
    FakeHub hub2;
    const std::string tree = R"([{"type":"file","path":"Big-MoE-Q4_K_M.gguf","size":1000}])";
    hub2.pages[hf_author_url(ep, "alpha", "downloads", 4)] = R"([{"id":"alpha/Big-MoE-GGUF","gated":false,"sha":")" +
                                                             sha_a +
                                                             R"(","tags":["base_model:quantized:Maker/Big-MoE"]}])";
    hub2.pages[hf_author_url(ep, "beta", "likes", 4)] =
        R"([{"id":"beta/Big-MoE-GGUF","gated":false,"sha":")" + sha_b +
        R"(","tags":["base_model:quantized:maker/Big-MoE"]},{"id":"beta/Fork-GGUF","gated":false,"sha":")" + sha_c +
        R"(","tags":["base_model:quantized:Other/Fork"]},{"id":"beta/Lost-GGUF","gated":false,"sha":")" + sha_c +
        R"(","tags":["base_model:quantized:Gone/Model"]}])";
    // The lineage: Maker's model is a fine-tune of Maker's base, trained from nothing; Other's is a
    // fine-tune of Maker's model (an uncensored re-release, say); Gone's page cannot be read.
    hub2.pages[hf_model_tags_url(ep, "Maker/Big-MoE")] =
        R"({"tags":["base_model:finetune:Maker/Big-MoE-Base"],"createdAt":"2026-10-01T00:00:00.000Z"})";
    hub2.pages[hf_model_tags_url(ep, "Maker/Big-MoE-Base")] = R"({"tags":["transformers"]})";
    hub2.pages[hf_model_tags_url(ep, "Other/Fork")] = R"({"tags":["base_model:finetune:Maker/Big-MoE"]})";
    hub2.pages[ep + "/api/models/alpha/Big-MoE-GGUF/tree/" + sha_a + "?recursive=true"] = tree;
    hub2.pages[ep + "/api/models/beta/Big-MoE-GGUF/tree/" + sha_b + "?recursive=true"] = tree;
    DiscoverSources s3;
    s3.rules.repos_per_publisher = 4;
    s3.publishers = {{"alpha", 0, ""}, {"beta", 0, "likes"}};
    errors.clear();
    const std::vector<DiscoveredModel> once = discover_models(hub2, ep, s3, stop, errors);
    check(once.size() == 1 && once[0].repo == "alpha/Big-MoE-GGUF",
          "discover: one family per base model, the first publisher's; a fork of a model made by someone else is "
          "never listed");
    check(errors.size() == 1 && errors[0].rfind("Gone/Model: ", 0) == 0,
          "discover: a base model whose page cannot be read is named, and its repository left out");
    check(parse_site_time("2026-10-01T00:00:00.000Z") == 1790812800 && parse_site_time("1970-01-01T00:00:00Z") == 0 &&
              parse_site_time("not a date") == 0,
          "discover: the site's dates read as Unix seconds");
    s3.rules.max_age_days = 30;
    errors.clear();
    check(discover_models(hub2, ep, s3, stop, errors, parse_site_time("2026-10-20T00:00:00Z")).size() == 1 &&
              discover_models(hub2, ep, s3, stop, errors, parse_site_time("2026-12-20T00:00:00Z")).empty(),
          "discover: a model released longer ago than max_age_days is left out, a recent one kept");
    s3.rules.max_age_days = 0;

    DiscoveredModel back;
    check(discovered_from_record(discovered_record(found[0]), back) && back.variants.size() == 2 &&
              back.variants[0].name == found[0].variants[0].name && back.variants[0].bytes == 2000 &&
              back.variants[0].files.size() == 2 && back.revision == sha_a && back.variants[0].quant == "Q4_K_M",
          "discover: a kept record reads back as the family it was");
    json bad = discovered_record(found[0]);
    bad["variants"][0]["files"][0]["path"] = "../../etc/x.gguf";
    check(!discovered_from_record(bad, back), "discover: a kept record whose path climbs out is refused");

    // The kept list: answered from memory, refreshed when stale, kept on disk across starts.
    s2.rules.max_entries = 32;
    const fs::path cache = fs::temp_directory_path() / ("bmoe-discover-test-" + std::to_string(std::rand()) + ".json");
    std::time_t t = 1000000;
    const auto clock = [&t] { return t; };
    {
        Discovery d(hub, ep, cache.u8string(), {}, clock);
        check(!d.snapshot(false).configured, "discover: no sources, nothing is discovered");
        d.configure(s2);
        d.refresh_now();
        const Discovery::Snapshot s = d.snapshot(false);
        check(s.models.size() == 2 && !s.stale && !s.refreshing && s.fetched_at == t && s.error.empty(),
              "discover: a refresh is the answer, fresh");
        CatalogEntry e;
        check(d.entry(de.id, e) && e.files.size() == 2 && !d.entry("hf:nope/x.gguf", e),
              "discover: a discovered variant's entry is found by its id, for the header check");
        DiscoveredModel f;
        check(d.family("hf:alpha/Big-MoE-GGUF", f) && f.variants.size() == 2 && !d.family(de.id, f),
              "discover: a family is found by its own id, which is no variant's");
    }
    check(fs::exists(cache), "discover: the answer is kept in the data folder");
    FakeHub offline;
    {
        Discovery d(offline, ep, cache.u8string(), {}, clock);
        d.configure(s2);
        Discovery::Snapshot s = d.snapshot(false);
        check(s.models.size() == 2 && !s.stale && !s.refreshing && offline.gets == 0,
              "discover: the kept answer is there at the next start, with nothing asked of the network");
        t += k_discover_ttl_seconds;
        d.refresh_now();
        s = d.snapshot(false);
        check(s.models.size() == 2 && !s.error.empty(),
              "discover: offline, a refresh keeps the last answer and says why it found nothing");
        check(s.stale && !s.refreshing, "discover: stale, but a failure this recent is not retried at once");
        t += k_discover_retry_seconds;
        s = d.snapshot(false);
        check(s.stale && s.refreshing, "discover: stale and past the retry wait, a refresh starts in the background");
        d.cancel();
        check(d.snapshot(false).models.size() == 2, "discover: the list stands while and after it refreshes");
    }
    {
        DiscoverSources other = s2;
        other.publishers.pop_back();
        Discovery d(offline, ep, cache.u8string(), {}, clock);
        d.configure(other);
        const Discovery::Snapshot s = d.snapshot(false);
        check(s.models.size() == 2 && s.stale, "discover: an answer kept for other sources is shown but stale");
        d.cancel();
    }
    std::error_code ec;
    fs::remove(cache, ec);
}

// Which variant of a family is offered here (model_pick.h): the rule over the checks alone, and the
// profile a variant is priced on before its own header is read.
static void model_pick_tests() {
    const auto vc = [](uint64_t bytes, bool runs, bool priced = false, double tok_s = 0) {
        VariantCheck c;
        c.bytes = bytes;
        c.runs = runs;
        c.priced = priced;
        c.tok_s = tok_s;
        return c;
    };
    check(k_reading_tok_s == 8.0, "pick: the reader's pace is one constant");
    {
        ModelProfile w;
        w.ok = w.is_moe = true;
        w.n_params = 100;
        w.expert_params = 100;
        w.expert_bytes = 20; // 100 expert parameters in 20 bytes
        w.file_bytes = 60;
        check(std::fabs(weight_bits(w) - 1.6) < 1e-9, "offer: a MoE's bits are its experts', not the file's");
        w.is_moe = false;
        check(std::fabs(weight_bits(w) - 4.8) < 1e-9, "offer: a dense model's are the whole file's");
    }
    check(offer_here(4.5, true, false, 20ull << 30, 8ull << 30).ok, "offer: a MoE past memory is offered (it streams)");
    check(!offer_here(1.6, true, false, 10ull << 30, 64ull << 30).ok &&
              offer_here(1.6, true, false, 10ull << 30, 64ull << 30).why.find("1.6 bits") != std::string::npos,
          "offer: fewer than two bits a weight is not, and says so");
    check(offer_here(2.0, true, false, 1, 0).ok && offer_here(0, true, false, 1, 0).ok &&
              offer_here(1.1, false, false, 1, 0).ok,
          "offer: two bits is, bits unknown pass, and a model made below two bits (no floor) passes");
    check(!offer_here(4.5, true, true, 9ull << 30, 8ull << 30).ok &&
              offer_here(4.5, true, true, 7ull << 30, 8ull << 30).ok && offer_here(4.5, true, true, 9ull << 30, 0).ok,
          "offer: a dense model only where it fits what the process may hold; a budget unknown passes");
    check(pick_variant({vc(1, true, true, 30), vc(2, true, true, 12), vc(3, true, true, 6), vc(4, false)}) == 1,
          "pick: the largest variant at a reader's pace is taken");
    check(pick_variant({vc(1, true, true, 5), vc(2, true, true, 3), vc(3, false)}) == 0,
          "pick: none at a reader's pace, the fastest that runs is taken");
    check(pick_variant({vc(1, true), vc(2, true), vc(3, false)}) == 1,
          "pick: a machine not measured yet takes the largest that runs and fits the disk");
    check(pick_variant({vc(1, false), vc(2, false)}) == -1, "pick: nothing that runs, nothing is picked");
    check(pick_variant({}) == -1, "pick: an empty family picks nothing");

    // The estimates say the largest is good; its own header says it is not: the pick steps down, and the
    // next is confirmed in turn.
    std::vector<VariantCheck> est = {vc(1, true, true, 20), vc(2, true, true, 10), vc(3, true, true, 9)};
    std::vector<size_t> asked;
    int confirmed = 0;
    bool failed = false;
    int i = pick_confirmed(
        est,
        [&](size_t k, VariantCheck & c) {
            asked.push_back(k);
            if (k == 2) c.tok_s = 7;
            if (k == 1) c.runs = false;
            return true;
        },
        confirmed, failed);
    check(i == 0 && !failed && confirmed == 3 && asked == std::vector<size_t>{2, 1, 0},
          "pick: a confirmation that fails the rule steps to the next smaller and confirms it");
    asked.clear();
    i = pick_confirmed(
        est,
        [&](size_t k, VariantCheck &) {
            asked.push_back(k);
            return true;
        },
        confirmed, failed);
    check(i == 2 && confirmed == 1 && asked.size() == 1, "pick: a confirmed pick ends with one header read");
    i = pick_confirmed(est, [](size_t, VariantCheck &) { return false; }, confirmed, failed);
    check(i == -1 && failed, "pick: a header that cannot be read is an error, not a pick");
    int calls = 0;
    i = pick_confirmed(
        {vc(1, true, true, 9), vc(2, true, true, 9), vc(3, true, true, 9), vc(4, true, true, 9)},
        [&](size_t, VariantCheck & c) {
            ++calls;
            c.runs = false;
            return true;
        },
        confirmed, failed);
    check(i == -1 && calls == 4, "pick: the confirmations are bounded by the family's size");

    ModelProfile m;
    m.ok = true;
    m.file_bytes = 1000;
    m.dense_bytes = 200;
    m.expert_bytes = 800;
    m.token_cycle_bytes = 100;
    m.n_params = 42;
    m.layer_dense_bytes = {10, 20};
    m.groups[0].bytes = 400;
    m.groups[0].bytes_per_token = 40;
    const ModelProfile h = scaled_profile(m, 0.5);
    check(h.file_bytes == 500 && h.dense_bytes == 100 && h.expert_bytes == 400 && h.token_cycle_bytes == 50 &&
              h.layer_dense_bytes[1] == 10 && h.groups[0].bytes == 200 && h.groups[0].bytes_per_token == 20 &&
              h.n_params == 42,
          "pick: a variant's profile is the header's bytes scaled to its size, its parameters kept");
}

static void device_picture_tests() {
    std::ifstream f(BMOE_DEVICES_PATH);
    check(f.good(), "catalog/devices.json is readable");
    const json catalog = json::parse(f, nullptr, false);
    DevicePictures pics;
    const std::vector<std::string> warnings = pics.load(catalog);
    check(warnings.empty(), "every shipped picture row loads");
    const auto id_of = [&](const char * kind, const char * desc, const char * backend = "") {
        const json p = pics.find(kind, desc, "", backend);
        return p.is_object() ? p.value("src", std::string()) : std::string();
    };
    // Every shipped picture is a drawing of the kind of part; the NPU is told by its backend.
    check(id_of("card", "NVIDIA GeForce RTX 4070") == "devices/card.svg", "a card");
    check(id_of("cpu", "AMD Ryzen 7 7700X 8-Core Processor") == "devices/cpu.svg", "a processor");
    check(id_of("shared", "Apple M2") == "devices/shared.svg", "a chip that shares its memory");
    check(id_of("shared", "Hexagon", "HTP") == "devices/npu.svg", "an NPU by its backend");
    check(id_of("storage", "") == "devices/storage.svg", "the machine's storage");
    check(id_of("memory", "") == "devices/memory.svg", "the machine's memory");

    // A row's pattern, and the first match winning, on a table of its own: the specific row before
    // its kind's fallback, a photograph with its credit.
    DevicePictures rules;
    const json table = {
        {"pictures", json::array({{{"id", "rtx"},
                                   {"match", {{"kind", "card"}, {"description", "RTX 40\\d\\d"}}},
                                   {"src", "devices/rtx.jpg"},
                                   {"credit", "Someone"}},
                                  {{"id", "card"}, {"match", {{"kind", "card"}}}, {"src", "devices/card.svg"}}})}};
    check(rules.load(table).empty() && rules.size() == 2, "a table of two rows loads");
    const json rtx = rules.find("card", "NVIDIA GeForce RTX 4070");
    check(rtx.value("src", std::string()) == "devices/rtx.jpg" && rtx.value("credit", std::string()) == "Someone",
          "the specific row wins, with its credit");
    check(rules.find("card", "Some card nobody listed").value("src", std::string()) == "devices/card.svg",
          "an unknown card falls back");
    check(rules.find("cpu", "AMD Ryzen").is_null(), "no row for a kind, no picture");

    DevicePictures bad;
    const json rows = {
        {"pictures", json::array({{{"id", "up"}, {"src", "../etc/passwd"}},
                                  {{"id", "abs"}, {"src", "/abs.png"}},
                                  {{"id", "re"}, {"src", "x.png"}, {"match", {{"description", "("}}}}})}};
    check(bad.load(rows).size() == 3 && bad.size() == 0, "unsafe or broken rows are refused, each said");

    json body = {{"devices", json::array({{{"name", "CUDA0"}, {"kind", "card"}, {"description", "RTX 5090"}}})},
                 {"host", json::object()}};
    pics.decorate(body);
    check(body["devices"][0]["picture"].value("src", "") == "devices/card.svg", "decorate names the device's picture");
    check(body["host"].contains("memory_picture") && body["host"].contains("storage_picture"),
          "and the machine's parts");
}

// A tried change, said in a person's words: the speed from the plan's own price, the memory against
// what is free, and the settings the rules moved around it.
static void plan_effect_tests() {
    const auto body = [](double s, uint64_t held, const char * cache) {
        return json{
            {"predicted", {{"s_per_token", s}}},
            {"memory", {{"pools", json::array({{{"name", "host"}, {"held_bytes", held}, {"cap_bytes", 8ull << 30}}})}}},
            {"decisions", json::array({{{"knob", "cache-mb"}, {"group", "set"}, {"value", cache}},
                                       {{"knob", "ubatch"}, {"group", "set"}, {"value", "512"}}})}};
    };
    const json base = body(0.05, 6ull << 30, "5000");
    json e = plan_effects(base, body(0.1, 3ull << 30, "1500"), {"cache-mb"});
    check(e.size() == 2 && e[0]["code"] == "speed" && e[0]["tone"] == "warn" &&
              e[0]["text"].get<std::string>().find("50% slower") != std::string::npos,
          "half the rate is 50% slower");
    check(e[1]["code"] == "memory" && e[1]["tone"] == "ok", "fits");
    e = plan_effects(base, body(0.05, 9ull << 30, "12000"), {"cache-mb"});
    check(e[0]["tone"] == "" && !e[0].contains("after") &&
              e[0]["text"].get<std::string>().find("no estimate") != std::string::npos && e[1]["tone"] == "err",
          "a price the change does not move is no estimate, not the same speed; over the memory");
    e = plan_effects(base, body(0.0505, 6ull << 30, "4900"), {"cache-mb"});
    check(e[0]["tone"] == "ok" && e[0]["text"].get<std::string>().find("same speed") != std::string::npos,
          "a price that moved by 1% is about the same speed");
    json moved = body(0.05, 6ull << 30, "5000");
    moved["decisions"][1]["value"] = "256";
    e = plan_effects(base, moved, {"threads"});
    check(e.back()["code"] == "moved" && e.back()["moved"][0]["knob"] == "ubatch",
          "a setting the rules moved is named");
}

// The chat endpoint's stream (OpenAiChatStream): the first chunk names the role, later ones append,
// text the parser took back goes out whole with bmoe.reset, the end closes the gap to the answer
// and ends with [DONE], and structured output holds a split code point back.
static void chat_stream_tests() {
    ChatResponseMeta meta;
    meta.id = "chatcmpl-1";
    meta.model = "m";
    OpenAiChatRequest req;
    const auto token = [](const std::string & text, const std::string & reasoning) {
        TokenMetrics m;
        m.text = text;
        m.reasoning = reasoning;
        return m;
    };
    const auto chunks = [](const std::string & frames) {
        std::vector<json> out;
        size_t at = 0;
        while ((at = frames.find("data: ", at)) != std::string::npos) {
            const size_t end = frames.find("\n\n", at);
            const std::string body = frames.substr(at + 6, end - at - 6);
            out.push_back(body == "[DONE]" ? json("[DONE]") : json::parse(body));
            at = end;
        }
        return out;
    };
    OpenAiChatStream s(meta, req);
    check(s.start().empty(), "chat stream: nothing before the first token");
    std::vector<json> c = chunks(s.on_token(token("Hel", "")));
    check(c.size() == 1 && c[0]["choices"][0]["delta"].value("role", "") == "assistant" &&
              c[0]["choices"][0]["delta"].value("content", "") == "Hel",
          "chat stream: the first chunk names the role and carries the text");
    c = chunks(s.on_token(token("Hello", "")));
    check(c.size() == 1 && c[0]["choices"][0]["delta"].value("content", "") == "lo" &&
              !c[0]["choices"][0]["delta"].contains("role") && !c[0].contains("bmoe"),
          "chat stream: a token appends what it adds");
    check(chunks(s.on_token(token("Hello", ""))).empty(), "chat stream: a token that adds nothing sends nothing");
    c = chunks(s.on_token(token("", "Hello")));
    check(c.size() == 1 && c[0]["bmoe"].value("reset", false) &&
              c[0]["choices"][0]["delta"].value("reasoning_content", "") == "Hello",
          "chat stream: text the parser took back goes out whole, marked reset");
    RunResult r;
    r.generated_text = "Hi";
    r.reasoning_text = "Hello";
    c = chunks(s.finish(r, "stop"));
    check(c.size() == 3 && c[0]["choices"][0]["delta"].value("content", "") == "Hi" && !c[0].contains("bmoe") &&
              c[1]["choices"][0].value("finish_reason", "") == "stop" && c[1]["bmoe"].contains("summary") &&
              c[2] == json("[DONE]"),
          "chat stream: the end closes the gap to the answer, then the finish chunk and [DONE]");
    c = chunks(OpenAiChatStream::error(500, "boom", "failed"));
    check(c.size() == 2 && c[0]["error"].value("message", "") == "boom" && c[1] == json("[DONE]"),
          "chat stream: a failed turn ends with its error and [DONE]");
    check(s.on_progress(PrefillProgress{}).empty(), "chat stream: no progress unless the request asked");

    OpenAiChatRequest structured;
    structured.turn.json_schema = "{}";
    structured.include_usage = true;
    OpenAiChatStream js(meta, structured);
    c = chunks(js.on_token(token("{\"a\":\"\xC3", "")));
    check(c.size() == 1 && c[0]["choices"][0]["delta"].value("content", "") == "{\"a\":\"",
          "chat stream: structured output holds a split code point back");
    RunResult done;
    done.generated_text = "{\"a\":\"\xC3\xA9\"}";
    c = chunks(js.finish(done, "stop"));
    check(c.size() == 4 && c[0]["choices"][0]["delta"].value("content", "") == "\xC3\xA9\"}" &&
              c[2].contains("usage") && c[3] == json("[DONE]"),
          "chat stream: the rest of the answer, the usage chunk asked for, and [DONE]");
}

// Every engine parameter the server names (param_keys.h) is a key of the parameter table.
static void param_key_tests() {
    for (const char * k : param_key::all)
        check(find_param(k) != nullptr, std::string("param key '") + k + "' is a row of the parameter table");
}

// The server's command line (server_options.h): a flag missing its value is refused with a code,
// never an exit, and which of its flags take a path is the table's to say.
static void server_options_tests() {
    const auto parse = [](std::vector<const char *> args) {
        args.insert(args.begin(), "bmoe-server");
        Options o;
        return parse_args((int) args.size(), const_cast<char **>(args.data()), o);
    };
    check(parse({"--port"}) == 1, "options: a flag missing its value is refused with 1");
    check(parse({"--hf-endpoint", "ftp://x"}) == 2, "options: a refused value answers 2");
    check(parse({"--port", "9000", "--port-fallback", "--no-auto"}) == -1, "options: valid flags go on");
    {
        std::vector<const char *> args{"bmoe-server", "--scan-dir", "a", "--scan-dir", "b", "--no-isolated-probes"};
        Options o;
        check(parse_args((int) args.size(), const_cast<char **>(args.data()), o) == -1 && o.scan_dirs.size() == 2 &&
                  !o.isolated_probes,
              "options: a repeatable flag collects, a switch sets");
    }
    check(server_flag_takes_path("--models-dir") && server_flag_takes_path("--api-key-file") &&
              server_flag_takes_path("--log-file") && !server_flag_takes_path("--port-file") &&
              !server_flag_takes_path("--host") && !server_flag_takes_path("--model"),
          "options: the server's path flags are the table's Path rows");
}

// An image larger than k_max_image_bytes is refused by the rule every protocol applies.
static void image_limit_tests() {
    ChatMessage msg{"user", ""};
    ChatImage im;
    im.bytes.assign(k_max_image_bytes, 'x');
    msg.images.push_back(im);
    std::string err;
    check(images_allowed(msg, err), "image limit: an image of the limit is taken");
    msg.images[0].bytes.push_back('x');
    check(!images_allowed(msg, err) && err.find("MiB") != std::string::npos,
          "image limit: one byte past it is refused");
}

int main() {
    thermal_tests();
    service_tests();
    protocol_tests();
    block_stream_tests();
    tool_call_stream_tests();
    anthropic_tests();
    responses_tests();
    queue_tests();
    settings_tests();
    planning_config_tests();
    plan_layer_model_tests();
    per_model_settings_tests();
    json_tests();
    access_tests();
    llama_compat_tests();
    request_sampling_tests();
    text_completion_tests();
    file_tests();
    decide_tests();
    model_files_tests();
    hf_tests();
    calibration_tests();
    run_log_tests();
    load_notice_tests();
    header_facts_tests();
    discover_tests();
    model_pick_tests();
    device_picture_tests();
    plan_effect_tests();
    plan_view_tests();
    catalog_tests();
    download_tests();
    event_bus_tests();
    keepalive_tests();
    client_watch_tests();
    url_entry_tests();
    model_delete_tests();
    hf_cache_tests();
#if !defined(_WIN32)
    hf_hub_dir_tests();
#endif
    model_folders_tests();
    chat_stream_tests();
    param_key_tests();
    server_options_tests();
    image_limit_tests();
    if (failures) {
        std::printf("\n%d check(s) FAILED\n", failures);
        return 1;
    }
    std::printf("\nall server policy checks passed\n");
    return 0;
}
