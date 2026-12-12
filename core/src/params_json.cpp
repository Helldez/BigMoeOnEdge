// The parameter table as JSON: the form a settings screen renders (params_json) and a run's values
// (config_json). The rows themselves are params.cpp's.

#include "bmoe/params.h"

#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <string>
#include <vector>

namespace bmoe {

namespace {

void json_str(std::string & o, const std::string & s) {
    o += '"';
    for (char c : s) {
        switch (c) {
        case '"':
            o += "\\\"";
            break;
        case '\\':
            o += "\\\\";
            break;
        case '\n':
            o += "\\n";
            break;
        case '\r':
            o += "\\r";
            break;
        case '\t':
            o += "\\t";
            break;
        default:
            if ((unsigned char) c < 0x20) {
                char b[8];
                std::snprintf(b, sizeof(b), "\\u%04x", c);
                o += b;
            } else
                o += c;
        }
    }
    o += '"';
}

// A value in its JSON type: numbers and booleans bare, everything else (paths, choices, "auto") as
// a string, so a form reads `default` without knowing the parameter.
void json_value(std::string & o, const ParamDesc & d, const std::string & v) {
    const bool numeric = (d.type == ParamType::Int || d.type == ParamType::Float) && v != "auto";
    if (d.type == ParamType::Bool || numeric)
        o += v;
    else
        json_str(o, v);
}

void json_num(std::string & o, double v) {
    char b[40];
    std::snprintf(b, sizeof(b), "%.17g", v);
    o += b;
}

// The CPU by what it declares itself (ggml reads the processor's own brand string), or nothing
// where it declares no more than a backend's name.
std::string cpu_model(const std::vector<ParamDevice> & devices) {
    for (const ParamDevice & d : devices) {
        if (!d.is_cpu) continue;
        std::string a = d.description, b = d.name;
        for (char & ch : a)
            ch = (char) std::tolower((unsigned char) ch);
        for (char & ch : b)
            ch = (char) std::tolower((unsigned char) ch);
        if (a.find_first_not_of(" \t") == std::string::npos || a == b || a == "cpu") return "";
        return d.description;
    }
    return "";
}

// The machine's cards, each once, in the order the backends registered them. Two backends that drive
// one card (CUDA and Vulkan on one board) declare the same physical id: the card is one, listed once
// per backend, and where it joins others it runs on the one a plan keeps for it (`preferred`), else the
// first registered - the one llama.cpp keeps when nothing says otherwise. A device that declares no
// physical id (#421) is an entry of its own, which its backend's name tells apart. Entries a person
// would read alike (one model of card, on the same backends) are numbered in that same order, "(1)",
// "(2)"; each one-backend entry names its backend: "NVIDIA GeForce RTX 3060 (1), CUDA".
struct Card {
    std::vector<const ParamDevice *> drivers; // registration order
    const ParamDevice * chosen = nullptr;
};

std::vector<Card> machine_cards(const std::vector<ParamDevice> & devices) {
    std::vector<Card> cards;
    for (const ParamDevice & dev : devices) {
        if (dev.is_cpu || dev.name.empty()) continue;
        Card * same = nullptr;
        for (Card & c : cards)
            if (!dev.physical_id.empty() && c.drivers.front()->physical_id == dev.physical_id) same = &c;
        if (same)
            same->drivers.push_back(&dev);
        else
            cards.push_back(Card{{&dev}, nullptr});
    }
    for (Card & c : cards) {
        c.chosen = c.drivers.front();
        for (const ParamDevice * d : c.drivers)
            if (d->preferred) {
                c.chosen = d;
                break;
            }
    }
    return cards;
}

// The words for each card, in machine_cards() order: its own name, numbered where another reads alike.
std::vector<std::string> card_names(const std::vector<Card> & cards) {
    auto named = [](const ParamDevice & dev) { return dev.description.empty() ? dev.name : dev.description; };
    auto signature = [&](const Card & c) {
        std::string s = named(*c.drivers.front());
        for (const ParamDevice * d : c.drivers)
            s += '\n' + d->backend;
        return s;
    };
    std::vector<std::string> out;
    for (const Card & c : cards) {
        size_t alike = 0, place = 0;
        for (const Card & o : cards)
            if (signature(o) == signature(c)) {
                ++alike;
                if (&o == &c) place = alike;
            }
        out.push_back(named(*c.drivers.front()) + (alike > 1 ? " (" + std::to_string(place) + ")" : ""));
    }
    return out;
}

ParamChoice device_choice(const ParamDevice & d, const std::string & name) {
    ParamChoice c{d.name, d.backend.empty() ? name : name + ", " + d.backend};
    c.verdict = d.verdict;
    c.verdict_why = d.verdict_why;
    return c;
}

// Every device by its backend's own name (a card two backends drive, once per backend), the
// processor first where asked: what a row naming devices one by one stores.
std::vector<ParamChoice> each_device(const std::vector<ParamDevice> & devices, bool with_cpu) {
    std::vector<ParamChoice> out;
    const std::string cpu = cpu_model(devices);
    if (with_cpu)
        for (const ParamDevice & d : devices)
            if (d.is_cpu) out.push_back({d.name, cpu.empty() ? "Processor" : cpu + " (processor)"});
    const std::vector<Card> cards = machine_cards(devices);
    const std::vector<std::string> names = card_names(cards);
    for (size_t i = 0; i < cards.size(); ++i)
        for (const ParamDevice * d : cards[i].drivers)
            out.push_back(device_choice(*d, names[i]));
    return out;
}

// Past this many cards the sets of them are too many for a menu: it lists each card and all of them,
// and any other set is typed.
constexpr size_t k_cards_combined_max = 3;

// The cards that may hold together, two or more at a time, each by the backend a plan keeps for it.
std::vector<ParamChoice> card_sets(const std::vector<ParamDevice> & devices) {
    const std::vector<Card> cards = machine_cards(devices);
    const std::vector<std::string> names = card_names(cards);
    const size_t n = cards.size();
    std::vector<ParamChoice> out;
    if (n < 2) return out;
    const auto set_of = [&](unsigned mask) {
        ParamChoice c;
        for (size_t i = 0; i < n; ++i) {
            if (!(mask & (1u << i))) continue;
            c.value += (c.value.empty() ? "" : ",") + cards[i].chosen->name;
            c.label += (c.label.empty() ? "" : " + ") + names[i];
        }
        return c;
    };
    const auto size_of = [](unsigned mask) {
        size_t k = 0;
        for (; mask; mask &= mask - 1)
            ++k;
        return k;
    };
    if (n <= k_cards_combined_max) {
        for (size_t k = 2; k <= n; ++k)
            for (unsigned mask = 1; mask < (1u << n); ++mask)
                if (size_of(mask) == k) out.push_back(set_of(mask));
        return out;
    }
    ParamChoice all;
    for (const Card & c : cards)
        all.value += (all.value.empty() ? "" : ",") + c.chosen->name;
    all.label = "all " + std::to_string(n) + " cards";
    out.push_back(std::move(all));
    return out;
}

// What a row among this machine's devices offers (ParamDesc::device_choices). The CPU is always
// there, by its own name where it gives one; a card is offered by the backend's own description,
// since that is what a person recognises, and stored by its name, since that is what a run reads.
// The prompt's "no device" is not "the processor": where cards hold layers they read the prompt (the
// session lets the backends take a wide graph's matmuls), so it is named for what it is, the
// answer's devices.
std::vector<ParamChoice> device_options(const ParamDesc & row, const std::vector<ParamDevice> & devices) {
    const DeviceChoices kind = row.device_choices;
    const std::string cpu = cpu_model(devices);
    std::vector<ParamChoice> out;
    const auto add = [&out](std::vector<ParamChoice> more, const char * before) {
        for (ParamChoice & c : more) {
            c.label = before + c.label;
            out.push_back(std::move(c));
        }
    };
    switch (kind) {
    case DeviceChoices::Answer:
        out.push_back({"cpu", cpu.empty() ? "Processor only" : "Processor only: " + cpu});
        // Beside a card it is just the processor: on a machine whose GPU shares the chip's name,
        // "Apple M5 (processor) and Apple M5" says it twice.
        add(each_device(devices, false), "Processor and ");
        add(card_sets(devices), "Processor and ");
        break;
    case DeviceChoices::Prompt:
        out.push_back({"cpu", "Same as writing the answer"});
        add(each_device(devices, false), "");
        break;
    case DeviceChoices::Backends:
        out.push_back({"", row.device_none_label});
        add(each_device(devices, false), "");
        add(card_sets(devices), "");
        break;
    case DeviceChoices::One:
        out.push_back({"", row.device_none_label});
        add(each_device(devices, true), "");
        break;
    case DeviceChoices::None:
        break;
    }
    return out;
}

// A number with its unit, as a menu shows it: MiB from 1024 up in GiB.
std::string pick_label(const ParamDesc & d, const std::string & v) {
    for (const ParamSpecial & s : d.specials)
        if (s.value == v) return s.label;
    if (d.unit == "MiB") {
        const double mib = std::strtod(v.c_str(), nullptr);
        if (mib >= 1024) {
            char b[40];
            std::snprintf(b, sizeof(b), "%g GiB", mib / 1024.0);
            return b;
        }
    }
    if (v == "auto") return "auto";
    // A count of threads beside "Compute threads" needs no unit, and "1 threads" is no word.
    return d.unit.empty() || d.unit == "threads" ? v : v + " " + d.unit;
}

// The values a form's menu offers: a choice's own, the machine's devices, or the row's picks that
// this machine and the row's bounds allow.
std::vector<ParamChoice> options_of(const ParamDesc & d, const ParamMachine & m) {
    if (d.device_choices != DeviceChoices::None && !m.devices.empty()) return device_options(d, m.devices);
    if (d.type == ParamType::Choice) return d.choices;
    std::vector<ParamChoice> out;
    const bool numeric = d.type == ParamType::Int || d.type == ParamType::Float;
    if (d.accepts_auto && numeric && !d.picks.empty()) out.push_back({"auto", "Sized at load"});
    for (const std::string & v : d.picks) {
        if (!numeric) {
            out.push_back({v, v});
            continue;
        }
        const double x = std::strtod(v.c_str(), nullptr);
        bool special = false;
        for (const ParamSpecial & s : d.specials)
            special = special || s.value == v;
        if ((d.bounded || d.bounded_below) && x < d.min && !special) continue;
        if (d.bounded && x > d.max && !special) continue;
        if (d.unit == "threads" && m.threads > 0 && x > m.threads) continue;
        if (d.unit == "MiB" && m.memory_bytes > 0 && x * 1024.0 * 1024.0 >= (double) m.memory_bytes) continue;
        out.push_back({v, pick_label(d, v)});
    }
    return out;
}

void json_choices(std::string & o, const std::vector<ParamChoice> & list) {
    o += '[';
    for (size_t i = 0; i < list.size(); ++i) {
        if (i) o += ',';
        o += "{\"value\":";
        json_str(o, list[i].value);
        o += ",\"label\":";
        json_str(o, list[i].label);
        if (!list[i].verdict.empty()) {
            o += ",\"verdict\":{\"badge\":";
            json_str(o, list[i].verdict);
            o += ",\"why\":";
            json_str(o, list[i].verdict_why);
            o += '}';
        }
        o += '}';
    }
    o += ']';
}

void json_effect(std::string & o, const char * label, const std::string & text) {
    o += "{\"label\":";
    json_str(o, label);
    o += ",\"text\":";
    json_str(o, text);
    o += '}';
}

} // namespace

std::string params_json(const RunConfig & defaults) {
    return params_json(defaults, {});
}

std::vector<ParamChoice> device_labels(const std::vector<ParamDevice> & devices) {
    return each_device(devices, true);
}

std::string params_json(const RunConfig & defaults, const ParamMachine & machine) {
    std::string o = "[";
    bool first = true;
    for (const ParamDesc & d : params()) {
        // A row whose choices are the machine's devices is a choice among them once the caller knows
        // them; without them it reads as the table has it.
        const bool on_devices = d.device_choices != DeviceChoices::None && !machine.devices.empty();
        const std::vector<ParamChoice> options = options_of(d, machine);
        if (!first) o += ',';
        first = false;
        o += "{\"key\":";
        json_str(o, d.key);
        o += ",\"label\":";
        json_str(o, d.label);
        o += ",\"type\":";
        json_str(o, param_type_name(on_devices ? ParamType::Choice : d.type));
        o += ",\"group\":";
        json_str(o, param_group_name(d.group));
        o += ",\"group_label\":";
        json_str(o, param_group_label(d.group));
        o += ",\"group_help\":";
        json_str(o, param_group_help(d.group));
        o += ",\"group_order\":";
        o += std::to_string((int) d.group);
        o += ",\"group_place\":";
        json_str(o, param_group_place(d.group));
        if (*param_group_part(d.group)) {
            o += ",\"group_part\":";
            json_str(o, param_group_part(d.group));
        }
        if (param_group_read_only(d.group)) o += ",\"group_read_only\":true";
        o += ",\"level\":";
        json_str(o, param_level_name(d.level));
        o += ",\"scope\":";
        json_str(o, param_scope_name(d.scope));
        o += d.form ? ",\"form\":true" : ",\"form\":false";
        o += ",\"help\":";
        json_str(o, on_devices && !d.device_help.empty() ? d.device_help : d.help);
        if (!d.details.empty()) {
            o += ",\"details\":";
            json_str(o, d.details);
        }
        o += ",\"flag\":";
        json_str(o, d.flag);
        if (!d.short_flag.empty()) {
            o += ",\"short\":";
            json_str(o, d.short_flag);
        }
        if (!d.switches.empty()) {
            o += ",\"switches\":[";
            for (size_t i = 0; i < d.switches.size(); ++i) {
                if (i) o += ',';
                o += "{\"flag\":";
                json_str(o, d.switches[i].flag);
                o += ",\"value\":";
                json_str(o, d.switches[i].value);
                o += d.switches[i].deprecated ? ",\"deprecated\":true}" : "}";
            }
            o += ']';
        }
        if (!options.empty()) {
            o += ",\"choices\":";
            json_choices(o, options);
            // Another value may be typed: any number or text, and a set of cards the menu leaves out.
            if ((d.type != ParamType::Choice && !on_devices) ||
                (on_devices && machine_cards(machine.devices).size() > k_cards_combined_max))
                o += ",\"custom\":true";
        }
        if (!d.more.empty() || !d.less.empty()) {
            const bool flag = d.type == ParamType::Bool;
            o += ",\"effects\":[";
            json_effect(o, flag ? "On" : "Higher", d.more);
            o += ',';
            json_effect(o, flag ? "Off" : "Lower", d.less);
            o += ']';
        }
        if (d.bounded || d.bounded_below) {
            o += ",\"min\":";
            json_num(o, d.min);
        }
        if (d.bounded) {
            o += ",\"max\":";
            json_num(o, d.max);
        }
        if (d.has_typical) {
            o += ",\"typical\":{\"min\":";
            json_num(o, d.typical_min);
            o += ",\"max\":";
            json_num(o, d.typical_max);
            o += '}';
        }
        if (!d.specials.empty()) {
            o += ",\"special\":[";
            for (size_t i = 0; i < d.specials.size(); ++i) {
                if (i) o += ',';
                o += "{\"value\":";
                json_value(o, d, d.specials[i].value);
                o += ",\"label\":";
                json_str(o, d.specials[i].label);
                o += '}';
            }
            o += ']';
        }
        if (!d.unit.empty()) {
            o += ",\"unit\":";
            json_str(o, d.unit);
        }
        if (d.lossy) o += ",\"lossy\":true";
        if (d.accepts_auto) o += ",\"accepts_auto\":true";
        // No value of the person's: what the plan or the default says, in the words a form lists first.
        if (!param_group_read_only(d.group) && d.type != ParamType::Path) {
            o += ",\"automatic_label\":";
            json_str(o, std::string(param_group_place(d.group)) == "machine" ? "Automatic" : "Default");
        }
        o += ",\"default\":";
        json_value(o, d, d.get(defaults));
        o += '}';
    }
    o += ']';
    return o;
}

std::string config_json(const RunConfig & cfg) {
    std::string o = "{";
    bool first = true;
    for (const ParamDesc & d : params()) {
        if (!first) o += ',';
        first = false;
        json_str(o, d.key);
        o += ':';
        json_value(o, d, d.get(cfg));
    }
    o += '}';
    return o;
}

} // namespace bmoe
