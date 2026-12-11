// The parameter table as JSON: the form a settings screen renders (params_json) and a run's values
// (config_json). The rows themselves are params.cpp's.

#include "bmoe/params.h"

#include <algorithm>
#include <cstdio>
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

// What a row among this machine's devices offers (ParamDesc::device_choices).
struct DeviceRow {
    std::vector<ParamChoice> choices;
    // Several may be ticked: the value is their names joined by ',', or `empty_value` with none.
    bool multiple = false;
    std::string empty_value, empty_label;
};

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
// one card (CUDA and Vulkan on one board) declare the same physical id: the card is one entry that
// lists both backends, and its value starts on the one a plan keeps for it (`preferred`), else the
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

std::vector<ParamChoice> card_choices(const std::vector<ParamDevice> & devices) {
    const std::vector<Card> cards = machine_cards(devices);
    auto named = [](const ParamDevice & dev) { return dev.description.empty() ? dev.name : dev.description; };
    auto signature = [&](const Card & c) {
        std::string s = named(*c.drivers.front());
        for (const ParamDevice * d : c.drivers)
            s += '\n' + d->backend;
        return s;
    };
    std::vector<ParamChoice> out;
    for (const Card & c : cards) {
        size_t alike = 0, place = 0;
        for (const Card & o : cards)
            if (signature(o) == signature(c)) {
                ++alike;
                if (&o == &c) place = alike;
            }
        ParamChoice ch;
        ch.value = c.chosen->name;
        ch.verdict = c.chosen->verdict;
        ch.verdict_why = c.chosen->verdict_why;
        ch.label = named(*c.drivers.front());
        if (alike > 1) ch.label += " (" + std::to_string(place) + ")";
        if (c.drivers.size() > 1) {
            for (const ParamDevice * d : c.drivers)
                ch.backends.emplace_back(d->name, d->backend.empty() ? d->name : d->backend);
        } else if (!c.drivers.front()->backend.empty()) {
            ch.label += ", " + c.drivers.front()->backend;
        }
        out.push_back(std::move(ch));
    }
    return out;
}

// Every device by its backend's own name (a card two backends drive, once per backend), the
// processor first where asked: what a row naming devices one by one stores.
std::vector<ParamChoice> each_device(const std::vector<ParamDevice> & devices, bool with_cpu) {
    std::vector<ParamChoice> out;
    const std::string cpu = cpu_model(devices);
    if (with_cpu)
        for (const ParamDevice & d : devices)
            if (d.is_cpu) out.push_back({d.name, cpu.empty() ? "Processor" : cpu + " (processor)", {}});
    for (const ParamChoice & c : card_choices(devices)) {
        if (c.backends.empty()) {
            out.push_back({c.value, c.label, {}});
            continue;
        }
        // A card two backends drive: whichever of them runs, named with it.
        for (const auto & b : c.backends)
            out.push_back({b.first, c.label + ", " + b.second, {}});
    }
    return out;
}

// The CPU is always there, by its own name where it gives one; a card is offered by the backend's own
// description, since that is what a person recognises, and stored by its name, since that is what a
// run reads. The answer can be written on any set of cards: with two or more a form ticks them
// (`multiple`), with one it picks "the processor and that card" from a list. The prompt's "no
// device" is not "the processor": where cards hold layers they read the prompt (the session lets the
// backends take a wide graph's matmuls), so it is named for what it is, the answer's devices.
DeviceRow device_row(const ParamDesc & row, const std::vector<ParamDevice> & devices) {
    const DeviceChoices kind = row.device_choices;
    const std::vector<ParamChoice> cards = card_choices(devices);
    const std::string cpu = cpu_model(devices);
    const std::string alone = cpu.empty() ? "Processor only" : "Processor only: " + cpu;
    // The processor's own name once, where it is alone: beside a card it is just the processor (on a
    // machine whose GPU shares the chip's name, "Apple M5 (processor) and Apple M5" says it twice).
    const std::string beside = "Processor and ";
    DeviceRow r;
    if (kind == DeviceChoices::Answer && cards.size() > 1) {
        r.multiple = true;
        r.empty_value = "cpu";
        r.empty_label = alone;
        r.choices = cards;
    } else if (kind == DeviceChoices::Answer) {
        r.choices.push_back({"cpu", alone, {}});
        for (ParamChoice c : cards) {
            c.label = beside + c.label;
            r.choices.push_back(std::move(c));
        }
    } else if (kind == DeviceChoices::Prompt) {
        r.choices.push_back({"cpu", "Same as writing the answer", {}});
        for (const ParamChoice & c : cards)
            r.choices.push_back(c);
    } else if (kind == DeviceChoices::Backends) {
        r.multiple = true;
        r.empty_value = "";
        r.empty_label = row.device_none_label;
        r.choices = each_device(devices, false);
    } else if (kind == DeviceChoices::One) {
        r.choices.push_back({"", row.device_none_label, {}});
        for (ParamChoice & c : each_device(devices, true))
            r.choices.push_back(std::move(c));
    }
    return r;
}

} // namespace

std::string params_json(const RunConfig & defaults) {
    return params_json(defaults, {});
}

std::vector<ParamChoice> device_labels(const std::vector<ParamDevice> & devices) {
    return each_device(devices, true);
}

std::string params_json(const RunConfig & defaults, const std::vector<ParamDevice> & devices) {
    std::string o = "[";
    bool first = true;
    for (const ParamDesc & row : params()) {
        // A row whose choices are the machine's devices is reported as a choice among them, once the
        // caller knows them; without them it reads as the table has it.
        const bool on_devices = row.device_choices != DeviceChoices::None && !devices.empty();
        ParamDesc shown;
        DeviceRow dr;
        if (on_devices) {
            dr = device_row(row, devices);
            shown = row;
            shown.type = ParamType::Choice;
            shown.choices = dr.choices;
        }
        const ParamDesc & d = on_devices ? shown : row;
        if (!first) o += ',';
        first = false;
        o += "{\"key\":";
        json_str(o, d.key);
        o += ",\"label\":";
        json_str(o, d.label);
        o += ",\"type\":";
        json_str(o, param_type_name(d.type));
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
        json_str(o, d.help);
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
        if (!d.choices.empty()) {
            o += ",\"choices\":[";
            for (size_t i = 0; i < d.choices.size(); ++i) {
                if (i) o += ',';
                o += "{\"value\":";
                json_str(o, d.choices[i].value);
                o += ",\"label\":";
                json_str(o, d.choices[i].label);
                if (!d.choices[i].verdict.empty()) {
                    o += ",\"verdict\":{\"badge\":";
                    json_str(o, d.choices[i].verdict);
                    o += ",\"why\":";
                    json_str(o, d.choices[i].verdict_why);
                    o += '}';
                }
                if (d.choices[i].backends.size() > 1) {
                    o += ",\"backends\":[";
                    for (size_t k = 0; k < d.choices[i].backends.size(); ++k) {
                        if (k) o += ',';
                        o += "{\"value\":";
                        json_str(o, d.choices[i].backends[k].first);
                        o += ",\"label\":";
                        json_str(o, d.choices[i].backends[k].second);
                        o += '}';
                    }
                    o += ']';
                }
                o += '}';
            }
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
        if (on_devices) o += ",\"automatic\":true,\"automatic_label\":\"Automatic\"";
        if (dr.multiple) {
            o += ",\"multiple\":true,\"empty_value\":";
            json_str(o, dr.empty_value);
            o += ",\"empty_label\":";
            json_str(o, dr.empty_label);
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
