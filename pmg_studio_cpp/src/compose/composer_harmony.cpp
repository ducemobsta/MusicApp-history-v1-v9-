// The composer's harmony (port of composer.py: make_chord, colour_chord, section_progression, plan_harmony,
// _period_cadences, voicing, voicing_style, chord_colours, styled_voicing).
#include <algorithm>
#include <cmath>
#include <set>
#include <string>

#include "pmg/compose/composer.h"
#include "pmg/pymath.h"

namespace pmg::compose {

namespace {
const int PARALLEL_MINOR[7] = {0, 2, 3, 5, 7, 8, 10};

bool is_minorish(const std::string& m) {
    return m == "minor" || m == "dorian" || m == "harmonic_minor" || m == "phrygian" || m == "phrygian_dominant";
}
bool is_cadential(const std::string& f) {
    return f == "ambient" || f == "orchestral" || f == "pop" || f == "world" || f == "jazz";
}

size_t distinct(const std::vector<Degree>& p) {
    std::vector<Degree> seen;
    for (const auto& d : p)
        if (std::find(seen.begin(), seen.end(), d) == seen.end()) seen.push_back(d);
    return seen.size();
}

Degree deg(int d) { return Degree{d, ""}; }
bool is_int_deg(const Degree& d, int v) { return !d.is_spec() && d.d == v; }

Chord build_chord(int degree, int root, std::vector<int> tones, std::vector<int> cscale, int tonic) {
    Chord c;
    c.degree = degree;
    c.root = root;
    for (int t : tones) c.pcs.insert(py::mod(tonic + t, 12));
    c.tones = std::move(tones);
    c.cscale = std::move(cscale);
    return c;
}

long long lead_cost(std::vector<int> a, std::vector<int> b) {   // sum(|x - y| for x, y in zip(sorted(a), sorted(b)))
    std::sort(a.begin(), a.end());
    std::sort(b.begin(), b.end());
    long long s = 0;
    for (size_t i = 0; i < std::min(a.size(), b.size()); ++i) s += std::abs(a[i] - b[i]);
    return s;
}

double centre_cost(const std::vector<int>& v, int lo, int hi) {
    double sum = 0;
    for (int x : v) sum += x;
    return std::fabs(sum / static_cast<double>(v.size()) - (lo + hi) / 2.0) * static_cast<double>(v.size());
}

}  // namespace

Chord Composer::make_chord(const Degree& degree, std::optional<Degree> next) const {
    if (degree.is_spec()) return colour_chord(degree.spec);
    const auto& sc = scale;
    bool rich = cx_explicit && cx >= 0.45 && (group == "soul" || group == "gospel" || group == "jazz");
    bool ninths = od_get(*od_get(table("COMPLEXITY"), complexity), "ninths")->as_bool();
    int n = sevenths ? ((ninths || rich) ? 5 : 4) : 3;
    auto stack = [&](int d) {
        std::vector<int> out;
        for (int j = 0; j < n; ++j) out.push_back(sc[static_cast<size_t>((d + 2 * j) % 7)] + 12 * ((d + 2 * j) / 7) - (d >= 7 ? 12 : 0));
        return out;
    };
    int d = py::mod(degree.d, 7);
    std::vector<int> tones = stack(d);
    int third = tones[1] - tones[0], fifth = tones[2] - tones[0];
    if ((third == 3 && fifth == 6) || (third == 4 && fifth == 8)) {
        d = py::mod(d - 2, 7);
        tones = stack(d);
    }
    std::vector<int> cscale(sc.begin(), sc.end());
    bool next_tonic = !next || is_int_deg(*next, 0);
    if ((mode == "minor" || mode == "harmonic_minor" || mode == "dorian") && d == 4 &&
        (next_tonic || mode == "harmonic_minor")) {
        tones[1] = tones[0] + 4;
        if (n >= 4) tones[3] = tones[0] + 10;
        cscale[6] = 11;
    }
    if (mode == "harmonic_minor" && d != 4) cscale[6] = 10;
    int root = py::mod(tones[0], 12);
    return build_chord(d, root, tones, cscale, tonic);
}

Chord Composer::colour_chord(const std::string& spec) const {
    int n = sevenths ? 4 : 3;
    if (spec == "V/V") {
        int root = scale[1];
        std::vector<int> tones = {root, root + 4, root + 7};
        if (n == 4) tones.push_back(root + 10);
        std::vector<int> cscale(scale.begin(), scale.end());
        cscale[3] = scale[3] == 5 ? py::mod(scale[3] + 1, 12) : scale[3];
        Chord ch = build_chord(1, py::mod(root, 12), tones, cscale, tonic);
        ch.spec = spec;
        return ch;
    }
    int d;
    if (spec == "bIII") d = 2;
    else if (spec == "iv") d = 3;
    else if (spec == "bVI") d = 5;
    else if (spec == "bVII") d = 6;
    else throw ComposerError("unknown colour chord: " + spec);
    std::vector<int> tones;
    for (int j = 0; j < n; ++j) tones.push_back(PARALLEL_MINOR[(d + 2 * j) % 7] + 12 * ((d + 2 * j) / 7));
    Chord ch = build_chord(d, py::mod(tones[0], 12), tones, std::vector<int>(PARALLEL_MINOR, PARALLEL_MINOR + 7), tonic);
    ch.spec = spec;
    return ch;
}

std::vector<Degree> Composer::section_progression(const Section& s, const std::vector<Degree>& prog) const {
    std::vector<Degree> p = prog;
    if (distinct(p) <= 1) return p;
    bool minorish = is_minorish(mode);
    if ((s.name == "chorus" || s.name == "drop") && is_int_deg(p[0], 0)) {
        for (size_t i = 0; i < p.size(); ++i) {
            if (is_int_deg(p[i], 3) || is_int_deg(p[i], 5)) {
                if (i) std::rotate(p.begin(), p.begin() + static_cast<long>(i), p.end());
                break;
            }
        }
    } else if (s.name == "pre_chorus" || s.name == "build") {
        p = minorish ? std::vector<Degree>{deg(5), deg(6)} : std::vector<Degree>{deg(1), deg(2), deg(3), deg(4)};
    } else if (s.name == "bridge" || s.name == "breakdown") {
        if (!minorish && (is_cadential(family) || family == "pop" || family == "urban" || family == "rock")) {
            p = {Degree{0, "bVI"}, Degree{0, "bVII"}, deg(3), deg(4)};
        } else if (minorish) {
            p = {deg(2), deg(5), deg(6), deg(4)};
        } else {
            std::vector<Degree> q;
            for (size_t i = std::min<size_t>(2, p.size()); i < p.size(); ++i) q.push_back(p[i]);
            for (size_t i = 0; i < std::min<size_t>(2, p.size()); ++i) q.push_back(p[i]);
            p = q;
        }
    }
    return p;
}

void Composer::plan_harmony() {
    std::vector<Degree> prog;
    const JsonValue& pd = sheet.has("progression_degrees") ? sheet["progression_degrees"] : JsonValue();
    if (pd.is_array() && !pd.as_array().empty()) {
        for (const auto& v : pd.as_array()) {
            if (v.is_string()) prog.push_back(Degree{0, v.as_string()});
            else if (v.is_number()) prog.push_back(deg(py::to_int(v.as_number())));
            else throw ComposerError("sheet.progression_degrees: a degree is neither a number nor a chord name");
        }
    } else {
        const JsonValue* pr = od_get(table("PROGRESSIONS"), sheet["progression"].as_string(""));
        if (!pr) throw ComposerError("sheet.progression: unknown progression");
        for (const auto& v : pr->as_array()) prog.push_back(v.is_string() ? Degree{0, v.as_string()} : deg(v.as_int()));
    }
    if (prog.empty()) throw ComposerError("sheet.progression: no chords");
    const JsonValue* hr = od_get(table("HARMONIC_RHYTHM"), sheet["harmonic_rhythm"].as_string(""));
    if (!hr) throw ComposerError("sheet.harmonic_rhythm: unknown");
    int bpc = hr->as_int();
    if (bpm >= 150 && bpc == 2) bpc = 4;
    std::vector<std::tuple<double, double, Degree>> slots;
    for (const auto& s : sections) {
        std::vector<Degree> p = section_progression(s, prog);
        if (s.name == "intro" && s.energy <= 1 && p.size() > 2 && bpc <= 4) p = {p[0], p[0], p[1], p[1]};
        int beats = s.bars * 4, t = 0;
        size_t i = 0;
        std::vector<std::tuple<double, double, Degree>> sec_slots;
        while (t < beats) {
            int dur = std::min(bpc, beats - t);
            sec_slots.emplace_back(s.start * 4 + t, dur, p[i % p.size()]);
            t += dur;
            ++i;
        }
        if (is_cadential(family) && distinct(p) > 1 && s.bars >= 8) period_cadences(s, sec_slots);
        slots.insert(slots.end(), sec_slots.begin(), sec_slots.end());
    }
    if (loop) {
        if (!slots.empty() && is_int_deg(std::get<2>(slots.back()), 0) && distinct(prog) > 1) {
            auto& last = slots.back();
            if (std::get<1>(last) >= 4) {
                std::get<1>(last) -= 2;
                double st = std::get<0>(last) + std::get<1>(last);
                slots.emplace_back(st, 2.0, deg(4));
            } else {
                std::get<2>(last) = deg(4);
            }
        }
    } else {
        double last_bar = end_beat - 4;
        std::vector<std::tuple<double, double, Degree>> keep;
        for (auto& x : slots)
            if (std::get<0>(x) < last_bar) keep.push_back(x);
        slots = std::move(keep);
        if (!slots.empty() && std::get<0>(slots.back()) + std::get<1>(slots.back()) > last_bar)
            std::get<1>(slots.back()) = last_bar - std::get<0>(slots.back());
        if (!slots.empty()) {
            const Degree& d = std::get<2>(slots.back());
            if (!(is_int_deg(d, 4) || is_int_deg(d, 3) || is_int_deg(d, 6))) std::get<2>(slots.back()) = deg(4);
        }
        slots.emplace_back(last_bar, 4.0, deg(0));
    }
    chords.clear();
    for (size_t i = 0; i < slots.size(); ++i) {
        std::optional<Degree> nxt;
        if (i + 1 < slots.size()) nxt = std::get<2>(slots[i + 1]);
        else if (loop) nxt = std::get<2>(slots[0]);
        Chord c = make_chord(std::get<2>(slots[i]), nxt);
        c.start = std::get<0>(slots[i]);
        c.end = std::get<0>(slots[i]) + std::get<1>(slots[i]);
        chords.push_back(std::move(c));
    }
}

void Composer::period_cadences(const Section& s, std::vector<std::tuple<double, double, Degree>>& sec_slots) const {
    double start_beat = s.start * 4.0;
    for (int pend = 8; pend <= s.bars; pend += 8) {
        double end = start_beat + pend * 4.0;
        if (end >= end_beat - 1e-6) continue;
        double cut = end - 8;
        std::vector<std::tuple<double, double, Degree>> keep;
        for (auto x : sec_slots) {
            if (std::get<0>(x) >= cut - 1e-6 && std::get<0>(x) < end - 1e-6) continue;
            if (std::get<0>(x) < cut && std::get<0>(x) + std::get<1>(x) > cut)
                x = std::make_tuple(std::get<0>(x), cut - std::get<0>(x), std::get<2>(x));
            keep.push_back(x);
        }
        if (bpm < 140) {
            keep.emplace_back(cut, 2.0, Degree{0, "V/V"});
            keep.emplace_back(cut + 2, 2.0, deg(4));
        } else {
            keep.emplace_back(cut, 4.0, deg(4));
        }
        keep.emplace_back(end - 4, 4.0, deg(0));
        std::stable_sort(keep.begin(), keep.end(),
                         [](const auto& a, const auto& b) { return std::get<0>(a) < std::get<0>(b); });
        sec_slots = std::move(keep);
    }
}

std::vector<int> Composer::voicing(const Chord& c, int lo, int hi, const std::vector<int>* prev, int voices) const {
    std::vector<int> pcs;
    for (int t : c.tones) pcs.push_back(py::mod(tonic + t, 12));
    if (voices > static_cast<int>(pcs.size())) pcs.push_back(pcs[0]);
    bool have_prev = prev && !prev->empty();
    std::vector<int> best;
    double best_cost = 0;
    bool found = false;
    for (size_t inv = 0; inv < pcs.size(); ++inv) {
        std::vector<int> order(pcs.begin() + static_cast<long>(inv), pcs.end());
        order.insert(order.end(), pcs.begin(), pcs.begin() + static_cast<long>(inv));
        for (int base = lo; base < hi; ++base) {
            if (py::mod(base, 12) != order[0]) continue;
            std::vector<int> v = {base};
            int p = base;
            for (size_t k = 1; k < order.size(); ++k) {
                int step = py::mod(order[k] - p, 12);
                p += step ? step : 12;
                v.push_back(p);
            }
            if (v.back() > hi) continue;
            double cost = have_prev ? static_cast<double>(lead_cost(v, *prev)) : centre_cost(v, lo, hi);
            if (!found || cost < best_cost) {
                best = v;
                best_cost = cost;
                found = true;
            }
        }
    }
    if (found && !best.empty()) return best;
    std::vector<int> out;
    for (int pc : pcs) out.push_back(lo + py::mod(pc - lo, 12));
    return out;
}

std::optional<std::string> Composer::voicing_style(const std::string& role) const {
    if (!pal) return std::nullopt;
    std::string comp = "close", pad = "spread";
    if (const JsonValue* v = od_get(table("Composer.VOICING"), group)) {
        comp = (*v)[0].as_string();
        pad = (*v)[1].as_string();
    }
    if (role == "pad") return pad;
    auto it = picks.find("comp");
    if (it != picks.end() && it->second && it->second->program >= 24 && it->second->program <= 31)
        return (group == "jazz" || group == "funk" || group == "soul" || group == "rnb" || group == "lofi")
                   ? std::string("upper") : std::string("guitar");
    return comp;
}

std::vector<std::pair<std::string, int>> Composer::chord_colours(const Chord& c) const {
    int r = c.tones[0];
    int third = py::mod(c.tones[1] - r, 12), fifth = py::mod(c.tones[2] - r, 12);
    const auto& sc = c.cscale;
    int idx = py::mod(c.degree, 7);
    for (int i = 0; i < 7; ++i)
        if (py::mod(sc[static_cast<size_t>(i)], 12) == py::mod(r, 12)) {
            idx = i;
            break;
        }
    auto at = [&](int k) { return sc[static_cast<size_t>((idx + k) % 7)]; };
    std::vector<std::pair<std::string, int>> out = {{"3", third}, {"5", fifth}};
    int sev = py::mod(at(6) - r, 12);
    std::optional<int> seven;
    if (c.tones.size() >= 4) seven = py::mod(c.tones[3] - r, 12);
    else if (!(third == 3 && sev == 11) && (fifth == 6 || fifth == 7)) seven = sev;
    if (seven) out.emplace_back("7", *seven);
    if (py::mod(at(1) - r, 12) == 2 && fifth == 7) out.emplace_back("9", 2);
    if (third == 3 && fifth == 7 && py::mod(at(3) - r, 12) == 5) out.emplace_back("11", 5);
    if (third == 4 && seven && *seven == 10 && py::mod(at(5) - r, 12) == 9) out.emplace_back("13", 9);
    if (!c.spec) {
        std::set<int> modeset(c.pcs.begin(), c.pcs.end());
        for (int x : scale) modeset.insert(py::mod(tonic + x, 12));
        std::vector<std::pair<std::string, int>> kept;
        for (auto& kv : out)
            if (kv.first == "3" || kv.first == "5" || modeset.count(py::mod(tonic + r + kv.second, 12))) kept.push_back(kv);
        out = std::move(kept);
    }
    return out;
}

std::vector<int> Composer::styled_voicing(const Chord& c, const std::string& style, int lo, int hi,
                                          const std::vector<int>* prev, int energy) const {
    auto list = chord_colours(c);
    auto col = [&](const std::string& k) -> std::optional<int> {
        for (auto& kv : list)
            if (kv.first == k) return kv.second;
        return std::nullopt;
    };
    auto colv = [&](const std::string& k, int def) { auto v = col(k); return v ? *v : def; };
    const int c3 = *col("3"), c5 = *col("5");
    const int root_pc = py::mod(tonic + c.tones[0], 12);
    const bool has7 = col("7").has_value();
    const bool have_prev = prev && !prev->empty();
    const int plain_voices = sevenths ? 4 : 3;
    std::vector<std::vector<int>> forms;
    if (style == "rootless" && has7) {
        int fifth = colv("13", c5);
        int nine = col("9") ? *col("9") : colv("11", c5 + 12);
        int c7 = *col("7");
        forms = {{c3, fifth, c7, nine}, {c7, nine, c3 + 12, fifth + 12}};
    } else if (style == "shell") {
        forms.push_back(has7 ? std::vector<int>{0, c3 + 12, colv("7", 12) + 12} : std::vector<int>{0, c5, c3 + 12});
        forms.push_back({0, colv("7", 7), c3 + 12});
    } else if (style == "extended") {
        std::vector<int> top = {c3, c5, colv("7", 12), colv("9", c5 + 12)};
        if (col("11") && energy >= 4) top[1] = *col("11");
        std::vector<int> close = top;
        std::sort(close.begin(), close.end());
        std::vector<int> drop2 = {close[2] - 12, close[0], close[1], close[3]};
        std::sort(drop2.begin(), drop2.end());
        forms = {close, drop2};
    } else if (style == "upper") {
        forms = {{c3, colv("7", c5), colv("9", 12) + 12}, {colv("7", c5), c3 + 12, colv("13", c5) + 12}};
    } else if (style == "guitar") {
        auto sev = col("7");
        std::vector<int> e_shape = sev ? std::vector<int>{0, 7, *sev, c3 + 12, 19, 24} : std::vector<int>{0, 7, 12, c3 + 12, 19, 24};
        std::vector<int> a_shape = sev ? std::vector<int>{0, 7, *sev, c3 + 12, 19} : std::vector<int>{0, 7, 12, c3 + 12, 19};
        std::vector<std::vector<int>> cands;
        for (auto [shape, low] : {std::make_pair(e_shape, 40), std::make_pair(a_shape, 45)}) {
            int base = low + py::mod(root_pc - low, 12);
            std::vector<int> v;
            for (int x : shape) v.push_back(base + x);
            if (energy <= 3 && v.size() > 4) v.erase(v.begin());
            cands.push_back(v);
        }
        auto key = [&](const std::vector<int>& v) -> double {
            return have_prev ? static_cast<double>(lead_cost(v, *prev))
                             : std::fabs(static_cast<double>(*std::min_element(v.begin(), v.end()) - 47));
        };
        return key(cands[1]) < key(cands[0]) ? cands[1] : cands[0];
    } else if (style == "drop2" || style == "drop3") {
        std::set<int> cs = {0, c3, c5, py::mod(colv("7", 12), 12)};
        if (cs.size() < 4) cs.insert(colv("9", 2));
        std::vector<int> close(cs.begin(), cs.end());
        for (size_t k = 0; k < close.size(); ++k) {
            std::vector<int> inv(close.begin() + static_cast<long>(k), close.end());
            for (size_t j = 0; j < k; ++j) inv.push_back(close[j] + 12);
            std::sort(inv.begin(), inv.end());
            size_t d = style == "drop2" ? 2 : 3;
            if (inv.size() >= d) inv[inv.size() - d] -= 12;
            std::sort(inv.begin(), inv.end());
            forms.push_back(inv);
        }
    } else if (style == "upper_structure") {
        int r = c.tones[0];
        std::set<int> rs;
        for (int x : c.cscale) rs.insert(py::mod(x - r, 12));
        std::vector<int> rel(rs.begin(), rs.end());
        int nine = rel.size() > 1 ? rel[1] : 2, eleven = rel.size() > 3 ? rel[3] : 5, thirteen = rel.size() > 5 ? rel[5] : 9;
        if (c3 == 4 && eleven == 5) eleven = 6;
        forms = {{c3, colv("7", c5), nine + 12, eleven + 12, thirteen + 12},
                 {colv("7", c5) - 12, c3, nine + 12, eleven + 12, thirteen + 12}};
    } else if (style == "so_what") {
        if (c3 == 3) forms = {{2, 7, 12, 17, 21}};
        else forms = {{c3, c3 + 5, c3 + 10, c3 + 15}};
    } else if (style == "spread") {
        forms = {{c5, c3 + 12, 24, c5 + 12}};
        lo = std::min(lo, 48);
        hi = std::max(hi, 81);
    } else if (style == "add9") {
        forms = {{c5, c3 + 12, col("9") ? *col("9") + 24 : 24}};
        lo = std::min(lo, 48);
        hi = std::max(hi, 81);
    } else if (style == "spread9") {
        std::vector<int> f = {c5, c3 + 12, colv("7", 12) + 12};
        if (col("9")) f.push_back(*col("9") + 24);
        forms = {f};
        lo = std::min(lo, 48);
        hi = std::max(hi, 81);
    } else {
        return voicing(c, lo, hi, prev, plain_voices);
    }
    std::vector<int> best;
    double cost = 0;
    bool found = false;
    for (const auto& form : forms) {
        for (int octave = 2; octave < 8; ++octave) {
            int base = 12 * octave + root_pc;
            std::vector<int> v;
            for (int x : form) v.push_back(base + x);
            std::sort(v.begin(), v.end());
            if (v.front() < lo || v.back() > hi + 7) continue;
            double k = (have_prev && prev->size() == v.size()) ? static_cast<double>(lead_cost(v, *prev))
                                                                : centre_cost(v, lo, hi);
            if (!found || k < cost) {
                best = v;
                cost = k;
                found = true;
            }
        }
    }
    return found ? best : voicing(c, lo, hi, prev, plain_voices);
}

}  // namespace pmg::compose
