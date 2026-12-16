// The orchestrator (port of music/compose/orchestrator.py): fills the soundscape with the genre's ensemble parts --
// what each new part does, where it sits, when it plays and which instrument plays it -- realised in the composer's
// own harmony, up to the 14 melodic MIDI channels.
#include <algorithm>
#include <cmath>
#include <map>
#include <set>
#include <string>

#include "pmg/compose/composer.h"
#include "pmg/pymath.h"

namespace pmg::compose::orch {

namespace {
using W = studio::palette::Weighted;

const std::vector<std::pair<std::string, std::vector<std::string>>>& templates() {
    static const std::vector<std::pair<std::string, std::vector<std::string>>> T = {
        {"trap", {"bell", "texture", "choir", "strings_hi", "pluck", "brass_stabs", "strings_lo", "woodwind"}},
        {"rnb", {"keys2", "guitar_tx", "strings_hi", "texture", "choir", "woodwind", "bell", "pluck"}},
        {"soul", {"organ", "guitar_tx", "strings_hi", "brass_stabs", "woodwind", "keys2", "choir", "strings_lo"}},
        {"gospel", {"organ", "choir", "brass_stabs", "keys2", "strings_hi", "counter2"}},
        {"jazz", {"keys2", "woodwind", "brass_stabs", "guitar_tx", "strings_hi"}},
        {"funk", {"brass_stabs", "guitar_tx", "organ", "keys2", "woodwind", "strings_hi"}},
        {"hiphop", {"strings_hi", "keys2", "brass_stabs", "bell", "choir", "texture", "strings_lo"}},
        {"lofi", {"keys2", "guitar_tx", "texture", "woodwind", "bell"}},
        {"pop", {"pluck", "strings_hi", "bell", "keys2", "guitar_tx", "choir", "texture"}},
        {"rock", {"organ", "strings_hi", "keys2", "guitar_tx", "strings_lo"}},
        {"metal", {"choir", "strings_lo", "strings_hi", "organ"}},
        {"country", {"guitar_tx", "organ", "strings_hi", "keys2"}},
        {"blues", {"organ", "keys2", "brass_stabs", "guitar_tx"}},
        {"orchestral", {"strings_hi", "strings_lo", "woodwind", "counter2", "brass_stabs", "bell", "choir", "texture"}},
        {"electronic", {"pluck", "texture", "keys2", "bell", "strings_hi", "choir"}},
        {"ambient", {"texture", "bell", "strings_hi", "choir", "woodwind"}},
        {"latin", {"brass_stabs", "guitar_tx", "perc_mel", "keys2", "woodwind", "strings_hi"}},
        {"afro", {"perc_mel", "guitar_tx", "brass_stabs", "keys2", "pluck", "woodwind"}},
        {"reggae", {"organ", "brass_stabs", "guitar_tx", "keys2", "woodwind"}}};
    return T;
}

int max_extra(const std::string& g) {
    static const std::map<std::string, int> M = {{"trap", 2}, {"rnb", 3}, {"soul", 4}, {"hiphop", 3}, {"lofi", 3},
                                                 {"rock", 2}, {"metal", 2}, {"pop", 3}, {"electronic", 4}};
    auto it = M.find(g);
    return it == M.end() ? 99 : it->second;
}

const std::set<std::string> BIG_ONLY = {"strings_hi", "brass_stabs", "choir", "bell", "strings_lo", "counter2"};
const std::set<std::string> BIG = {"chorus", "drop", "hook", "final"};
const char* const STAB_CELLS[5] = {"...x.......x....", "......x...x.....", "x.....x.....x...", "...x..x.......x.",
                                   "......x.x.....x."};

long long floor_ll(double x) { return static_cast<long long>(std::floor(x)); }
long long ceil_ll(double x) { return static_cast<long long>(std::ceil(x)); }

int how_many(double cx, int template_len, int budget) {
    if (cx < 0.35 || budget <= 0) return 0;
    int want = static_cast<int>(py::round0(template_len * std::min(1.0, (cx - 0.25) / 0.65)));
    return std::max(0, std::min(budget, want));
}

bool plays_in(const Composer& c, const std::string& sl, const Section& s, int e) {
    const SlotDef& spec = *slot(sl);
    if (e < spec.e) return false;
    if (BIG_ONLY.count(sl) && c.cx < 0.85 && !BIG.count(s.name) && !c.mark(s, "final") && e < 5) return false;
    if (c.mark(s, "stripped")) return false;
    return true;
}

int fit(int p, int lo, int hi) {
    while (p < lo) p += 12;
    while (p > hi) p -= 12;
    return p;
}

std::vector<int> tones_in(const Composer& c, const Chord& ch, int lo, int hi) {
    std::set<int> out;
    for (int t : ch.tones) {
        int pc = py::mod(c.tonic + t, 12);
        for (int p = lo + py::mod(pc - lo, 12); p <= hi; p += 12) out.insert(p);
    }
    return std::vector<int>(out.begin(), out.end());
}

struct Span { const Chord* ch; const Section* s; int e; };
std::vector<Span> spans(const Composer& c, const std::string& sl) {
    std::vector<Span> out;
    for (const auto& ch : c.chords) {
        const Section& s = c.section_at(ch.start);
        int e = c.energy_at(ch.start);
        if (plays_in(c, sl, s, e)) out.push_back({&ch, &s, e});
    }
    return out;
}

template <class T>
const T& choice(PyRandom& r, const std::vector<T>& v) { return v[static_cast<size_t>(r.randbelow(static_cast<long long>(v.size())))]; }

void upper_keys(Composer& c, const std::string& sl, int lo, int hi, PyRandom&) {
    std::vector<int> prev;
    bool have = false;
    for (auto [chp, sp, e] : spans(c, sl)) {
        const Chord& ch = *chp;
        auto v = c.voicing(ch, lo, hi, have ? &prev : nullptr, 3);
        prev = v;
        have = true;
        std::vector<std::pair<double, double>> hits =
            e >= 5 ? std::vector<std::pair<double, double>>{{0.0, ch.end - ch.start}} : std::vector<std::pair<double, double>>{{1.0, 1.0}, {2.5, 1.0}};
        for (long long bar0 = floor_ll(ch.start / 4); bar0 < ceil_ll(ch.end / 4 - 1e-9); ++bar0) {
            for (auto [off, ln] : hits) {
                double b = e < 5 ? bar0 * 4.0 + off : ch.start;
                if (ch.start - 1e-6 <= b && b < ch.end - 1e-6)
                    for (int p : v) c.add(sl, b, std::min(ln, ch.end - b) * 0.92, p, 58 + 5 * e);
                if (e >= 5) break;
            }
        }
    }
}

void string_line(Composer& c, const std::string& sl, int lo, int hi, PyRandom&) {
    std::optional<int> prev;
    for (auto [chp, sp, e] : spans(c, sl)) {
        const Chord& ch = *chp;
        auto cands = tones_in(c, ch, lo, hi);
        std::set<int> want = {py::mod(ch.tones[1], 12), py::mod(ch.tones.back(), 12)};
        std::vector<int> guide;
        for (int p : cands)
            if (want.count(py::mod(p - c.tonic, 12))) guide.push_back(p);
        if (guide.empty()) guide = cands;
        if (guide.empty()) throw ComposerError("orchestrator: no chord tone in the string line's register");
        int ref = prev ? *prev : static_cast<int>(py::floordiv(lo + hi, 2));
        int p = guide[0];
        for (int q : guide)
            if (std::abs(q - ref) < std::abs(p - ref)) p = q;
        prev = p;
        c.add(sl, ch.start, ch.end - ch.start - 0.05, p, 64 + 5 * e);
    }
}

void low_sustain(Composer& c, const std::string& sl, int lo, int hi, PyRandom&) {
    for (auto [chp, sp, e] : spans(c, sl)) {
        const Chord& ch = *chp;
        int root = fit(c.tonic + ch.root, lo, hi);
        c.add(sl, ch.start, ch.end - ch.start - 0.05, root, 66 + 4 * e);
        if (e >= 5) c.add(sl, ch.start, ch.end - ch.start - 0.05, fit(root + 7, lo, hi), 60 + 4 * e);
    }
}

void stabs(Composer& c, const std::string& sl, int lo, int hi, PyRandom& r) {
    std::string cell = STAB_CELLS[r.randbelow(5)];
    for (auto [chp, sp, e] : spans(c, sl)) {
        const Chord& ch = *chp;
        auto v = c.voicing(ch, lo, hi, nullptr, e >= 5 ? 4 : 3);
        for (long long bar0 = floor_ll(ch.start / 4); bar0 < ceil_ll(ch.end / 4 - 1e-9); ++bar0)
            for (size_t i = 0; i < cell.size(); ++i) {
                double b = bar0 * 4 + i / 4.0;
                if (cell[i] != '.' && ch.start - 1e-6 <= b && b < ch.end - 1e-6)
                    for (int p : v) c.add(sl, b, 0.3, p, 86 + 4 * e);
            }
    }
}

void answer_line(Composer& c, const std::string& sl, int lo, int hi, PyRandom& r) {
    std::vector<Note> lead;
    if (c.parts.count("lead")) lead = c.parts.at("lead").notes;
    std::sort(lead.begin(), lead.end());
    std::vector<std::pair<double, double>> gaps;
    for (size_t i = 0; i + 1 < lead.size(); ++i) {
        double g0 = lead[i].beat + lead[i].dur, g1 = lead[i + 1].beat;
        if (g1 - g0 >= 1.5) gaps.emplace_back(g0 + 0.25, g1 - 0.25);
    }
    std::vector<int> motif;
    for (const auto& n : c.motif_notes)
        if (n.g && motif.size() < 5) motif.push_back(*n.g);
    for (auto [g0, g1] : gaps) {
        const Section& s = c.section_at(g0);
        int e = c.energy_at(g0);
        if (!plays_in(c, sl, s, e)) continue;
        auto tones = tones_in(c, c.chord_at(g0), lo, hi);
        if (tones.empty()) continue;
        double t = std::ceil(g0 * 2) / 2.0;
        long long i = r.randrange(static_cast<long long>(tones.size()));
        const double step = 0.5;
        int k = 0;
        while (t < g1 - 0.25 && k < 6) {
            long long off = motif.empty() ? k : motif[static_cast<size_t>(k) % motif.size()];
            int p = tones[static_cast<size_t>(py::mod(i + off, static_cast<long long>(tones.size())))];
            c.add(sl, t, step * 0.9, p, 70 + 4 * e);
            t += step;
            ++k;
        }
    }
}

void ostinato(Composer& c, const std::string& sl, int lo, int hi, PyRandom& r) {
    double unit = c.bpm <= 108 ? 0.25 : 0.5;
    static const std::vector<std::vector<int>> SHAPES = {{0, 1, 2, 1}, {0, 2, 1, 2}, {0, 1, 2, 3}, {2, 1, 0, 1}};
    const auto& shape = choice(r, SHAPES);
    for (auto [chp, sp, e] : spans(c, sl)) {
        const Chord& ch = *chp;
        auto tones = tones_in(c, ch, lo, hi);
        if (tones.size() > 4) tones.resize(4);
        if (tones.size() < 3) continue;
        double b = ch.start;
        size_t i = 0;
        while (b < ch.end - 1e-6) {
            int p = tones[static_cast<size_t>(shape[i % shape.size()]) % tones.size()];
            c.add(sl, b, unit * 0.8, p, 60 + 5 * e + (std::fabs(py::mod(b, 1.0)) < 1e-6 ? 8 : 0));
            b += unit;
            ++i;
        }
    }
}

void sparkle(Composer& c, const std::string& sl, int lo, int hi, PyRandom& r) {
    for (auto [chp, sp, e] : spans(c, sl)) {
        const Chord& ch = *chp;
        auto tones = tones_in(c, ch, lo, hi);
        if (tones.empty()) continue;
        std::vector<int> top(tones.size() > 3 ? tones.end() - 3 : tones.begin(), tones.end());
        for (long long bar0 = floor_ll(ch.start / 4); bar0 < ceil_ll(ch.end / 4 - 1e-9); ++bar0) {
            if (py::mod(bar0 - sp->start, 2LL) && c.cx < 0.8) continue;
            double b = std::max(ch.start, bar0 * 4.0);
            if (b < ch.end - 1e-6) {
                c.add(sl, b, 1.5, choice(r, top), 70 + 4 * e);
                if (c.cx >= 0.75 && b + 2.5 < ch.end) c.add(sl, b + 2.5, 1.0, choice(r, top), 64 + 4 * e);
            }
        }
    }
}

void vowel_pad(Composer& c, const std::string& sl, int lo, int hi, PyRandom&) {
    std::vector<int> prev;
    bool have = false;
    for (auto [chp, sp, e] : spans(c, sl)) {
        const Chord& ch = *chp;
        auto v = c.voicing(ch, lo, hi, have ? &prev : nullptr, 4);
        prev = v;
        have = true;
        for (int p : v) c.add(sl, ch.start, ch.end - ch.start - 0.05, p, 62 + 4 * e);
    }
}

void guitar_texture(Composer& c, const std::string& sl, int lo, int hi, PyRandom& r) {
    double unit = c.bpm <= 90 ? 0.25 : 0.5;
    static const std::vector<std::vector<int>> SHAPES = {{0, 2, 1, 3}, {0, 1, 2, 1}, {3, 1, 2, 0}, {0, 2, 3, 2}};
    std::map<std::string, std::vector<int>> shapes;
    for (auto [chp, sp, e] : spans(c, sl)) {
        const Chord& ch = *chp;
        if (!shapes.count(sp->name)) shapes[sp->name] = choice(r, SHAPES);
        auto tones = tones_in(c, ch, lo, hi);
        if (tones.size() > 4) tones.resize(4);
        if (tones.size() < 3) continue;
        const auto& sh = shapes[sp->name];
        double b = ch.start;
        size_t i = 0;
        while (b < ch.end - 1e-6) {
            c.add(sl, b, unit * 1.6, tones[static_cast<size_t>(sh[i % 4]) % tones.size()],
                  58 + 5 * e + (std::fabs(py::mod(b, 1.0)) < 1e-6 ? 6 : 0));
            b += unit;
            ++i;
        }
    }
}

void held_mid(Composer& c, const std::string& sl, int lo, int hi, PyRandom&) {
    std::vector<int> prev;
    bool have = false;
    for (auto [chp, sp, e] : spans(c, sl)) {
        const Chord& ch = *chp;
        auto v = c.voicing(ch, lo, hi, have ? &prev : nullptr, 3);
        prev = v;
        have = true;
        for (int p : v) c.add(sl, ch.start, ch.end - ch.start - 0.05, p, 60 + 4 * e);
    }
}

void evolving(Composer& c, const std::string& sl, int lo, int hi, PyRandom&) {
    std::optional<double> last;
    for (auto [chp, sp, e] : spans(c, sl)) {
        const Chord& ch = *chp;
        if (last && ch.start < *last) continue;
        double ln = std::min(8.0, std::max(ch.end - ch.start, 4.0));
        int root = fit(c.tonic + ch.root, lo, lo + 12);
        for (int p : {root, root + 7, root + 14})
            if (p <= hi) c.add(sl, ch.start, ln - 0.1, p, 48 + 3 * e);
        last = ch.start + ln;
    }
}

void third_below(Composer& c, const std::string& sl, int lo, int hi, PyRandom& r) {
    std::vector<Note> src;
    if (c.parts.count("counter")) src = c.parts.at("counter").notes;
    std::sort(src.begin(), src.end());
    if (src.empty()) return string_line(c, sl, lo, hi, r);
    for (const auto& n : src) {
        const Section& s = c.section_at(n.beat);
        if (!plays_in(c, sl, s, c.energy_at(n.beat))) continue;
        auto pcs = c.pcs_at(n.beat);
        int q = n.pitch - 1, steps = 0;
        while (steps < 2 && q > n.pitch - 6) {
            if (pcs.count(py::mod(q, 12))) {
                ++steps;
                if (steps == 2) break;
            }
            --q;
        }
        c.add(sl, n.beat, n.dur, fit(q, lo, hi), std::max(1, n.vel - 6));
    }
}

using Func = void (*)(Composer&, const std::string&, int, int, PyRandom&);
Func func_of(const std::string& f) {
    static const std::map<std::string, Func> F = {
        {"upper_keys", upper_keys}, {"string_line", string_line}, {"low_sustain", low_sustain}, {"stabs", stabs},
        {"answer_line", answer_line}, {"ostinato", ostinato}, {"sparkle", sparkle}, {"vowel_pad", vowel_pad},
        {"guitar_texture", guitar_texture}, {"held_mid", held_mid}, {"evolving", evolving}, {"third_below", third_below}};
    return F.at(f);
}
}  // namespace

const std::vector<SlotDef>& slots() {
    static const std::vector<SlotDef> S = {
        {"keys2", "upper_keys", W{{"rhodes", 3}, {"wurlitzer", 1}, {"dx_ep", 2}, {"piano", 2}, {"vibraphone", 1}}, 64, 86, 3, -0.35, 70, -13.0, "chords"},
        {"strings_hi", "string_line", W{{"strings", 3}, {"slow_strings", 2}, {"violin", 1}, {"synth_strings", 1}}, 67, 91, 4, 0.3, 85, -12.5, "line"},
        {"strings_lo", "low_sustain", W{{"cello", 2}, {"strings", 2}, {"slow_strings", 1}, {"contrabass", 1}}, 40, 62, 4, -0.2, 75, -13.5, "pad"},
        {"brass_stabs", "stabs", W{{"brass_section", 3}, {"synth_brass", 1}, {"brass_stab", 2}, {"trumpet", 1}, {"french_horn", 1}}, 55, 79, 4, 0.25, 60, -12.0, "chords"},
        {"woodwind", "answer_line", W{{"flute", 3}, {"clarinet", 2}, {"oboe", 1}, {"alto_sax", 1}, {"soprano_sax", 1}}, 62, 91, 3, 0.4, 75, -14.0, "line"},
        {"pluck", "ostinato", W{{"pluck_synth", 3}, {"harp", 1}, {"nylon_guitar", 1}, {"clean_guitar", 1}, {"marimba", 1}, {"pizzicato", 1}}, 60, 84, 3, 0.45, 65, -14.5, "arp"},
        {"bell", "sparkle", W{{"glockenspiel", 2}, {"celesta", 2}, {"tubular_bells", 1}, {"crystal", 1}, {"music_box", 1}, {"vibraphone", 1}}, 76, 100, 4, -0.45, 85, -17.0, "arp"},
        {"choir", "vowel_pad", W{{"oohs", 3}, {"choir", 2}, {"choir_pad", 1}, {"synth_voice", 1}}, 55, 76, 4, 0.0, 95, -14.0, "pad"},
        {"guitar_tx", "guitar_texture", W{{"clean_guitar", 3}, {"jazz_guitar", 1}, {"nylon_guitar", 1}, {"steel_guitar", 1}, {"muted_guitar", 1}}, 52, 79, 3, -0.5, 60, -14.0, "arp"},
        {"organ", "held_mid", W{{"drawbar_organ", 3}, {"rock_organ", 1}, {"church_organ", 1}}, 48, 72, 3, 0.15, 65, -15.0, "pad"},
        {"perc_mel", "ostinato", W{{"marimba", 2}, {"kalimba", 2}, {"steel_drums", 1}, {"balafon", 1}, {"vibraphone", 1}}, 60, 84, 3, 0.35, 55, -15.0, "arp"},
        {"texture", "evolving", W{{"atmosphere", 3}, {"sweep_pad", 2}, {"halo_pad", 2}, {"dream_pad", 2}, {"bowed_pad", 1}, {"warm_pad", 1}}, 48, 79, 2, 0.0, 100, -16.5, "pad"},
        {"counter2", "third_below", W{{"french_horn", 2}, {"cello", 1}, {"trombone", 1}, {"clarinet", 1}, {"viola", 1}}, 48, 74, 4, -0.3, 75, -14.0, "line"},
    };
    return S;
}

const SlotDef* slot(const std::string& name) {
    for (const auto& s : slots())
        if (s.name == name) return &s;
    return nullptr;
}

int melodic_parts(const Composer& c) {
    int n = 0;
    for (const auto& [r, p] : c.parts)
        if (p.channel && *p.channel != 9 && !p.kit) ++n;
    return n;
}

JsonValue orchestrate(Composer& c) {
    JsonValue::Object rep;
    rep["budget"] = JsonValue(MAX_MELODIC);
    rep["core"] = JsonValue(melodic_parts(c));
    JsonValue::Array added;
    auto finish = [&]() {
        rep["added"] = JsonValue(added);
        return JsonValue(rep);
    };
    if (c.allowed_roles || !c.cx_explicit) return finish();
    std::string group = c.group;
    const std::vector<std::string>* tpl = nullptr;
    for (const auto& [g, t] : templates())
        if (g == group) tpl = &t;
    if (!tpl) {
        group = "pop";
        for (const auto& [g, t] : templates())
            if (g == group) tpl = &t;
    }
    std::vector<std::string> todo;
    for (const auto& sl : *tpl)
        if (!c.parts.count(sl)) todo.push_back(sl);
    int n = std::min(how_many(c.cx, static_cast<int>(tpl->size()), MAX_MELODIC - melodic_parts(c)), max_extra(group));
    studio::palette::Band band;
    if (c.pal)
        for (const auto& r : c.pick_order)
            if (c.picks.at(r)) band.emplace_back(c.picks.at(r)->kind, std::to_string(c.picks.at(r)->bank) + ":" + std::to_string(c.picks.at(r)->program));
    const std::string mood = c.sheet.has("mood") && c.sheet["mood"].is_string() ? c.sheet["mood"].as_string() : "";
    for (size_t i = 0; i < todo.size() && static_cast<int>(i) < n; ++i) {
        const std::string& sl = todo[i];
        const SlotDef& spec = *slot(sl);
        auto r = studio::salted_rng(c.seed, "orch|" + sl);
        std::optional<studio::palette::Pick> pk;
        if (c.pal) pk = c.pal->pick_slot(c.genre, spec.kinds, c.seed, "orch|" + sl, mood, {}, band);
        int bank, prog, rlo, rhi;
        std::string name, kind;
        if (pk) {
            bank = pk->bank;
            prog = pk->program;
            name = pk->name;
            kind = pk->kind;
            rlo = pk->lo;
            rhi = pk->hi;
        } else {
            kind = spec.kinds[0].first;
            const auto* k = studio::palette::find_kind(kind);
            bank = 0;
            prog = k->program;
            name = "GM " + std::to_string(k->program);
            rlo = k->lo;
            rhi = k->hi;
        }
        if (melodic_parts(c) >= MAX_MELODIC) {
            rep["full"] = JsonValue(true);
            break;
        }
        Part& pt = c.part(sl, prog, std::nullopt, bank);
        if (!pt.channel) break;
        int lo = std::max(spec.lo, rlo), hi = std::min(spec.hi, rhi);
        if (hi - lo < 10) {
            lo = rlo;
            hi = rhi;
        }
        func_of(spec.func)(c, sl, lo, hi, r);
        if (c.parts.at(sl).notes.empty()) {
            c.remove_part(sl);
            continue;
        }
        JsonValue::Object info;
        info["kind"] = JsonValue(kind);
        info["preset"] = JsonValue(name);
        info["bank"] = JsonValue(bank);
        info["program"] = JsonValue(prog);
        info["func"] = JsonValue(spec.func);
        c.ensemble.emplace_back(sl, JsonValue(std::move(info)));
        if (pk) {
            if (!c.picks.count(sl)) c.pick_order.push_back(sl);
            c.picks[sl] = pk;
            band.emplace_back(pk->kind, std::to_string(pk->bank) + ":" + std::to_string(pk->program));
        }
        added.emplace_back(sl);
    }
    rep["total"] = JsonValue(melodic_parts(c));
    return finish();
}

}  // namespace pmg::compose::orch

namespace pmg::compose {
std::set<int> Composer::pcs_at(double beat) const {
    std::set<int> out;
    for (int x : chord_at(beat).cscale) out.insert(py::mod(tonic + x, 12));
    return out;
}
}  // namespace pmg::compose
