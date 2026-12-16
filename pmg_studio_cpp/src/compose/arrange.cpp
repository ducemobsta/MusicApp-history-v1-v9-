// Ports of studio/music/compose/energy_map.py, lyric_form.py and channels.py.
#include "pmg/compose/arrange.h"

#include <algorithm>
#include <cmath>
#include <cctype>
#include <cstdio>
#include <stdexcept>
#include <map>

#include "pmg/pymath.h"

namespace pmg::compose {

// ---------------------------------------------------------------------------------------------------- energy map
namespace energy_map {
namespace {

constexpr int TPB = 480;
constexpr int BAR = 4 * TPB;

struct Rule {
    std::vector<std::string> mute;
    std::string hats;   // "", "eighths", "none"
    bool keep_last_bar = false;
};

const std::map<std::string, std::map<std::string, Rule>>& maps() {
    static const std::map<std::string, std::map<std::string, Rule>> m = {
        {"urban",
         {{"intro", {{"drums", "arp", "counter", "hits", "guitar_tx"}, "", false}},
          {"verse", {{"counter", "pad2"}, "eighths", false}},
          {"pre_chorus", {{"arp"}, "none", false}},
          {"bridge", {{"drums", "bass", "arp", "counter", "hits", "guitar_tx"}, "", true}},
          {"breakdown", {{"drums", "arp", "counter", "hits"}, "", true}}}},
        {"pop",
         {{"intro", {{"drums", "counter"}, "", false}},
          {"verse", {{"pad2"}, "eighths", false}},
          {"pre_chorus", {{}, "eighths", false}},
          {"bridge", {{"drums", "arp"}, "", true}},
          {"breakdown", {{"drums"}, "", true}}}},
        {"electronic",
         {{"breakdown", {{"drums", "bass"}, "", true}}, {"build", {{"bass"}, "", false}}, {"verse", {{"pad2"}, "", false}}}},
        {"rock", {{"bridge", {{"arp", "counter"}, "", false}}, {"breakdown", {{"arp", "counter", "pad2"}, "", false}}}},
        {"world",
         {{"intro", {{"drums"}, "", false}},
          {"verse", {{}, "eighths", false}},
          {"bridge", {{"arp", "counter"}, "eighths", false}}}},
    };
    return m;
}

bool is_hat(double pitch) { return pitch == 42 || pitch == 44 || pitch == 46; }
bool is_fx(const std::string& n) { return n == "riser" || n == "revcym" || n == "impact"; }

bool on_eighth(double tick) {
    const double r = py::mod(tick, double(TPB / 2));
    return r < TPB / 16 || r > TPB / 2 - TPB / 16;
}

double num(const JsonValue& v, double def = 0.0) { return v.is_number() ? v.as_number() : def; }

bool truthy(const JsonValue& v) {
    if (v.is_bool()) return v.as_bool();
    if (v.is_number()) return v.as_number() != 0.0;
    if (v.is_string()) return !v.as_string().empty();
    if (v.is_array()) return !v.as_array().empty();
    if (v.is_object()) return !v.as_object().empty();
    return false;
}

double tick_of(const JsonValue& n) { return n.is_array() && !n.as_array().empty() ? num(n[size_t(0)]) : -1e300; }
double pitch_of(const JsonValue& n) { return n.is_array() && n.as_array().size() > 2 ? num(n[size_t(2)]) : -1.0; }

std::string fmt_num(double v) {
    char b[64];
    if (std::floor(v) == v && std::abs(v) < 1e15) std::snprintf(b, sizeof b, "%lld", (long long)v);
    else std::snprintf(b, sizeof b, "%.17g", v);
    return b;
}

}  // namespace

JsonValue apply(JsonValue& score, const std::string& family) {
    JsonValue::Object done;
    const auto fam = maps().find(family);
    if (fam == maps().end() || !score.is_object()) return JsonValue(std::move(done));
    const auto& rules = fam->second;
    // name -> the track (the last one of that name wins, like the dict the original builds)
    std::map<std::string, JsonValue*> tracks;
    if (score.has("tracks") && score["tracks"].is_array()) {
        for (JsonValue& t : score["tracks"].as_array_mut()) {
            if (!t.is_object() || !t.has("name")) continue;
            if (!t.has("notes") || !t["notes"].is_array()) t["notes"] = JsonValue::Array{};
            const JsonValue& nm = t["name"];
            tracks[nm.is_string() ? nm.as_string() : "\x01" + nm.dump()] = &t;
        }
    }
    auto count_in = [](const JsonValue& t, double a, double z) {
        size_t c = 0;
        for (const JsonValue& n : t["notes"].as_array())
            if (a <= tick_of(n) && tick_of(n) < z) ++c;
        return c;
    };
    if (!score.has("sections") || !score["sections"].is_array()) return JsonValue(std::move(done));
    for (const JsonValue& s : score["sections"].as_array()) {
        if (!s.is_object() || !s["name"].is_string()) continue;
        const std::string name = s["name"].as_string();
        auto rit = rules.find(name);
        if (rit == rules.end() || py::to_ll(num(s["bars"])) < 2) continue;
        const Rule& rule = rit->second;
        const long long start = py::to_ll(num(s["start"])), bars = py::to_ll(num(s["bars"]));
        const double a = double(start * BAR), z = double((start + bars) * BAR);
        const bool keep_tune = truthy(s["lead"]) || truthy(s["solo"]) || truthy(s["instrumental"]);
        size_t before = 0;
        for (const auto& kv : tracks) before += count_in(*kv.second, a, z);
        if (before == 0) continue;
        struct Plan {
            JsonValue* t;
            double a0, z0;
            std::string hats, label;
        };
        std::vector<Plan> plan;
        for (const std::string& part : rule.mute) {
            auto it = tracks.find(part);
            if (it == tracks.end() || is_fx(part) ||
                (keep_tune && (part == "lead" || part == "counter" || part == "arp")))
                continue;
            const double last = (rule.keep_last_bar && part == "drums" && bars >= 4) ? z - BAR : z;
            if (count_in(*it->second, a, last)) plan.push_back({it->second, a, last, "", part});
        }
        auto drums = tracks.find("drums");
        const bool drums_planned = std::any_of(plan.begin(), plan.end(), [](const Plan& p) { return p.label == "drums"; });
        if (!rule.hats.empty() && drums != tracks.end() && !drums_planned)
            plan.push_back({drums->second, a, z, rule.hats, "hats " + rule.hats});
        auto goes = [](const Plan& p, const JsonValue& n) {
            const double tk = tick_of(n);
            if (!(p.a0 <= tk && tk < p.z0)) return false;
            if (p.hats.empty()) return true;
            return is_hat(pitch_of(n)) && (p.hats == "none" || !on_eighth(tk));
        };
        // nothing that would leave the section silent
        long long left = (long long)before;
        for (const Plan& p : plan)
            for (const JsonValue& n : (*p.t)["notes"].as_array())
                if (goes(p, n)) --left;
        if (left <= 0) continue;
        JsonValue::Array cut;
        for (const Plan& p : plan) {
            JsonValue::Array& notes = (*p.t)["notes"].as_array_mut();
            const size_t n0 = notes.size();
            notes.erase(std::remove_if(notes.begin(), notes.end(), [&](const JsonValue& n) { return goes(p, n); }),
                        notes.end());
            if (notes.size() < n0) cut.emplace_back(p.label);
        }
        if (!cut.empty()) {
            const std::string key = done.count(name) ? name + "@" + fmt_num(num(s["start"])) : name;
            done[key] = std::move(cut);
        }
    }
    return JsonValue(std::move(done));
}

}  // namespace energy_map

// ---------------------------------------------------------------------------------------------------- lyric form
namespace lyric_form {
namespace {

bool py_space(unsigned char c) { return c == ' ' || (c >= 9 && c <= 13) || (c >= 0x1c && c <= 0x1f); }
bool word_char(unsigned char c) { return std::isalnum(c) || c == '_' || c >= 0x80; }   // non-ASCII: letters in Python's \w

std::string strip(const std::string& s) {
    size_t a = 0, b = s.size();
    while (a < b && py_space(static_cast<unsigned char>(s[a]))) ++a;
    while (b > a && py_space(static_cast<unsigned char>(s[b - 1]))) --b;
    return s.substr(a, b - a);
}

// str.splitlines(): \n, \r\n, \r, \v, \f, \x1c-\x1e, and U+0085 / U+2028 / U+2029 in UTF-8.
std::vector<std::string> splitlines(const std::string& t) {
    std::vector<std::string> out;
    std::string cur;
    for (size_t i = 0; i < t.size(); ++i) {
        const unsigned char c = static_cast<unsigned char>(t[i]);
        size_t skip = 0;
        if (c == '\n' || c == '\v' || c == '\f' || c == 0x1c || c == 0x1d || c == 0x1e) skip = 1;
        else if (c == '\r') skip = (i + 1 < t.size() && t[i + 1] == '\n') ? 2 : 1;
        else if (c == 0xC2 && i + 1 < t.size() && static_cast<unsigned char>(t[i + 1]) == 0x85) skip = 2;
        else if (c == 0xE2 && i + 2 < t.size() && static_cast<unsigned char>(t[i + 1]) == 0x80 &&
                 (static_cast<unsigned char>(t[i + 2]) == 0xA8 || static_cast<unsigned char>(t[i + 2]) == 0xA9))
            skip = 3;
        if (skip) {
            out.push_back(cur);
            cur.clear();
            i += skip - 1;
        } else {
            cur += char(c);
        }
    }
    if (!cur.empty()) out.push_back(cur);
    return out;
}

std::string lower(std::string s) {
    for (char& c : s) c = char(std::tolower(static_cast<unsigned char>(c)));
    return s;
}

// The heading word at position i (case-insensitive): intro|verse|pre[- ]?chorus|chorus|hook|bridge|outro|refrain,
// tried in that order. -> its length, 0 when none. need_boundary: the regex's \b after the word.
size_t head_word(const std::string& s, size_t i, bool need_boundary) {
    const std::string l = lower(s.substr(i, 12));
    auto ok = [&](size_t n) {
        if (!need_boundary || i + n >= s.size()) return true;
        return !word_char(static_cast<unsigned char>(s[i + n]));
    };
    for (const char* w : {"intro", "verse"}) {
        const size_t n = std::char_traits<char>::length(w);
        if (l.compare(0, n, w) == 0 && ok(n)) return n;
    }
    if (l.compare(0, 3, "pre") == 0) {
        size_t n = 3;
        if (l.size() > 3 && (l[3] == '-' || l[3] == ' ')) {
            if (l.compare(4, 6, "chorus") == 0 && ok(10)) return 10;
        }
        if (l.compare(n, 6, "chorus") == 0 && ok(9)) return 9;
    }
    for (const char* w : {"chorus", "hook", "bridge", "outro", "refrain"}) {
        const size_t n = std::char_traits<char>::length(w);
        if (l.compare(0, n, w) == 0 && ok(n)) return n;
    }
    return 0;
}

// HEAD: ^(?:\[\s*(WORD)\b[^\]]*\]|(WORD)(?:\s*\d+)?\s*:?)\s*$  -> the word as written, or nullopt.
std::optional<std::string> heading(const std::string& line) {
    const size_t n = line.size();
    auto ws = [&](size_t i) {
        while (i < n && py_space(static_cast<unsigned char>(line[i]))) ++i;
        return i;
    };
    if (n && line[0] == '[') {
        const size_t i = ws(1);
        const size_t w = head_word(line, i, true);
        if (w) {
            const size_t close = line.find(']', i + w);
            if (close != std::string::npos && ws(close + 1) == n) return line.substr(i, w);
        }
    }
    const size_t w = head_word(line, 0, false);
    if (!w) return std::nullopt;
    size_t i = ws(w);
    size_t d = i;
    while (d < n && std::isdigit(static_cast<unsigned char>(line[d]))) ++d;
    if (d > i) i = d;
    i = ws(i);
    if (i < n && line[i] == ':') ++i;
    if (ws(i) == n) return line.substr(0, w);
    return std::nullopt;
}

bool has_word(const std::string& line) {
    return std::any_of(line.begin(), line.end(), [](char c) {
        return std::isalpha(static_cast<unsigned char>(c)) || c == '\'';
    });
}

std::string kind_of(const std::string& word_in) {
    // re.sub(r"[\s-]+", " ", word.lower())
    std::string w;
    bool run = false;
    for (char c : lower(word_in)) {
        if (py_space(static_cast<unsigned char>(c)) || c == '-') {
            if (!run) w += ' ';
            run = true;
        } else {
            w += c;
            run = false;
        }
    }
    static const std::map<std::string, std::string> kind = {
        {"intro", "intro"},   {"verse", "verse"},   {"prechorus", "pre_chorus"}, {"pre chorus", "pre_chorus"},
        {"chorus", "chorus"}, {"hook", "chorus"},   {"refrain", "chorus"},       {"bridge", "bridge"},
        {"outro", "outro"}};
    auto it = kind.find(w);
    if (it != kind.end()) return it->second;
    return w.rfind("pre", 0) == 0 ? "pre_chorus" : "verse";
}

int bars_for(int n_lines, int per_line) {
    const int b = std::max(4, n_lines * per_line);
    if (b > 16) return 16;
    int best = 4;
    for (int x : {4, 8, 16}) {
        const auto key = std::make_pair(std::abs(x - b), -x);
        const auto bk = std::make_pair(std::abs(best - b), -best);
        if (key < bk) best = x;
    }
    return best;
}

const char* melody_of(const std::string& kind) {
    if (kind == "verse") return "motif";
    if (kind == "pre_chorus") return "variation";
    if (kind == "chorus") return "climax";
    if (kind == "bridge") return "answer";
    return "sparse";   // intro, outro
}

int energy_of(const std::string& kind, int occ) {
    if (kind == "verse" || kind == "bridge") return 3;
    if (kind == "pre_chorus") return 4;
    if (kind == "chorus") return occ == 0 ? 4 : 5;
    return 2;   // intro, outro
}

struct Sec {
    std::string name, melody;
    int bars, energy;
};

}  // namespace

std::vector<Block> blocks(const std::string& text) {
    std::vector<Block> out;
    bool headed = false, have_cur = false;
    for (const std::string& raw : splitlines(text)) {
        const std::string line = strip(raw);
        if (line.empty()) continue;
        if (const auto w = heading(line)) {
            out.push_back({kind_of(*w), 0});
            have_cur = true;
            headed = true;
            continue;
        }
        if (!has_word(line)) continue;   // the voice sings no line without a word in it
        if (!have_cur) {
            out.push_back({"verse", 0});
            have_cur = true;
        }
        ++out.back().lines;
    }
    if (!headed) return {};
    std::vector<Block> kept;
    for (const Block& b : out)
        if (b.lines || b.kind == "intro" || b.kind == "outro") kept.push_back(b);
    return kept;
}

std::pair<JsonValue, std::string> form(const std::string& text, const JsonValue& sheet, std::optional<double> seconds) {
    const std::vector<Block> bl = blocks(text);
    const bool sung = std::any_of(bl.begin(), bl.end(), [](const Block& b) {
        return b.kind == "verse" || b.kind == "chorus" || b.kind == "pre_chorus" || b.kind == "bridge";
    });
    if (bl.empty() || !sung) return {JsonValue(), ""};
    double bpm = sheet.is_object() && sheet["bpm"].is_number() ? sheet["bpm"].as_number() : 0.0;
    if (bpm == 0.0) bpm = 90.0;
    if (!(bpm > 0.0) || !std::isfinite(bpm)) throw std::invalid_argument("lyric_form: bpm must be positive");
    const bool asked = seconds && *seconds != 0.0;
    const long long want = asked ? py::to_ll(py::round0(*seconds * bpm / 240.0)) : 0;

    auto build = [&](int per_line) {
        std::vector<Sec> secs;
        std::map<std::string, int> seen;
        for (const Block& b : bl) {
            const int occ = seen[b.kind]++;
            const std::string melody = (b.kind == "outro" && b.lines) ? "motif" : melody_of(b.kind);
            secs.push_back({b.kind, melody, bars_for(b.lines, per_line), energy_of(b.kind, occ)});
        }
        if (secs.front().name != "intro") secs.insert(secs.begin(), {"intro", "sparse", 4, 2});
        if (secs.back().name != "outro") secs.push_back({"outro", "sparse", 4, 2});
        if (want) {
            for (Sec* s : {&secs.front(), &secs.back()}) {   // the intro, then the outro, stretch toward the length
                long long total = 0;
                for (const Sec& x : secs) total += x.bars;
                if (total + 4 <= want && s->bars < 8) s->bars = 8;
            }
        }
        return secs;
    };
    auto total_of = [](const std::vector<Sec>& v) {
        long long t = 0;
        for (const Sec& s : v) t += s.bars;
        return t;
    };
    std::vector<Sec> secs;
    if (want) {   // bars a sung line: the length asked decides (1, 2 or 4)
        bool have = false;
        long long best = 0;
        for (int p : {2, 1, 4}) {
            std::vector<Sec> c = build(p);
            const long long d = std::llabs(total_of(c) - want);
            if (!have || d < best) secs = std::move(c), best = d, have = true;
        }
    } else {
        secs = build(bpm <= 140 ? 2 : 1);
    }
    const long long total = total_of(secs);
    std::string names;
    JsonValue::Array arr;
    for (size_t i = 0; i < secs.size(); ++i) {
        if (i) names += " / ";
        names += secs[i].name + " " + std::to_string(secs[i].bars);
        JsonValue::Object o;
        o["name"] = secs[i].name;
        o["bars"] = secs[i].bars;
        o["energy"] = secs[i].energy;
        o["melody"] = secs[i].melody;
        arr.emplace_back(std::move(o));
    }
    char buf[512];   // %.0f of an absurd value prints every digit, as Python does
    std::snprintf(buf, sizeof buf, "%.0f", double(total) * 240.0 / bpm);
    std::string note = "form from your lyrics: " + names + " (" + std::to_string(total) + " bars, " + buf + " s";
    if (asked) {
        std::snprintf(buf, sizeof buf, "%.0f", *seconds);
        note += std::string("; ") + buf + " s asked";
    }
    note += ")";
    return {JsonValue(std::move(arr)), note};
}

bool sings_outro(const std::string& text) {
    for (const Block& b : blocks(text))
        if (b.kind == "outro" && b.lines > 0) return true;
    return false;
}

}  // namespace lyric_form

// ---------------------------------------------------------------------------------------------------- channels
namespace channels {

std::vector<std::pair<std::string, std::string>> reclaim(std::vector<Part>& parts, std::vector<std::string>* dropped) {
    static const std::vector<std::string> wants = {"ambience", "rain"};
    static const std::vector<std::string> one_shots = {"impact", "riser", "revcym"};
    auto find = [&parts](const std::string& n) -> Part* {
        // a dict keeps one entry a name: the last one given wins
        Part* p = nullptr;
        for (Part& x : parts)
            if (x.name == n) p = &x;
        return p;
    };
    auto in = [](const std::vector<std::string>& v, const std::string& s) { return std::find(v.begin(), v.end(), s) != v.end(); };
    std::vector<std::string> need;
    for (const std::string& r : wants) {
        const Part* p = find(r);
        if (p && !p->channel && p->notes) need.push_back(r);
    }
    if (need.empty()) return {};
    auto on = [&](const std::string& r) {
        const Part* p = find(r);
        return p && p->channel && *p->channel != 9;
    };
    std::vector<std::string> donors, seen;
    for (const Part& p : parts) {
        if (in(seen, p.name)) continue;
        seen.push_back(p.name);
        if (p.name != "drums" && p.name != "hits" && !in(wants, p.name) && on(p.name) && !find(p.name)->notes)
            donors.push_back(p.name);
    }
    std::vector<std::string> shots;
    for (const std::string& r : one_shots)
        if (find(r) && on(r) && find(r)->notes) shots.push_back(r);
    std::stable_sort(shots.begin(), shots.end(), [&](const std::string& a, const std::string& b) {
        const auto ka = std::make_pair(find(a)->notes, std::find(one_shots.begin(), one_shots.end(), a) - one_shots.begin());
        const auto kb = std::make_pair(find(b)->notes, std::find(one_shots.begin(), one_shots.end(), b) - one_shots.begin());
        return ka < kb;
    });
    donors.insert(donors.end(), shots.begin(), shots.end());
    std::vector<std::pair<std::string, std::string>> moved;
    for (const std::string& r : need) {
        if (donors.empty()) break;
        const std::string d = donors.front();
        donors.erase(donors.begin());
        Part* pr = find(r);
        Part* pd = find(d);
        pr->channel = pd->channel;
        pd->channel.reset();
        if (dropped) {
            auto it = std::find(dropped->begin(), dropped->end(), r);
            if (it != dropped->end()) dropped->erase(it);
            if (pd->notes && !in(*dropped, d)) dropped->push_back(d);
        }
        moved.emplace_back(r, d);
    }
    return moved;
}

}  // namespace channels

}  // namespace pmg::compose
