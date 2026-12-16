// The composer's tables, set-up and helpers (port of composer.py: module tables, Composer.__init__, part / pick /
// voice / program / add / section_at / energy_at / chord_at / groove).
#include <algorithm>
#include <cmath>
#include <stdexcept>
#include <string>

#include "pmg/compose/composer.h"
#include "pmg/pymath.h"

namespace pmg::compose {

namespace {
#include "composer_tables.inc"

JsonValue load_tables() {
    std::string text;
    for (const char* chunk : COMPOSER_TABLES) text += chunk;
    JsonValue doc = JsonValue::parse(text);
    if (!doc.is_object()) throw std::runtime_error("composer tables: embedded JSON did not parse");
    return doc;
}

const JsonValue kNull;
const JsonValue::Array kEmpty;

bool truthy(const JsonValue& v) {
    if (v.is_null()) return false;
    if (v.is_bool()) return v.as_bool();
    if (v.is_number()) return v.as_number() != 0.0;
    if (v.is_string()) return !v.as_string().empty();
    if (v.is_array()) return !v.as_array().empty();
    if (v.is_object()) return !v.as_object().empty();
    return false;
}

// (const char* keys: a std::string temporary here would trip GCC's -Wdangling-reference heuristic)
const JsonValue& get(const JsonValue& obj, const char* key) {
    return obj.is_object() && obj.has(key) ? obj[key] : kNull;
}
const JsonValue& get(const JsonValue& obj, const std::string& key) { return get(obj, key.c_str()); }

std::string str_or(const JsonValue& v, const std::string& def = "") {
    return v.is_string() ? v.as_string() : def;
}

bool is_int(const JsonValue& v) {
    return v.is_number() && std::isfinite(v.as_number()) && v.as_number() == std::floor(v.as_number());
}

// int(x) for a sheet field the original converts with int(): a number (truncated) or an integer string
int int_field(const JsonValue& v, const std::string& what) {
    if (v.is_number()) return py::to_int(std::trunc(v.as_number()));
    if (v.is_bool()) return v.as_bool() ? 1 : 0;
    if (v.is_string()) {
        const std::string& s = v.as_string();
        size_t i = 0;
        while (i < s.size() && std::isspace(static_cast<unsigned char>(s[i]))) ++i;
        size_t j = s.size();
        while (j > i && std::isspace(static_cast<unsigned char>(s[j - 1]))) --j;
        std::string t = s.substr(i, j - i);
        if (!t.empty() && t.size() <= 18) {
            size_t k = (t[0] == '-' || t[0] == '+') ? 1 : 0;
            if (k < t.size() && std::all_of(t.begin() + static_cast<long>(k), t.end(),
                                            [](char c) { return c >= '0' && c <= '9'; }))
                return py::to_int(std::stod(t));
        }
    }
    throw ComposerError("sheet." + what + ": not a whole number");
}

const char* const SECTION_MARKS[] = {"lead", "instrumental", "solo", "stripped", "hopeful", "final"};
}  // namespace

const JsonValue& tables() {
    static const JsonValue doc = load_tables();
    return doc;
}

const JsonValue& table(const char* name) {
    const JsonValue& doc = tables();
    if (!doc.has(name)) throw std::out_of_range(std::string("composer table missing: ") + name);
    return doc[name];
}

const JsonValue::Array& od_items(const JsonValue& od) {
    if (!od.is_object() || !od.has("__od")) return kEmpty;
    return od["__od"].as_array();
}

const JsonValue* od_get(const JsonValue& od, const std::string& key) {
    for (const auto& kv : od_items(od)) {
        const auto& p = kv.as_array();
        if (p[0].is_string() && p[0].as_string() == key) return &p[1];
    }
    return nullptr;
}

const JsonValue* od_get(const JsonValue& od, double key) {
    for (const auto& kv : od_items(od)) {
        const auto& p = kv.as_array();
        if (p[0].is_number() && p[0].as_number() == key) return &p[1];
    }
    return nullptr;
}

namespace {
bool in_list(const JsonValue& list, const std::string& s) {
    if (!list.is_array()) return false;
    for (const auto& v : list.as_array())
        if (v.is_string() && v.as_string() == s) return true;
    return false;
}

double complexity_amount(const JsonValue& sheet) {
    const JsonValue& a = get(sheet, "complexity_amount");
    if (a.is_number() && std::isfinite(a.as_number())) return std::clamp(a.as_number(), 0.0, 1.0);
    const JsonValue& amounts = table("COMPLEXITY_AMOUNT");
    const JsonValue& c = get(sheet, "complexity");
    const JsonValue* hit = c.is_string() ? od_get(amounts, c.as_string()) : nullptr;
    return (hit ? *hit : *od_get(amounts, "medium")).as_number();
}

// contract.check(sheet["sounds"], sound=None): known parts, integer bank / program in range, a known kind
std::map<std::string, JsonValue> contract_check(const JsonValue& sounds) {
    static const std::set<std::string> PARTS = {"lead", "comp", "pad", "bass", "arp", "counter", "double", "kit"};
    std::map<std::string, JsonValue> out;
    if (!sounds.is_object()) return out;
    for (const auto& [part, v] : sounds.as_object()) {
        if (!PARTS.count(part) || !v.is_object()) continue;
        int b = 0, p = 0;
        try {
            b = int_field(get(v, "bank"), "sounds.bank");
            p = int_field(get(v, "program"), "sounds.program");
        } catch (const ComposerError&) {
            continue;
        }
        if (!(b >= 0 && b <= 128 && p >= 0 && p <= 127)) continue;
        std::string kind = truthy(get(v, "kind")) && get(v, "kind").is_string() ? get(v, "kind").as_string() : "";
        if (part != "kit" && !studio::palette::find_kind(kind)) continue;
        std::string name = truthy(get(v, "name")) && get(v, "name").is_string() ? get(v, "name").as_string() : "";
        if (name.size() > 48) name.resize(48);   // (the original cuts at 48 characters; names are ASCII presets)
        JsonValue::Object o;
        o["bank"] = JsonValue(b);
        o["program"] = JsonValue(p);
        o["name"] = JsonValue(name);
        o["kind"] = JsonValue(kind.empty() ? std::string("kit") : kind);
        out[part] = JsonValue(std::move(o));
    }
    return out;
}
}  // namespace

// ----------------------------------------------------------------------------------------------- the composer
Composer::~Composer() = default;

Composer::Composer(const JsonValue& sheet_in, const JsonValue& gs_in, const ComposeOptions& opt)
    : sheet(sheet_in), gs(gs_in), seed(opt.seed), loop(opt.loop) {
    if (truthy(get(sheet, "craft")))
        throw ComposerError("sheet.craft: the house arranger is not part of this port yet");
    if (truthy(get(sheet, "producer")))
        throw ComposerError("sheet.producer: producer profiles are not part of this port yet");
    genre = get(sheet, "genre").as_string("");
    const JsonValue* fam = od_get(table("FAMILY_OF"), genre);
    family = fam ? fam->as_string() : "pop";
    const JsonValue* key = od_get(table("pmg.KEY_ST"), get(sheet, "key").as_string(""));
    if (!key) throw ComposerError("sheet.key: unknown key");
    tonic = key->as_int();
    mode = get(sheet, "scale").as_string("");
    const JsonValue* sc = od_get(table("SCALES"), mode);
    if (!sc) throw ComposerError("sheet.scale: unknown scale");
    for (const auto& v : sc->as_array()) scale.push_back(v.as_int());
    if (scale.size() != 7) throw ComposerError("sheet.scale: not a seven-note scale");
    bpm = int_field(get(sheet, "bpm"), "bpm");
    if (bpm < 20 || bpm > 400) throw ComposerError("sheet.bpm: out of range (20..400)");
    sevenths = in_list(table("SEVENTHS"), family);
    const JsonValue& cxt = table("COMPLEXITY");
    const JsonValue& cxs = get(sheet, "complexity");
    complexity = cxs.is_string() && od_get(cxt, cxs.as_string()) ? cxs.as_string() : "medium";
    const JsonValue& cxd = *od_get(cxt, complexity);
    if (!od_get(cxd, "sevenths")->is_null()) sevenths = od_get(cxd, "sevenths")->as_bool();
    if (truthy(*od_get(cxd, "roles"))) {
        std::set<std::string> r;
        for (const auto& v : od_get(cxd, "roles")->as_array()) r.insert(v.as_string());
        allowed_roles = r;
    }
    if (get(sheet, "only_roles").is_array()) {
        std::set<std::string> only;
        for (const auto& v : get(sheet, "only_roles").as_array()) only.insert(v.is_string() ? v.as_string() : v.dump());
        if (allowed_roles) {
            std::set<std::string> both;
            for (const auto& r : *allowed_roles)
                if (only.count(r)) both.insert(r);
            allowed_roles = both;
        } else {
            allowed_roles = only;
        }
    }
    if (get(sheet, "voices").is_object()) {
        for (const auto& [r, v] : get(sheet, "voices").as_object()) {
            if (!v.is_array() || v.as_array().size() != 2) continue;
            forced[r] = {int_field(v[0], "voices"), int_field(v[1], "voices")};
        }
    }
    if (is_int(get(sheet, "kit_program"))) forced_kit = get(sheet, "kit_program").as_int();
    contract = contract_check(get(sheet, "sounds"));
    drum_style = get(sheet, "drums").as_string("");
    cx = complexity_amount(sheet);
    cx_explicit = sheet.has("complexity") || sheet.has("complexity_amount");
    bool brushes = in_list(get(sheet, "colours"), "brushes");
    if (drum_style != "none" && !brushes) {
        const JsonValue& dg = get(sheet, "drum_genre");
        drum_family = perform::drums::family_of(truthy(dg) && dg.is_string() ? dg.as_string() : genre, drum_style);
    }
    const JsonValue& g = get(sheet, "groove");
    static const std::set<std::string> GROOVE_STYLES = {"trap", "four_on_floor", "breakbeat", "rock", "boom_bap",
                                                        "halftime", "light"};
    if (g.is_object() && truthy(g) && GROOVE_STYLES.count(drum_style) && !drum_family) {
        for (const auto& [k, v] : g.as_object()) {
            if (k.empty() || k.size() > 9 || !std::all_of(k.begin(), k.end(), [](char c) { return c >= '0' && c <= '9'; }))
                continue;
            if (v.is_object()) drum_groove[std::stoi(k)] = v;
        }
    }
    const JsonValue& sw = truthy(get(gs, "swing")) ? get(gs, "swing") : kNull;
    if (family == "jazz" || in_list(table("SWING_STYLES"), drum_style) || genre.rfind("lo_fi", 0) == 0)
        swing = get(sw, "max").is_number() ? get(sw, "max").as_number() : 0.0;
    // sections
    if (!get(sheet, "sections").is_array() || get(sheet, "sections").as_array().empty())
        throw ComposerError("sheet.sections: no sections");
    int bar = 0;
    for (const auto& s : get(sheet, "sections").as_array()) {
        Section sec;
        sec.name = get(s, "name").as_string("");
        sec.bars = int_field(get(s, "bars"), "sections.bars");
        if (sec.bars < 1 || sec.bars > 512) throw ComposerError("sheet.sections.bars: out of range (1..512)");
        int e = int_field(get(s, "energy"), "sections.energy") + opt.energy_shift;
        sec.energy = std::clamp(e, 1, 5);
        sec.melody = get(s, "melody").as_string("");
        sec.start = bar;
        JsonValue::Object marks;
        for (const char* m : SECTION_MARKS)
            if (truthy(get(s, m))) marks[m] = get(s, m);
        sec.marks = JsonValue(std::move(marks));
        bar += sec.bars;
        if (bar > 4096) throw ComposerError("sheet.sections: the piece is longer than 4096 bars");
        sections.push_back(std::move(sec));
    }
    total_bars = bar;
    end_beat = 4.0 * bar;
    std::map<std::string, int> seen;
    for (size_t i = 0; i < sections.size(); ++i) {
        Section& s = sections[i];
        s.occ = seen[s.name];
        seen[s.name] = s.occ + 1;
        const Section* nxt = i + 1 < sections.size() ? &sections[i + 1] : nullptr;
        s.ramp.reset();
        if (s.name == "intro" && s.energy >= 2 && s.bars >= 4) {
            int low = loop ? std::max(2, s.energy - 1) : std::max(1, s.energy - (s.bars >= 8 ? 2 : 1));
            if (low < s.energy) s.ramp = std::make_pair(low, s.energy);
        } else if ((s.name == "build" || s.name == "pre_chorus") && nxt && nxt->energy > s.energy) {
            s.ramp = std::make_pair(s.energy, std::min(5, std::max(s.energy, nxt->energy - 1)));
        } else if (s.name == "outro" && !loop && s.bars >= 4) {
            s.ramp = std::make_pair(s.energy, std::max(1, s.energy - 2));
        }
    }
    modern = family == "urban" || family == "electronic" || family == "pop" || family == "rock" || family == "world";
    const JsonValue& colour_table = table("COLOURS");
    if (get(sheet, "colours").is_array())
        for (const auto& c : get(sheet, "colours").as_array())
            if (c.is_string() && in_list(colour_table, c.as_string())) colours.push_back(c.as_string());
    if (!od_get(cxd, "colours_max")->is_null()) {
        size_t mx = static_cast<size_t>(std::max(0, od_get(cxd, "colours_max")->as_int()));
        if (colours.size() > mx) colours.resize(mx);
    }
    if (std::find(colours.begin(), colours.end(), "swing") != colours.end() && swing == 0.0) {
        double lo = get(sw, "min").is_number() ? get(sw, "min").as_number() : 0.05;
        double hi = get(sw, "max").is_number() ? get(sw, "max").as_number() : 0.13;
        swing = py::round((lo + hi) / 2.0, 3);
        if (swing == 0.0) swing = 0.09;
        swing16 = bpm < 110;
    }
    production = get(sheet, "production").is_object() ? get(sheet, "production") : JsonValue(JsonValue::Object{});
    const JsonValue& voc = get(sheet, "vocals");
    if (voc.is_object()) {
        std::string lead = get(voc, "lead").as_string("");
        sings = lead == "female" || lead == "male" || lead == "duet";
    }
    if (opt.palette) {
        pal = std::make_unique<studio::palette::Palette>(nullptr);
        for (const char* role : {"lead", "comp", "pad", "bass", "arp", "counter", "double"}) pick(role);
    }
    group = studio::palette::group_of(genre);
    if (opt.humanize) {
        feel = std::make_unique<studio::Feel>(group, static_cast<double>(bpm), seed, drum_style);
        if (std::find(colours.begin(), colours.end(), "swing") != colours.end() && feel->unit() == 0.0)
            feel->set_swing(0.5, 0.56, 0.56);
    }
}

// -- helpers ------------------------------------------------------------------------------------------------
Part& Composer::part(const std::string& role, int program, std::optional<int> channel, int bank) {
    auto it = parts.find(role);
    if (it != parts.end()) return it->second;
    std::optional<int> ch = channel;
    if (!ch) {
        std::set<int> used;
        for (const auto& [r, p] : parts)
            if (p.channel) used.insert(*p.channel);
        for (int c = 0; c < 16; ++c) {
            if (c == 9 || c == 15) continue;   // orchestrator.MELODIC_CHANNELS: the kit's and the vocal synth's
            if (!used.count(c)) {
                ch = c;
                break;
            }
        }
    }
    if (!ch && std::find(dropped.begin(), dropped.end(), role) == dropped.end()) dropped.push_back(role);
    Part p;
    p.name = role;
    p.channel = ch;
    p.program = program & 127;
    p.bank = bank;
    part_order.push_back(role);
    return parts.emplace(role, std::move(p)).first->second;
}

std::optional<studio::palette::Pick> Composer::pick(const std::string& role) {
    if (!pal) return std::nullopt;
    if (forced.count(role)) return std::nullopt;
    auto remember = [&](std::optional<studio::palette::Pick> pk) {
        if (!picks.count(role)) pick_order.push_back(role);
        picks[role] = std::move(pk);
        return picks[role];
    };
    if (!picks.count(role) && contract.count(role) && !(role == "bass" && trap_bass())) {
        const JsonValue& c = contract[role];
        return remember(studio::palette::Pick(c["kind"].as_string(), c["bank"].as_int(), c["program"].as_int(),
                                              c["name"].as_string()));
    }
    if (!picks.count(role)) {
        std::string prefer;
        if (role == "lead" || role == "pad" || role == "bass" || role == "comp") {
            prefer = str_or(get(sheet, role));
            if (prefer == "auto" || prefer == "none" || prefer == "sub_808") prefer.clear();
        }
        bool blend_role = false;
        for (const char* b : studio::palette::BLEND_ROLES)
            if (role == b) blend_role = true;
        std::string pool_genre = blend_role && truthy(get(sheet, "blend")) ? str_or(get(sheet, "blend"), genre) : genre;
        std::set<std::string> avoid;
        for (const auto& r : pick_order)
            if (picks[r]) avoid.insert(picks[r]->kind);
        for (const char* other : {"lead", "pad", "bass", "comp"}) {
            if (role == other) continue;
            const JsonValue& v = get(sheet, other);
            if (v.is_string())
                for (auto& k : studio::palette::kinds_for_name(v.as_string())) avoid.insert(k);
        }
        if (role == "bass" && trap_bass()) return remember(std::nullopt);
        studio::palette::Band band;
        for (const auto& r : pick_order)
            if (picks[r]) band.emplace_back(picks[r]->kind, std::to_string(picks[r]->bank) + ":" +
                                                                 std::to_string(picks[r]->program));
        return remember(pal->pick(pool_genre, role, seed, prefer, avoid, str_or(get(sheet, "mood")), {}, band));
    }
    return picks[role];
}

bool Composer::trap_bass() const {
    return drum_style == "trap" || str_or(get(sheet, "bass")) == "sub_808" ||
           (drum_family && perform::drums::TRAP_LIKE.count(*drum_family));
}

std::pair<int, int> Composer::voice(const std::string& role) {
    auto f = forced.find(role);
    if (f != forced.end()) return f->second;
    auto c = contract.find(role);
    if (c != contract.end()) return {c->second["bank"].as_int(), c->second["program"].as_int()};
    if (pal) {
        auto it = picks.find(role);
        if (it != picks.end() && it->second && !(role == "bass" && trap_bass()))
            return {it->second->bank, it->second->program};
    }
    return {0, program(role)};   // (no SoundBank: the variation presets are never offered)
}

bool Composer::keys_comp() const {
    if (pal) {
        auto it = picks.find("comp");
        if (it != picks.end() && it->second) return it->second->art == "keys";
    }
    auto p = parts.find("comp");
    return p != parts.end() && !p->second.kit && p->second.program >= 0 && p->second.program <= 7;
}

void Composer::add(const std::string& role, double beat, double dur, int pitch, int vel) {
    if (dur <= 0.01 || beat >= end_beat - 1e-6) return;
    const int floor = 60;   // Composer.KEYS_COMP_FLOOR
    if (role == "comp" && pitch < floor && keys_comp()) pitch += 12 * py::floordiv(floor - pitch + 11, 12);
    parts.at(role).notes.push_back({beat, dur, pitch, std::clamp(vel, 1, 127)});
}

const Section& Composer::section_at(double beat) const {
    long long b = static_cast<long long>(std::floor(beat / 4.0));
    for (const auto& s : sections)
        if (s.start <= b && b < s.start + s.bars) return s;
    return sections.back();
}

Section& Composer::section_at_mut(double beat) {
    return const_cast<Section&>(static_cast<const Composer*>(this)->section_at(beat));
}

int Composer::energy_at(double beat) const {
    const Section& s = section_at(beat);
    if (!s.ramp) return s.energy;
    auto [a, b] = *s.ramp;
    double frac = static_cast<double>(static_cast<long long>(std::floor(beat / 4.0)) - s.start) / std::max(1, s.bars - 1);
    return std::clamp(static_cast<int>(py::round0(a + (b - a) * frac)), 1, 5);
}

const Chord& Composer::chord_at(double beat) const {
    if (chords.empty()) throw std::logic_error("chord_at before plan_harmony");
    long long lo = 0, hi = static_cast<long long>(chords.size()) - 1;
    while (lo < hi) {
        long long mid = (lo + hi + 1) / 2;
        if (chords[static_cast<size_t>(mid)].start <= beat + 1e-6)
            lo = mid;
        else
            hi = mid - 1;
    }
    return chords[static_cast<size_t>(lo)];
}

int Composer::program(const std::string& role) {
    if (pal) {
        auto it = picks.find(role);
        if (it != picks.end() && it->second) return it->second->program;
    }
    const JsonValue& fs = table("FAMILY_SOUND");
    const JsonValue* fam = od_get(fs, family);
    if (!fam) fam = od_get(fs, "pop");
    const JsonValue& pat = truthy(get(gs, "patches")) ? get(gs, "patches") : kNull;
    const char* tab = role == "lead" ? "LEADS" : role == "pad" ? "PADS" : role == "bass" ? "BASSES" : nullptr;
    if (tab) {
        const JsonValue& v = get(sheet, role);
        if (v.is_string())
            if (const JsonValue* hit = od_get(table(tab), v.as_string())) return hit->as_int();
    }
    if (const JsonValue* gsnd = od_get(table("GENRE_SOUND"), genre))
        if (const JsonValue* hit = od_get(*gsnd, role)) return hit->as_int();
    std::string spec_key = role == "lead" ? "lead" : role == "pad" ? "pad" : role == "bass" ? "bass"
                         : role == "comp" ? "harmony" : role == "arp" ? "arpeggio" : role == "counter" ? "counter_melody" : "";
    if (!spec_key.empty() && pat.is_object() && pat.has(spec_key) && family != "orchestral") {
        int v = int_field(pat[spec_key], "patches") & 127;
        static const std::set<int> SLOW = {49, 50, 52, 53, 89, 91, 92, 93, 94, 95, 96, 99};
        if (!((role == "lead" || role == "comp" || role == "arp") && SLOW.count(v))) return v;
    }
    const JsonValue* hit = od_get(*fam, role);
    return hit ? hit->as_int() : 0;
}

long long Composer::groove(double beat) const {
    long long step = py::mod(static_cast<long long>(py::round0(beat * 4)), 16LL);
    long long off = 0;
    if (swing > 0) {
        if (drum_style == "boom_bap" || genre.rfind("lo_fi", 0) == 0 || swing16) {
            if (step % 2 == 1) off += static_cast<long long>(swing * studio::TPB * 0.5);
        } else if (step % 4 == 2) {
            off += static_cast<long long>(swing * studio::TPB * 0.6);
        }
    }
    if (step == 4 || step == 12) off += 6;
    return off;
}

}  // namespace pmg::compose
