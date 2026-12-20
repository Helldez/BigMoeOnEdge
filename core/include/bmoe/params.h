// The engine's tunables, described once.
//
// Every RunConfig field a person can set is one row of one table: its key, type, bounds, group,
// help text, and how to read and write it. The CLI parses its flags from the table and prints its
// usage from it; a front-end renders its settings form from params_json(). Adding a knob is one row
// here, instead of a flag parser, a usage line, a UI control and a settings-to-argv mapping kept in
// step by hand — the arrangement that let the Android app's settings drift from the engine.
//
// Keys are the long CLI flag without its dashes, which is also the name a planner Decision uses for
// the knob it decided, so a plan and a settings form line up without a mapping table. A flag that
// only turns something off (--no-odirect) gets the positive key (o-direct) and is a switch on it.
//
// The bounds are what a form offers, and validate() reads a run's plain ranges from these same rows,
// so the two cannot drift apart. Some upper ends are only a form's (RunConfig::tokens_max and the
// like, whose comments say so), and validate() leaves those out. validate() stays the authority:
// rules that relate two knobs (prefetch needs the cache, route-ahead excludes speculation) live
// there only, and a front-end asks it rather than re-deriving them.
//
// Not in the table, because they are not tunables of a run: the prompt (a request's payload), the
// line-protocol switch (`--progress`, an output mode of the CLI, which reaches the engine as
// RunOutputs::render_text) and the compute-trace granularity (IComputeTraceSink::layers_only(), a
// property of a diagnostics sink). Front-ends own those, and none of them is a RunConfig field.
//
// Pure policy: no llama.cpp, no I/O, no environment.
#pragma once

#include "bmoe/config.h"

#include <cstdint>
#include <functional>
#include <string>
#include <utility>
#include <vector>

namespace bmoe {

// Path and Text are both free strings; the difference is only how a form presents them.
enum class ParamType { Bool, Int, Float, Choice, Path, Text };

// Groups in the order a settings form shows them: the enum order IS the form order, sent as
// `group_order` so a form does not depend on where a group's first row sits in the table.
// In the order a form shows them. The machine's groups follow the order --auto settles them in: the
// devices, what memory holds, the prompt and the cache sharing what is left, the reads, the drafts.
enum class ParamGroup {
    Model,
    Companions, // the files used beside the model: its projector, a LoRA adapter
    Generation,
    Devices,
    Sampling,
    Memory,
    Prefill,
    Cache,
    Streaming,
    Prefetch,
    Speculation,
    Lossy,
    Diagnostics
};

// How far from the defaults a person has to be to want this knob.
enum class ParamLevel {
    Basic,        // what anyone running a model sets
    Advanced,     // measured levers with a known trade-off
    Experimental, // opt-in, pending an A/B on the target device
    Debug,        // tests, diagnostics and A/B baselines; never a speed setting
};

// When a change takes effect in a running session.
enum class ParamScope {
    Request, // per generation (GenerateRequest): no reload
    Session, // fixed when the session opens: changing it reopens the session
};

// Which of the machine's own devices a row offers as its choices. The table cannot list them: they
// are whatever the backends found on the machine the front-end runs on, so params_json() is handed
// them and builds the choices there.
enum class DeviceChoices {
    None,
    Answer,   // the devices the answer is written on, beside the CPU
    Prompt,   // the one device a prompt is read on, or the CPU
    Backends, // devices by their backend's own name, several ticked: the list llama.cpp may use
    One,      // one device by its backend's own name, the processor included, or none
};

// Which file that goes with the model a row names, where it names one. The table cannot list them:
// they are whatever the front-end finds beside the model in use, so params_json() is handed them
// (ParamMachine::files) and offers the ones of the row's kind.
enum class CompanionKind {
    None,
    Drafter,   // a draft model trained for it
    DraftHead, // its prediction head, in a file of its own
    Projector, // what gives it image input
    Adapter,   // a LoRA adapter made for it
};
// Every kind a file can be, so a front-end that looks for files walks one list.
inline constexpr CompanionKind k_companion_kinds[] = {CompanionKind::Drafter, CompanionKind::DraftHead,
                                                      CompanionKind::Projector, CompanionKind::Adapter};

// A compute device as a settings form names it: what the backend calls it and what it says it is.
// Built by its constructor, positionally, never as a partial aggregate: the fields after `is_cpu` are
// optional facts, and a brace list that leaves them out is what -Wmissing-field-initializers refuses.
struct ParamDevice {
    ParamDevice() = default;
    ParamDevice(std::string name_,
                std::string description_,
                bool is_cpu_,
                std::string physical_id_ = "",
                std::string backend_ = "",
                bool preferred_ = false)
        : name(std::move(name_)), description(std::move(description_)), is_cpu(is_cpu_),
          physical_id(std::move(physical_id_)), backend(std::move(backend_)), preferred(preferred_) {}

