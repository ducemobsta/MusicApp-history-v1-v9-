// The composer's colours and the brief's structure words (port of composer.py: lead_gaps, compose_colours and its
// parts -- brass, layered guitars, glockenspiel, reggae skank, harmonies, dragging bass, warbling sub, hypnotic
// bells, guitar duel, chopped strings, string riffs, horns, layered pads, soul chops, marching snare, trap hats,
// room ambience -- section_leads, apply_structure).
#include <algorithm>
#include <cmath>
#include <map>
#include <set>
#include <string>
#include <tuple>

#include "pmg/compose/composer.h"
#include "pmg/pymath.h"
#include "composer_lines.h"

namespace pmg::compose {

namespace {
using Line = std::vector<MNote>;

bool minorish(const std::string& m) {
    return m == "minor" || m == "dorian" || m == "harmonic_minor" || m == "phrygian" || m == "phrygian_dominant";
}

long long floor_ll(double x) { return static_cast<long long>(std::floor(x)); }
long long ceil_ll(double x) { return static_cast<long long>(std::ceil(x)); }

std::vector<int> motif_degrees(const std::vector<MNote>& M, size_t n) {
    std::vector<int> out;
    for (const auto& x : M)
        if (x.g && out.size() < n) out.push_back(*x.g);
    return out;
}

Line riff_line(const std::vector<std::tuple<double, double, int>>& r) {
    Line out;
    for (auto [t, d, g] : r) out.push_back({t, d, g});
    return out;
}

int drum(const char* v) { return od_get(table("DRUM_NOTE"), std::string(v))->as_int(); }
}  // namespace

std::vector<std::pair<double, double>> Composer::lead_gaps(double min_len) const {
    std::vector<Note> notes;
    auto it = parts.find("lead");
    if (it != parts.end()) notes = it->second.notes;
    std::sort(notes.begin(), notes.end());
    std::vector<std::pair<double, double>> gaps;
    double t = 0.0;
    for (const auto& n : notes) {
        if (n.beat - t >= min_len) gaps.emplace_back(t, n.beat);
        if (n.dur >= 2.0) gaps.emplace_back(n.beat + 0.75, n.beat + n.dur);
        t = std::max(t, n.beat + n.dur);
    }
    if (end_beat - t >= min_len) gaps.emplace_back(t, end_beat);
    std::sort(gaps.begin(), gaps.end());
    std::vector<std::pair<double, double>> out;
    for (auto [a, z] : gaps) {
        while (z - a >= min_len) {
            out.emplace_back(a, std::min(z, a + 8.0));
            a += 8.0;
        }
    }
    return out;
}

void Composer::compose_colours() {
    const std::pair<const char*, void (Composer::*)()> order[] = {
        {"dragging_bass", &Composer::drag_bass}, {"warble_sub", &Composer::compose_warble_sub},
        {"guitar_duel", &Composer::compose_duel}, {"muted_brass", &Composer::compose_brass},
        {"layered_guitars", &Composer::compose_guitars}, {"city_ambience", nullptr}, {"rain", nullptr},
        {"glockenspiel", &Composer::compose_glock}, {"reggae_skank", &Composer::compose_skank},
        {"harmonies", &Composer::compose_harmony}, {"hypnotic_bells", &Composer::compose_bells},
        {"chopped_strings", &Composer::compose_string_chops}, {"string_riffs", &Composer::compose_string_riff},
        {"horn_section", &Composer::compose_horns}, {"layered_pads", &Composer::compose_pad2},
        {"soul_chops", &Composer::compose_chops}, {"marching_snare", &Composer::compose_march},
        {"trap_hats", &Composer::compose_trap_hats}};
    for (const auto& [colour, fn] : order) {
        if (!has_colour(colour)) continue;
        std::string c = colour;
        if (c == "city_ambience") compose_room("ambience", 57, 52);
        else if (c == "rain") compose_room("rain", 60, 56);
        else (this->*fn)();
    }
}

void Composer::compose_brass() {
    if (!colour_part("brass", "brass")) return;
    std::vector<int> all = motif_degrees(motif_notes, 1u << 30);
    std::vector<int> tail(all.size() > 3 ? all.end() - 3 : all.begin(), all.end());
    if (tail.empty()) tail = {4, 2, 0};
    static const std::vector<std::vector<double>> cells = {{0.5, 0.5, 1.5}, {0.25, 0.25, 0.5, 1.5}, {0.75, 0.25, 1.5}, {0.5, 1.0, 1.0}};
    auto r = studio::salted_rng(seed, "brass");
    long long last_bar = -99;
    int k = 0;
    for (auto [a, z] : lead_gaps(1.25)) {
        double start = std::ceil((a + 0.5) * 2) / 2.0;
        double room = std::min(z - 0.25, start + 3.0) - start;
        const Section& s = section_at(start);
        int e = energy_at(start);
        long long bar = floor_ll(start / 4);
        if (room < 1.0 || !colour_on("muted_brass", s, e) || bar - last_bar < (e >= 3 ? 2 : 4) ||
            battle.count(s.start))
            continue;
        const auto& cell = cells[static_cast<size_t>(r.randrange(static_cast<long long>(cells.size())))];
        std::vector<int> degs;
        for (size_t i = 0; i < cell.size(); ++i) degs.push_back(tail[i % tail.size()]);
        if (k % 2) degs[0] += 2;
        Line line;
        double t = 0.0;
        for (size_t i = 0; i < cell.size(); ++i) {
            if (t >= room - 0.2) break;
            line.push_back({t, std::min(cell[i], room - t), degs[i]});
            t += cell[i];
        }
        std::optional<int> none;
        auto notes = realize(line, start, 58, 79, 60 + tonic, none);
        for (size_t i = 0; i < notes.size(); ++i)
            add("brass", notes[i].b, notes[i].d * 0.9, notes[i].p, 72 + 4 * e + (i == 0 ? 6 : 0));
        last_bar = bar;
        ++k;
    }
}

void Composer::compose_guitars() {
    if (!colour_part("gtr_l", "gtr_l") || !colour_part("gtr_r", "gtr_r")) return;
    std::vector<int> prev_l, prev_r;
    bool have = false;
    static const int order_l[8] = {0, 1, 2, 1, 0, 2, 1, 2}, order_r[8] = {2, 1, 0, 1, 2, 0, 1, 0};
    for (const auto& c : chords) {
        const Section& s = section_at(c.start);
        int e = energy_at(c.start);
        if (!colour_on("layered_guitars", s, e)) {
            have = false;
            continue;
        }
        auto vl = voicing(c, 50, 68, have ? &prev_l : nullptr, 3);
        auto vr = voicing(c, 59, 79, have ? &prev_r : nullptr, 3);
        prev_l = vl;
        prev_r = vr;
        have = true;
        double b = c.start;
        int i = 0;
        while (b < c.end - 1e-6) {
            int acc = std::fabs(py::mod(b, 1.0)) < 1e-6 ? 8 : 0;
            add("gtr_l", b, 1.0, vl[static_cast<size_t>(order_l[i % 8]) % vl.size()], 58 + 4 * e + acc);
            if (b + 0.25 < c.end) add("gtr_r", b + 0.25, 1.0, vr[static_cast<size_t>(order_r[i % 8]) % vr.size()], 54 + 4 * e + acc);
            b += 0.5;
            ++i;
        }
    }
}

void Composer::compose_glock() {
    if (!colour_part("glock", "glock")) return;
    std::vector<int> degs = motif_degrees(motif_notes, 4);
    while (degs.size() < 4) degs.push_back(degs.empty() ? 4 : degs.back() + 2);
    int g0 = degs[0], g1 = degs[1], g2 = degs[2], g3 = degs[3];
    Line riff = riff_line({{0, .5, g0}, {.5, .5, g1}, {1, .5, g2}, {1.5, .5, g1}, {2, 1, g3}, {3, .5, g2}, {3.5, .5, g1},
                           {4, .5, g3}, {4.5, .5, g2}, {5, .5, g1}, {5.5, .5, g2}, {6, 2, g0}});
    int lo = 72 + tonic;
    for (const auto& s : sections) {
        for (int bb = 0; bb < s.bars - 1; bb += 2) {
            double b0 = (s.start + bb) * 4.0;
            int e = energy_at(b0);
            if (!colour_on("glockenspiel", s, e)) continue;
            std::optional<int> none;
            for (const auto& n : realize(riff, b0, 72, 98, lo, none))
                add("glock", n.b, n.d, n.p, 58 + 5 * e + (std::fabs(py::mod(n.b, 2.0)) < 1e-6 ? 8 : 0));
        }
    }
}

void Composer::compose_skank() {
    if (!colour_part("skank", "skank")) return;
    std::vector<int> prev;
    bool have = false;
    for (const auto& c : chords) {
        const Section& s = section_at(c.start);
        int e = energy_at(c.start);
        if (!colour_on("reggae_skank", s, e)) {
            have = false;
            continue;
        }
        auto v = voicing(c, 60, 77, have ? &prev : nullptr, 3);
        prev = v;
        have = true;
        std::vector<double> hits = bpm < 100 ? std::vector<double>{0.5, 1.5, 2.5, 3.5} : std::vector<double>{1.0, 3.0};
        for (long long bar0 = floor_ll(c.start / 4); bar0 < ceil_ll(c.end / 4 - 1e-9); ++bar0)
            for (double h : hits) {
                double b = bar0 * 4 + h;
                if (c.start - 1e-6 <= b && b < c.end - 1e-6)
                    for (int p : v) add("skank", b, 0.14, p, 64 + 4 * e + ((h == 1.5 || h == 3.5 || h == 1.0 || h == 3.0) ? 8 : 0));
            }
    }
}

void Composer::compose_harmony() {
    if (!parts.count("lead")) return;
    std::vector<Note> lead_notes = parts.at("lead").notes;
    std::sort(lead_notes.begin(), lead_notes.end());
    bool made = false;
    for (const auto& n : lead_notes) {
        const Section& s = section_at(n.beat);
        int e = energy_at(n.beat);
        if (!colour_on("harmonies", s, e)) continue;
        const Chord& ch = chord_at(n.beat);
        std::set<int> sc;
        for (int x : ch.cscale) sc.insert(py::mod(tonic + x, 12));
        std::optional<int> q;
        for (int k : {3, 4, 8, 9, 5})
            if (ch.pcs.count(py::mod(n.pitch - k, 12))) {
                q = n.pitch - k;
                break;
            }
        if (!q || *q == 0) {
            q.reset();
            for (int k : {3, 4, 8, 9, 5})
                if (sc.count(py::mod(n.pitch - k, 12))) {
                    q = n.pitch - k;
                    break;
                }
        }
        if (!q) continue;
        if (!made) {
            if (!has_room("harmony")) return;
            const Part& lead = parts.at("lead");
            part("harmony", lead.program, std::nullopt, lead.bank);
            if (bend.count("lead")) bend["harmony"] = bend["lead"];
            made = true;
        }
        add("harmony", n.beat, n.dur, *q, n.vel - 10);
    }
}

void Composer::drag_bass() {
    auto it = parts.find("bass");
    if (it == parts.end() || it->second.notes.empty()) return;
    Part& pt = it->second;
    auto r = studio::salted_rng(seed, "drag-bass");
    std::vector<Note> notes = pt.notes;
    std::sort(notes.begin(), notes.end());
    std::vector<Note> out;
    for (size_t i = 0; i < notes.size(); ++i) {
        const Note& n = notes[i];
        double nxt = i + 1 < notes.size() ? notes[i + 1].beat : end_beat;
        double room = nxt - n.beat;
        double d2 = room > n.dur ? std::max(n.dur, std::min(room - 0.06, n.dur + 2.0)) : n.dur;
        out.push_back({n.beat, d2, n.pitch, std::min(127, n.vel + 4)});
    }
    std::set<int> sc;
    for (int x : scale) sc.insert(py::mod(tonic + x, 12));
    int floor_ = bass_floor();
    std::set<double> starts;
    for (const auto& n : out) starts.insert(py::round(n.beat, 3));
    for (size_t ci = 1; ci < chords.size(); ++ci) {
        const Chord& c = chords[ci];
        int e = energy_at(c.start);
        if (e < 2 || r.random() > 0.55 || mark(section_at(c.start), "stripped")) continue;
        std::optional<int> target;
        for (const auto& n : out)
            if (std::fabs(n.beat - c.start) < 1e-6) {
                target = n.pitch;
                break;
            }
        double pre = c.start - 0.25;
        bool near = false;
        for (double x : starts)
            if (std::fabs(x - pre) < 0.2) near = true;
        if (!target || near) continue;
        int step = sc.count(py::mod(*target - 2, 12)) ? 2 : 1;
        int pp = *target - step >= floor_ - 2 ? *target - step : *target + step;
        out.push_back({pre, 0.24, pp, 60 + 5 * e});
        starts.insert(py::round(pre, 3));
    }
    std::sort(out.begin(), out.end());
    std::vector<Note> trimmed;
    for (size_t i = 0; i < out.size(); ++i) {
        double nxt = i + 1 < out.size() ? out[i + 1].beat : end_beat;
        trimmed.push_back({out[i].beat, std::max(0.12, std::min(out[i].dur, nxt - out[i].beat - 0.02)), out[i].pitch, out[i].vel});
    }
    pt.notes = trimmed;
    std::string st = bend.count("bass") ? bend["bass"] : "";
    std::string nb;
    if (!st.empty() && st.rfind("808", 0) == 0 && st.find("drag") == std::string::npos) nb = st + "|drag";
    else nb = st.empty() ? "drag" : st;
    if (!(nb.rfind("808", 0) == 0 || nb.rfind("drag", 0) == 0 || nb.rfind("sub", 0) == 0)) nb = "drag";
    bend["bass"] = nb;
    drag["bass"] = std::max(drag.count("bass") ? drag["bass"] : 0.0, 0.045);
}

void Composer::compose_warble_sub() {
    const std::string warble = "warble=deep";
    if (trap_bass() && parts.count("bass")) {
        std::string st = bend.count("bass") && !bend["bass"].empty() ? bend["bass"] : "808";
        std::vector<std::string> opts;
        if (st.rfind("808", 0) == 0) {
            size_t pos = 0;
            std::vector<std::string> pieces;
            while (true) {
                size_t bar = st.find('|', pos);
                pieces.push_back(st.substr(pos, bar == std::string::npos ? std::string::npos : bar - pos));
                if (bar == std::string::npos) break;
                pos = bar + 1;
            }
            for (size_t i = 1; i < pieces.size(); ++i)
                if (pieces[i].rfind("warble=", 0) != 0 && pieces[i] != "drag") opts.push_back(pieces[i]);
        }
        std::string nb = "808";
        for (auto& o : opts) nb += "|" + o;
        nb += "|" + warble + "|drag";
        bend["bass"] = nb;
        drag["bass"] = std::max(drag.count("bass") ? drag["bass"] : 0.0, 0.035);
        tremolo["bass"] = {1.4, 0.12};
        return;
    }
    if (!parts.count("sub")) {
        if (!has_room("sub")) return;
        part("sub", table("Composer.SUB_PROGRAM").as_int());
    }
    auto r = studio::salted_rng(seed, "warble-sub");
    parts.at("sub").notes.clear();
    for (const auto& c : chords) {
        int e = energy_at(c.start);
        if (e < 2 || mark(section_at(c.start), "stripped")) continue;
        int root = 24 + py::mod(tonic + c.root - 24, 12);
        double span = c.end - c.start;
        if (span >= 4.0 - 1e-6) {
            std::optional<int> third;
            if (c.tones.size() > 1) third = py::mod(tonic + c.tones[1], 12);
            std::vector<int> moves;
            for (int x : {root + 7, root - 5, root + 12, root + 10, root - 2})
                if (x >= 24 && x <= 40) moves.push_back(x);
            if (third && e >= 4) moves.push_back(24 + py::mod(*third - 24, 12));
            int move = moves.empty() ? root : moves[static_cast<size_t>(r.randbelow(static_cast<long long>(moves.size())))];
            double half = c.start + span / 2.0;
            add("sub", c.start, half - c.start - 0.02, root, 86 + 4 * e);
            add("sub", half, c.end - half - 0.04, move, 82 + 4 * e);
        } else {
            add("sub", c.start, span - 0.04, root, 86 + 4 * e);
        }
    }
    bend["sub"] = "sub|" + warble + "|drag";
    drag["sub"] = 0.04;
    tremolo["sub"] = {1.1, 0.16};
}

void Composer::compose_bells() {
    if (!colour_part("bells", "bells")) return;
    auto r = studio::salted_rng(seed, "bells");
    std::vector<int> cycles = bpm < 100 ? std::vector<int>{3, 5, 5, 6} : std::vector<int>{3, 5};
    int cycle = cycles[static_cast<size_t>(r.randbelow(static_cast<long long>(cycles.size())))];
    static const std::map<int, std::vector<std::vector<int>>> SHAPES = {
        {3, {{0, 2, 1}, {0, 1, 2}, {2, 1, 0}}},
        {5, {{0, 2, 1, 3, 2}, {0, 1, 2, 1, 3}, {2, 0, 1, 3, 1}, {0, 2, 3, 1, 2}}},
        {6, {{0, 2, 1, 3, 2, 1}, {0, 1, 2, 3, 2, 1}}}};
    const auto& opts = SHAPES.at(cycle);
    const auto& fig = opts[static_cast<size_t>(r.randbelow(static_cast<long long>(opts.size())))];
    const int lo = 72, hi = 96;
    long long k = 0;
    double b = 0.0;
    std::vector<std::pair<double, int>> made;
    while (b < end_beat - 1e-6) {
        const Section& s = section_at(b);
        int e = energy_at(b);
        bool on = e >= 2 || s.name == "intro" || s.name == "outro" || mark(s, "stripped");
        if (on && !(e <= 2 && (k / cycle) % 2 == 1)) {
            const Chord& c = chord_at(b);
            std::vector<int> pcs;
            for (size_t i = 0; i < std::min<size_t>(3, c.tones.size()); ++i) pcs.push_back(py::mod(tonic + c.tones[i], 12));
            int idx = fig[static_cast<size_t>(k % cycle)];
            int pc = idx < 3 ? pcs[static_cast<size_t>(idx) % pcs.size()] : pcs[0];
            int pitch = 79 + py::mod(pc - 79, 12) + (idx == 3 ? 12 : 0);
            while (pitch > hi) pitch -= 12;
            while (pitch < lo) pitch += 12;
            int vel = 66 + 4 * e + (k % cycle == 0 ? 14 : 0);
            add("bells", b, 0.9, pitch, vel);
            made.emplace_back(b, pitch);
            double echo = b + 0.75;
            bool dup = false;
            for (auto& [x, q] : made)
                if (std::fabs(x - echo) < 1e-6 && q == pitch) dup = true;
            if (echo < end_beat - 1e-6 && !dup) add("bells", echo, 0.45, pitch, static_cast<int>(vel * 0.42));
        }
        ++k;
        b += 0.5;
    }
}

std::vector<int> Composer::section_battles() const {
    std::vector<int> out;
    for (size_t i = 0; i < sections.size(); ++i) {
        const Section& s = sections[i];
        if (mark(s, "instrumental") && mark(s, "lead") && !mark(s, "solo")) continue;
        if (s.energy >= 4 || ((s.name == "bridge" || s.name == "drop") && s.energy >= 3) || mark(s, "solo"))
            out.push_back(static_cast<int>(i));
    }
    return out;
}

std::vector<std::tuple<double, double, int>> Composer::wail(int bar, int k, const std::string& who, PyRandom& r, int lift) const {
    static const int MINOR_P[6] = {0, 3, 5, 6, 7, 10}, MAJOR_P[6] = {0, 2, 3, 4, 7, 9};
    const int* pent = minorish(mode) ? MINOR_P : MAJOR_P;
    const auto& wails = table("Composer.WAILS").as_array();
    long long pick = py::mod(static_cast<long long>(k + (who == "duel_r" ? 1 : 0)) + r.randrange(3),
                             static_cast<long long>(wails.size()));
    const auto& tpl = wails[static_cast<size_t>(pick)].as_array();
    int base = 64 + py::mod(tonic - 64, 12);
    int anchor_step = std::min(7, static_cast<int>(py::floordiv(k, 2)) + lift);
    double b0 = bar * 4.0;
    std::vector<std::tuple<double, double, int>> out;
    for (const auto& x : tpl) {
        double t = x[0].as_number(), d = x[1].as_number();
        int g = x[2].as_int() + (who == "duel_r" ? 1 : 0);
        int step = g + anchor_step;
        int octv = static_cast<int>(py::floordiv(step, 6)), idx = py::mod(step, 6);
        int p = base + 12 * octv + pent[idx];
        if (d >= 1.5) {
            const auto& pcs = chord_at(b0 + t).pcs;
            for (int off : {0, -1, 1, -2, 2})
                if (pcs.count(py::mod(p + off, 12))) {
                    p += off;
                    break;
                }
        }
        while (p > 88) p -= 12;
        while (p < 57) p += 12;
        out.emplace_back(b0 + t, d, p);
    }
    return out;
}

void Composer::compose_duel() {
    if (!colour_part("duel_l", "duel_l") || !colour_part("duel_r", "duel_r")) return;
    auto r = studio::salted_rng(seed, "duel");
    std::vector<int> battles = section_battles();
    if (sings) {
        std::vector<int> kept;
        for (int i : battles) {
            const Section& s = sections[static_cast<size_t>(i)];
            if (mark(s, "instrumental") || mark(s, "solo") || s.name == "drop" || s.name == "breakdown" ||
                s.name == "intro" || s.name == "outro")
                kept.push_back(i);
        }
        battles = kept;
    }
    battle.clear();
    for (int i : battles) battle.insert(sections[static_cast<size_t>(i)].start);
    Part* lead = parts.count("lead") ? &parts.at("lead") : nullptr;
    for (size_t bi = 0; bi < battles.size(); ++bi) {
        const Section& s = sections[static_cast<size_t>(battles[bi])];
        double a0 = s.start * 4.0, a1 = (s.start + s.bars) * 4.0;
        if (lead) {
            std::vector<Note> keep;
            for (const auto& n : lead->notes)
                if (!(a0 - 1e-6 <= n.beat && n.beat < a1 - 1e-6)) keep.push_back(n);
            lead->notes = keep;
        }
        bool last = bi + 1 == battles.size();
        for (int k = 0; k < s.bars; ++k) {
            int bar = s.start + k;
            std::string who = k % 2 == 0 ? "duel_l" : "duel_r";
            int e = s.energy;
            for (auto [b, d, p] : wail(bar, k, who, r)) add(who, b, d * 0.96, p, 84 + 5 * e + (d >= 1.5 ? 8 : 0));
            if (last && k >= s.bars - 2) {
                std::string other = who == "duel_l" ? "duel_r" : "duel_l";
                for (auto [b, d, p] : wail(bar, k, who, r)) {
                    const auto& pcs = chord_at(b).pcs;
                    int q = p - 3;
                    for (int x : {p - 3, p - 4, p - 5})
                        if (pcs.count(py::mod(x, 12))) {
                            q = x;
                            break;
                        }
                    add(other, b, d * 0.96, q, 78 + 4 * e);
                }
            }
        }
    }
    long long last_bar = -99;
    int turn = 0;
    int space = sings ? 1 : 2;
    for (auto [a, z] : lead_gaps(sings ? 1.0 : 1.5)) {
        const Section& s = section_at(a);
        if (battle.count(s.start) || s.energy < 2 || mark(s, "stripped")) continue;
        long long bar = ceil_ll(a / 4.0 - 1e-9);
        if (bar * 4.0 + (sings ? 1.5 : 2.0) > z || bar - last_bar < space || bar >= total_bars) continue;
        std::string who = turn % 2 == 0 ? "duel_l" : "duel_r";
        for (auto [b, d, p] : wail(static_cast<int>(bar), 0, who, r))
            if (b + d <= z + 0.5) add(who, b, d * 0.96, p, 72 + 5 * s.energy);
        last_bar = bar;
        ++turn;
    }
    bend["duel_l"] = bend["duel_r"] = "slide";
}

void Composer::compose_string_chops() {
    if (!colour_part("strings_chop", "strings_chop")) return;
    auto r = studio::salted_rng(seed, "string-chops");
    static const char* const PATS[4] = {"x..x..x...x.x...", "x.x..x..x.x..x..", "x..x.x..x..x.x..", "x..x..x.x..x.x.x"};
    std::string pat = PATS[r.randbelow(4)];
    std::vector<int> prev;
    bool have = false;
    for (const auto& c : chords) {
        const Section& s = section_at(c.start);
        int e = energy_at(c.start);
        if (e < 2 || mark(s, "stripped")) {
            have = false;
            continue;
        }
        auto v = voicing(c, 55, 76, have ? &prev : nullptr, 4);
        prev = v;
        have = true;
        for (long long bar0 = floor_ll(c.start / 4); bar0 < ceil_ll(c.end / 4 - 1e-9); ++bar0)
            for (size_t st = 0; st < pat.size(); ++st) {
                double b = bar0 * 4 + st / 4.0;
                if (pat[st] == 'x' && c.start - 1e-6 <= b && b < c.end - 1e-6)
                    for (int p : v) add("strings_chop", b, 0.2, p, 66 + 5 * e + (st % 4 == 0 ? 10 : 0));
            }
    }
}

void Composer::compose_string_riff() {
    std::string riff_inst;
    const JsonValue& st = sheet.has("structure") ? sheet["structure"] : JsonValue();
    if (st.is_object() && st.has("final_riff") && st["final_riff"].is_string()) riff_inst = st["final_riff"].as_string();
    const std::string key = "strings_riff";
    if (!colour_part(key, key)) return;
    if (!riff_inst.empty())
        if (const JsonValue* lp = od_get(table("LEADS"), riff_inst)) parts.at(key).program = lp->as_int();
    std::vector<int> degs = motif_degrees(motif_notes, 4);
    if (degs.empty()) degs = {0, 2, 4, 2};
    while (degs.size() < 4) degs.push_back(degs.back() + 1);
    int g0 = degs[0], g1 = degs[1], g2 = degs[2], g3 = degs[3];
    Line riff = riff_line({{0, .5, g0}, {.5, .5, g2}, {1, .5, g1}, {1.5, .5, g2}, {2, .5, g3}, {2.5, .5, g2}, {3, .5, g1}, {3.5, .5, g2}});
    std::set<size_t> finals;
    for (size_t i = 0; i < sections.size(); ++i)
        if (mark(sections[i], "final")) finals.insert(i);
    if (finals.empty())
        for (size_t i = sections.size(); i-- > 0;)
            if (sections[i].name == "chorus" || sections[i].name == "drop") {
                finals.insert(i);
                break;
            }
    for (size_t i = 0; i < sections.size(); ++i) {
        const Section& s = sections[i];
        if (!riff_inst.empty() && !finals.count(i)) continue;
        if (riff_inst.empty() && s.energy < 4) continue;
        for (int bb = 0; bb < s.bars; ++bb) {
            double b0 = (s.start + bb) * 4.0;
            std::optional<int> none;
            for (const auto& n : realize(riff, b0, 62, 86, 72 + py::mod(tonic, 12), none))
                add(key, n.b, n.d * 0.85, n.p, 74 + 4 * s.energy + (std::fabs(py::mod(n.b, 1.0)) < 1e-6 ? 8 : 0));
        }
    }
}

void Composer::compose_horns() {
    if (!colour_part("horns", "horns")) return;
    std::vector<double> hits = bpm < 100 ? std::vector<double>{1.5, 3.0} : std::vector<double>{1.5, 2.75, 3.5};
    std::vector<int> prev;
    bool have = false;
    for (const auto& c : chords) {
        const Section& s = section_at(c.start);
        int e = energy_at(c.start);
        if (e < 3 || mark(s, "stripped")) {
            have = false;
            continue;
        }
        auto v = voicing(c, 58, 79, have ? &prev : nullptr, 3);
        prev = v;
        have = true;
        for (long long bar0 = floor_ll(c.start / 4); bar0 < ceil_ll(c.end / 4 - 1e-9); ++bar0)
            for (double h : hits) {
                double b = bar0 * 4 + h;
                if (c.start - 1e-6 <= b && b < c.end - 1e-6)
                    for (int p : v) add("horns", b, 0.3, p, 76 + 5 * e);
            }
    }
    for (auto [b, ni] : boundaries_up()) {
        const Chord& c = chord_at(b - 2.0);
        for (int p : voicing(c, 58, 79, nullptr, 3)) add("horns", b - 2.0, 1.9, p, 70 + 4 * sections[static_cast<size_t>(ni)].energy);
    }
}

void Composer::compose_pad2() {
    if (!colour_part("pad2", "pad2")) return;
    std::set<int> sc;
    for (int x : scale) sc.insert(py::mod(tonic + x, 12));
    std::vector<int> prev;
    bool have = false;
    for (const auto& c : chords) {
        int e = energy_at(c.start);
        if (e < 2) {
            have = false;
            continue;
        }
        auto v = voicing(c, 64, 84, have ? &prev : nullptr, 3);
        prev = v;
        have = true;
        int ninth = py::mod(tonic + c.root + 2, 12);
        int top = *std::max_element(v.begin(), v.end());
        if (sc.count(ninth)) {
            int q = top + py::mod(ninth - top, 12);
            if (q <= 88) v.push_back(q);
        }
        for (int p : v) add("pad2", c.start, c.end - c.start - 0.05, p, 54 + 5 * e);
    }
}

void Composer::compose_chops() {
    if (!colour_part("chops", "chops")) return;
    auto r = studio::salted_rng(seed, "soul-chops");
    std::vector<int> degs = motif_degrees(motif_notes, 3);
    if (degs.empty()) degs = {4, 2, 0};
    using Cell = std::vector<std::tuple<double, double, int>>;
    static const std::vector<Cell> cells = {
        {{0.0, 0.25, 0}, {0.25, 0.25, 0}, {0.75, 0.5, 1}, {1.5, 0.25, 2}, {1.75, 0.25, 2}, {2.0, 1.75, 1}},
        {{0.0, 0.5, 0}, {0.75, 0.25, 0}, {1.0, 0.25, 0}, {1.5, 1.0, 2}, {3.0, 0.5, 1}},
        {{0.5, 0.25, 1}, {0.75, 0.25, 1}, {1.0, 1.0, 0}, {2.5, 0.25, 2}, {2.75, 0.25, 2}, {3.0, 0.75, 1}}};
    for (const auto& s : sections) {
        if (s.energy < 2 || mark(s, "stripped")) continue;
        for (int bb = 0; bb < s.bars; bb += 2) {
            const Cell& cell = cells[static_cast<size_t>(r.randrange(static_cast<long long>(cells.size())))];
            double b0 = (s.start + bb) * 4.0;
            Line line;
            for (auto [t, d, i] : cell) line.push_back({t, d, degs[static_cast<size_t>(i) % degs.size()]});
            std::optional<int> none;
            for (const auto& n : realize(line, b0, 60, 79, 64 + py::mod(tonic, 12), none))
                add("chops", n.b, n.d * 0.9, n.p, 70 + 5 * s.energy);
        }
    }
}

void Composer::compose_march() {
    if (!parts.count("drums")) return;
    int sn = drum("snare");
    static const std::map<int, std::string> pats = {{2, "x...x...x.x.x..."}, {3, "x..xx.x.x..xx.x."},
                                                    {4, "x.xxx.xxx.xxx.xx"}, {5, "xxxxx.xxxxxxx.xx"}};
    std::set<double> rolls;
    for (auto& u : boundaries_up()) rolls.insert(u.first);
    for (int bar = 0; bar < total_bars; ++bar) {
        double b0 = bar * 4.0;
        const Section& s = section_at(b0);
        int e = energy_at(b0);
        if (e < 2 || mark(s, "stripped")) continue;
        bool roll = false;
        for (double x : rolls)
            if (std::fabs(b0 + 4.0 - x) < 1e-6) roll = true;
        if (roll) {
            for (int i = 0; i < 16; ++i) add("drums", b0 + 2.0 + i * 0.125, 0.1, sn, 44 + 4 * i);
            continue;
        }
        const std::string& pat = pats.at(std::min(5, e));
        for (size_t st = 0; st < pat.size(); ++st) {
            if (pat[st] != 'x') continue;
            double b = b0 + st / 4.0;
            bool acc = st == 0 || st == 8;
            if (acc) add("drums", b - 0.0625, 0.05, sn, 40 + 3 * e);
            add("drums", b, 0.1, sn, (acc ? 96 : 54) + 4 * e);
        }
        if (e >= 3)
            for (int i = 0; i < 5; ++i) add("drums", b0 + 1.5 + i * 0.0833, 0.06, sn, 48 + 6 * i);
    }
}

void Composer::compose_trap_hats() {
    if (!parts.count("drums") || drum_style == "trap" || drum_plan) return;
    int ch = drum("ch");
    Part& d = parts.at("drums");
    std::set<int> busy;
    for (int bar = 0; bar < total_bars; ++bar)
        if (energy_at(bar * 4.0) >= 3 && !mark(section_at(bar * 4.0), "stripped")) busy.insert(bar);
    std::vector<Note> keep;
    for (const auto& n : d.notes)
        if (!(n.pitch == ch && busy.count(static_cast<int>(floor_ll(n.beat / 4))))) keep.push_back(n);
    d.notes = keep;
    for (int bar : busy) {
        double b0 = bar * 4.0;
        int e = energy_at(b0);
        double step = e >= 4 ? 0.25 : 0.5;
        bool end_roll = bar % 4 == 3;
        double t = 0.0;
        while (t < 4.0 - 1e-6) {
            if (end_roll && t >= 3.0) break;
            add("drums", b0 + t, 0.1, ch, 70 + 4 * e + (std::fabs(py::mod(t, 1.0)) < 1e-6 ? 14 : 0));
            t += step;
        }
        if (end_roll) {
            for (int i = 0; i < 6; ++i) add("drums", b0 + 3.0 + i / 6.0, 0.06, ch, 62 + 6 * i);
            for (int i = 0; i < 4; ++i) add("drums", b0 + 3.5 + i * 0.125, 0.05, ch, 70 + 8 * i);
        }
    }
}

void Composer::compose_room(const std::string& role, int pitch, int vel) {
    if (!colour_part(role, role)) return;
    double b = 0.0;
    int k = 0;
    static const int wob[4] = {0, 2, -1, 1};
    while (b < end_beat - 1e-6) {
        add(role, b, std::min(32.0, end_beat - b), pitch + wob[k % 4], vel);
        b += 16.0;
        ++k;
    }
}

void Composer::section_leads() {
    std::vector<std::pair<std::string, std::string>> made;   // (role, instrument)
    const JsonValue& leads = table("LEADS");
    for (const auto& s : sections) {
        if (!mark(s, "lead") || !s.marks["lead"].is_string()) continue;
        std::string inst = s.marks["lead"].as_string();
        const JsonValue* lp = od_get(leads, inst);
        if (!lp || !parts.count("lead")) continue;
        std::string role;
        for (auto& [r, i] : made)
            if (i == inst) {
                role = r;
                break;
            }
        if (role.empty()) {
            if (made.size() >= 2 || !has_room("solo")) continue;
            role = made.empty() ? "solo" : "solo2";
            part(role, lp->as_int());
            made.emplace_back(role, inst);
            if (inst.find("guitar") != std::string::npos) bend[role] = mark(s, "solo") ? "slide" : "blues";
        }
        int lo = 55, hi = 88;
        if (const JsonValue* lr = od_get(table("LEAD_RANGE"), inst)) {
            lo = (*lr)[0].as_int();
            hi = (*lr)[1].as_int();
        }
        double a0 = s.start * 4.0, a1 = (s.start + s.bars) * 4.0;
        Part& lead = parts.at("lead");
        std::vector<Note> keep, move;
        for (const auto& n : lead.notes) (a0 - 1e-6 <= n.beat && n.beat < a1 - 1e-6 ? move : keep).push_back(n);
        lead.notes = keep;
        for (auto n : move) {
            while (n.pitch > hi) n.pitch -= 12;
            while (n.pitch < lo) n.pitch += 12;
            add(role, n.beat, n.dur, n.pitch, std::min(127, n.vel + (mark(s, "solo") ? 6 : 0)));
        }
    }
}

void Composer::apply_structure() {
    for (const auto& s : sections) {
        if (!mark(s, "stripped")) continue;
        double a0 = s.start * 4.0, a1 = (s.start + s.bars) * 4.0;
        static const std::set<std::string> keep = {"pad", "comp", "bells", "lead", "solo", "solo2", "ambience", "rain"};
        for (auto& [role, pt] : parts) {
            if (keep.count(role)) continue;
            std::vector<Note> kept;
            for (const auto& n : pt.notes)
                if (!(a0 - 1e-6 <= n.beat && n.beat < a1 - 1e-6)) kept.push_back(n);
            pt.notes = kept;
        }
        if (mark(s, "hopeful") && minorish(mode)) {
            int minor3 = py::mod(tonic + 3, 12);
            double last = a1 - 4.0;
            for (const char* role : {"pad", "comp", "lead", "bells"}) {
                auto it = parts.find(role);
                if (it == parts.end()) continue;
                for (auto& n : it->second.notes)
                    if (n.beat >= last - 1e-6 && py::mod(n.pitch, 12) == minor3) n.pitch += 1;
            }
        }
    }
}

}  // namespace pmg::compose