    std::string name;        // the backend's name, which is the value a row stores
    std::string description; // the backend's own description, as a person reads it
    bool is_cpu = false;
    // Which physical card it is, as the backend declares it (empty when it does not): two backends
    // that drive one card share it, and the card is offered once.
    std::string physical_id;
    // The backend that drives it, by its registry's own name ("CUDA", "Vulkan", ...), shown beside it.
    std::string backend;
    // The backend a plan keeps for its card, where two drive one (the plan's device list): the one a
    // card's entry starts on. Without a plan, the first registered.
    bool preferred = false;
    // What a plan found against it, in the server's words, where it will not be used whatever a
    // person picks (its results did not match the processor's, its probe did not come back): `verdict`
    // short, beside the choice, and `verdict_why` the sentence. Empty without a plan or such a finding.
    std::string verdict, verdict_why;
};

// A value and its words, with a plan's verdict where it is a device.
struct ParamChoice {
    ParamChoice() = default;
    ParamChoice(std::string value_, std::string label_) : value(std::move(value_)), label(std::move(label_)) {}

    std::string value; // as typed on the command line and stored by a front-end
    std::string label; // as shown in a form
    // Entries of one physical card (one per backend that drives it) share this: of them, one is ticked.
    std::string card;
    // The plan's finding against the device (ParamDevice::verdict), shown beside the choice.
    std::string verdict, verdict_why;
};

// A bare flag that sets its parameter to a fixed value: --no-odirect sets o-direct=false, --mtp sets
// spec=mtp. A deprecated switch still parses but is left out of the usage and of to_args().
struct ParamSwitch {
    std::string flag;
    std::string value;
    bool deprecated = false;
};

// A value of a numeric parameter that means something other than its number: 0 = off, 0 = the
// model's own, 4294967295 = random. A form shows the label in place of the number.
struct ParamSpecial {
    std::string value; // as get() renders it
    std::string label; // "off", "as wide as the context"
};

struct ParamDesc {
    std::string key;   // stable identifier: the long flag without dashes
    std::string label; // short name for a form
    ParamType type = ParamType::Int;
    ParamGroup group = ParamGroup::Generation;
    ParamLevel level = ParamLevel::Advanced;
    ParamScope scope = ParamScope::Session;
    // A settings form offers it: every basic row, every advanced row of a group that shapes the
    // answer (param_group_shapes_answer), and the few deeper ones a person picks rather than the
    // plan (which devices, drafts). The rest the plan sets: a form keeps them under Advanced
    // settings, out of the way. Experimental and debug rows are never in the form itself.
    bool form = false;
    std::string help; // one paragraph, in the user's terms
    // What a form folds under the help, in a sentence or two of plain words: when to change the
    // setting and what it costs. Every row a form shows has one (#468).
    std::string details;
    // What raising the value does and what lowering it does; for a switch, what on and off do. One
    // short sentence or two each, under every number and switch of every form.
    std::string more, less;
    // Values a form lists for a number or a text, so a person picks one before typing one of their
    // own. params_json() drops those outside the bounds or beyond the machine (ParamMachine).
    std::vector<std::string> picks;

    std::string flag;       // "--cache-mb": takes a value. Empty when the parameter has only switches
    std::string short_flag; // "-m", or empty
    std::string value_hint; // "N", "F", "PATH", "N|auto", "mmap|warm|..." for the usage line
    std::vector<ParamSwitch> switches;
    std::vector<ParamChoice> choices; // Choice only

    // What a form offers; validate() decides what a run accepts. Unbounded when bounded is false.
    // bounded_below: only `min` is a limit, because the only upper one is the type's, which is no
    // range to show a person.
    bool bounded = false;
    bool bounded_below = false;
    double min = 0.0;
    double max = 0.0;
    std::string unit; // "MiB", "tokens", "" ...

    // What a person usually sets, for a form to show as the guide. Not a limit: a value outside it
    // is accepted, it is just unusual. Absent where the right value depends on the model or the
    // machine, and the plan is the guide instead.
    bool has_typical = false;
    double typical_min = 0.0;
    double typical_max = 0.0;
    std::vector<ParamSpecial> specials;

    bool lossy = false;              // changes the output: a quality trade, not an optimisation
    bool accepts_auto = false;       // an Int that also takes the literal "auto"
    bool exclusive_switches = false; // two different switches on one command line are a contradiction
    // Its choices are the machine's devices (params_json with a device list). Such a row also offers
    // "Automatic", which is no value at all: the person's value removed, so the plan decides.
    DeviceChoices device_choices = DeviceChoices::None;
    // The row names a file of this kind: a form lists the ones found and opens a file picker for another.
    CompanionKind companion = CompanionKind::None;
    // What no value of the person's is called on a form; empty: "Automatic" or "Default", by its group.
    std::string automatic_label;
    // Its help on a form that lists the machine's devices, where `help` names the flag's values.
    std::string device_help;
    // What no device means on a Backends or One row, in a form's words ("" is its value).
    std::string device_none_label;

    // Read the parameter as the string a flag would carry; write it from one. `set` rejects a
    // malformed value with a reason and leaves the config untouched.
    std::function<std::string(const RunConfig &)> get;
    std::function<bool(RunConfig &, const std::string &, std::string & err)> set;
};

// The table, in form order. Built once; the reference stays valid for the process lifetime.
const std::vector<ParamDesc> & params();

// By key, or nullptr.
const ParamDesc * find_param(const std::string & key);

const char * param_type_name(ParamType t);
const char * param_group_name(ParamGroup g);  // stable identifier, as in params_json()
const char * param_group_label(ParamGroup g); // section title for a form or a usage text: short
const char * param_group_help(ParamGroup g);  // the group in one line, under its title
// True for a group a front-end sets with a control of its own (the model file, from a model list):
// a settings form shows its value and does not edit it. The CLI sets it like any other flag.
bool param_group_read_only(ParamGroup g);
// True for a group whose rows decide what the answer is (sampling, quality trades) rather than how
// fast it comes. The plan never sets them, so a person is the only one who will: a form offers their
// advanced rows too, unless a row opts out (the seed, which replays a run rather than choosing one).
bool param_group_shapes_answer(ParamGroup g);
// Where a front-end shows the group: "answer" for what the reply is (its length, thinking, sampling,
// quality trades), set by the person in Settings; "machine" for how this machine runs it (devices,
// streaming, cache, memory, speculation, diagnostics), shown beside the plan that decides it.
const char * param_group_place(ParamGroup g);
// The part of the machine a "machine" group is about, so a front-end shows that part's picture:
// "compute", "memory" or "storage"; empty for a group about no one part (diagnostics, the answer).
const char * param_group_part(ParamGroup g);
const char * param_level_name(ParamLevel l);
const char * param_scope_name(ParamScope s);

// Match one command-line token against the table. `value` is the token after it, or nullptr when
// there is none. `matched` is false for a token the table does not know (a front-end flag), which
// the caller then handles itself.
struct FlagResult {
    bool matched = false;
    bool consumed_value = false; // the caller must skip `value`
    const ParamDesc * param = nullptr;
    const ParamSwitch * via_switch = nullptr; // set when a bare switch matched
    std::string error;                        // non-empty: matched, but the value was rejected
};
FlagResult apply_flag(RunConfig & cfg, const char * arg, const char * value);

// The table's own integer reading, for a front-end value that is not a parameter (a CLI mode's
// count, a server's port): the whole string must be the number, and it must lie in [lo, hi]. What
// atoi() would make of "4x" or "abc" is an error here, with the reason in `err`.
bool parse_int_strict(const std::string & s, long long lo, long long hi, long long & out, std::string & err);

// The config as command-line arguments: every parameter that differs from a default RunConfig, in
// table order, in the spelling apply_flag() reads back. Parsing the result into a default config
// reproduces `cfg` for every parameter the table describes — the property a "copy as command"
// button and a bench cell both depend on, and which the tests check.
std::vector<std::string> to_args(const RunConfig & cfg);

// How a person types parameter `key` at `value`, as one string in the spelling to_args() emits: the
// switch that says exactly that value ("--overlap"), or the flag and the value ("--ctx-size 4096").
// With no value, the flag that takes one ("--ubatch"). Empty for a key the table does not have.
// This is what prose that tells a person what to type is built from - the planner's rationale - so
// renaming a flag in the table cannot leave advice naming one that no longer parses.
std::string flag_spelling(const std::string & key, const std::string & value = "");

// How a front-end names a parameter in a message the engine wrote. The engine's messages (validate(),
// a session that will not open) name a setting as `{key}`, or `{key=value}` for one value of it, and
// never as a flag or a field: the CLI's user types flags, a settings form's user sees labels, and the
// engine cannot know which one is reading. Each front-end renders once, where the message leaves it.
//   Flags:  {ubatch} -> --ubatch, {spec=mtp} -> --mtp, {ctx-size=4096} -> --ctx-size 4096
//   Labels: {ubatch} -> "Batch width", {spec=mtp} -> "Speculative drafts" set to MTP head
// Braces that do not name a key of the table are left as they are, so a message quoting JSON or a
// file's own text cannot be mangled.
enum class ParamNames { Flags, Labels };
std::string name_params(const std::string & message, ParamNames how);

// The table as a JSON array, one object per parameter, with `default` read from `defaults` — so a
// front-end that resolves its own defaults (the CLI turns the cache on with streaming) can say so.
std::string params_json(const RunConfig & defaults);
// A file found to go with the model in use.
struct ParamFile {
    CompanionKind kind = CompanionKind::None;
    std::string path;
};

// What a form needs to know of the machine to offer values that fit it: its devices, its processor's
// threads and its memory (0: unknown, nothing is dropped), and the files that go with its model.
struct ParamMachine {
    std::vector<ParamDevice> devices;
    std::vector<ParamFile> files;
    int threads = 0;
    uint64_t memory_bytes = 0;
};

// The same, for the machine a form runs on. Every row a person sets from a menu carries `choices`,
// the values to offer with their words, and `custom` where another value may be typed. A row with
// device_choices offers the machine's devices: each one, by each backend that drives it. Where several
// may hold together the row says `multiple`: a form ticks them and stores their names joined by ',', or
// `empty_value` with none. Cards described alike are numbered. A form puts Automatic first (`automatic_label`), which
// removes the person's value. Without a machine it is params_json(defaults).
std::string params_json(const RunConfig & defaults, const ParamMachine & machine);
// Every device by the words a form uses for it, keyed by its name: a card as its entry reads
// ("NVIDIA GeForce RTX 3060 (1) · CUDA"), the CPU by what it declares itself ("Apple M5
// (processor)", or "Processor" where it declares nothing more than its name). What a plan's lanes
// are named by, so a row and a plan say the same.
std::vector<ParamChoice> device_labels(const std::vector<ParamDevice> & devices);

// The current value of every parameter as a JSON object keyed by parameter key.
std::string config_json(const RunConfig & cfg);

} // namespace bmoe
