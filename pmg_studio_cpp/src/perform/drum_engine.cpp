// Programmed drums (port of studio/music/perform/drum_engine.py). Every random draw happens in the same order as
// the original: Python evaluates left to right and short-circuits `and` / `or`, so draws inside conditions and
// argument lists are sequenced explicitly here (C++ does not fix argument evaluation order).
#include "pmg/perform/drum_engine.h"

#include <algorithm>

#include "pmg/pymath.h"
#include <cmath>
#include <stdexcept>

#include "pmg/pyrandom.h"

namespace pmg::perform::drums {

const std::map<std::string, int> GM = {
    {"kick", 36}, {"snare", 38}, {"clap", 39}, {"rim", 37}, {"ch", 42}, {"ph", 44}, {"oh", 46}, {"crash", 49},
    {"ride", 51}, {"tamb", 54}, {"cowbell", 56}, {"bongo_h", 60}, {"bongo_l", 61}, {"conga_h", 62}, {"conga_m", 63},
    {"conga_l", 64}, {"shaker", 70}, {"clave", 75}, {"block_h", 76}, {"block_l", 77}, {"tom_h", 50}, {"tom_m", 47},
    {"tom_l", 45}};

const std::map<std::string, std::string> FAMILY_OF = {
    {"trap", "trap"}, {"latin_trap", "latin_trap"}, {"trap_modern", "trap_modern"}, {"drill", "drill"},
    {"phonk", "phonk"}, {"rnb", "rnb"}, {"rnb_1", "rnb"}, {"rnb_2", "rnb"}, {"modern_rnb", "modern_rnb"},
    {"trap_soul", "modern_rnb"}, {"neo_soul_rb", "neo_soul"}, {"neo_soul", "neo_soul"},
    {"alternative_soul", "neo_soul"}, {"modern_soul", "neo_soul"}};
const std::vector<std::string> FAMILIES = {"trap", "trap_modern", "drill", "phonk", "rnb", "modern_rnb", "neo_soul", "latin_trap"};
const std::set<std::string> TRAP_LIKE = {"trap", "trap_modern", "drill", "phonk", "latin_trap"};
const std::set<std::string> TAKES_OVER = {"trap", "halftime", "boom_bap", "breakbeat", "rock", "light", "four_on_floor"};

namespace {

const int DEMBOW[4] = {3, 6, 11, 14};   // the dembow's snare: 16ths of a bar, the 3-3-2 pulse
const char* const DEMBOW_KICK = "x...x...x...x...";

using Grid = std::map<std::string, std::vector<std::string>>;
const std::map<std::string, Grid> KICKS = {
    {"half",
     {{"sparse", {"x...............", "x.........x.....", "x......x........", "x.........x....."}},
      {"core", {"x......x..x.....", "x.........x..x..", "x......x...x....", "x.....x...x.....", "x..x......x.....",
                "x......x......x.", "x.x.......x.....", "x.......o.x....."}},
      {"busy", {"x......xx.....x.", "x..x...x..x.x...", "x.x...x...x..x..", "x......x.xx...x.", "xx.....x..x...x.",
                "x..x..x...x..x.."}}}},
    {"back",
     {{"sparse", {"x...............", "x.......x.......", "x.........x....."}},
      {"core", {"x......x.x......", "x..x......x.....", "x......x..x..x..", "x.x.....x.x.....", "x......x..xx....",
                "x.....x.x.......", "x..x....x.......", "x......xx......."}},
      {"busy", {"x.x....x.x..x...", "x..x..x...x.x...", "x......x.xx..x..", "xx.....x..x.x...", "x..x...x.x...x.."}}}},
};

struct RollKind {
    int per_beat;
    double max_len;
};
const std::map<std::string, RollKind> ROLLS = {
    {"r32", {8, 1.0}}, {"r16t", {6, 1.0}}, {"r32t", {12, 0.5}}, {"r8t", {3, 2.0}}, {"stutter", {8, 0.25}}};

double pyround(double v) { return std::nearbyint(v); }                      // round(x): half to even
double pyround5(double v) { return std::nearbyint(v * 1e5) / 1e5; }         // round(x, 5)
template <class T> T clamp(T v, T lo, T hi) { return v < lo ? lo : v > hi ? hi : v; }
double fmod_py(double a, double b) { return a - b * std::floor(a / b); }    // Python % for floats

PyRandom make_rng(int64_t seed, const std::string& salt) {
    PyRandom r;
    r.seed_i128(((__int128)seed * 1000003) ^ (__int128)crc32(salt));
    return r;
}

bool in(const std::string& s, std::initializer_list<const char*> v) {
    for (const char* x : v)
        if (s == x) return true;
    return false;
}

std::vector<std::pair<int, char>> pattern(const std::string& cell) {
    std::vector<std::pair<int, char>> out;
    for (size_t i = 0; i < cell.size(); ++i)
        if (cell[i] != '.') out.emplace_back(int(i), cell[i]);
    return out;
}

int roll(BarPlan& bp, double start, double length, int per_beat, double v0, double v1, const std::string& voice = "ch",
         double dur = 0.06) {
    const int n = std::max(2, int(pyround(length * per_beat)));
    for (int i = 0; i < n; ++i) {
        const double t = start + double(i) / per_beat;
        if (t >= start + length - 1e-6) break;
        bp.add(voice, t, v0 + (v1 - v0) * (double(i) / std::max(1, n - 1)), dur);
    }
    return n;
}

using Weighted = std::vector<std::pair<std::string, double>>;

Weighted roll_kinds(const std::string& family, double cx, double bpm) {
    if (family == "neo_soul") return {{"stutter", 3.0}, {"r32", cx >= 0.6 ? 1.0 : 0.3}};
    if (family == "rnb") return {{"stutter", 2.0}, {"r32", 1.5}, {"r16t", cx >= 0.5 ? 1.0 : 0.3}};
    Weighted kinds = {{"r32", 3.0}, {"r16t", 2.0}};
    if (cx >= 0.4) kinds.push_back({"stutter", 1.0 + cx});
    if (cx >= 0.55 && bpm * 12 / 60.0 <= 30.0) kinds.push_back({"r32t", 0.8 + cx});
    if (family == "trap_modern" || family == "drill" || cx >= 0.7)
        kinds.push_back({"r8t", 1.0 + (family == "trap_modern" ? 1.0 : 0.0)});
    return kinds;
}

const std::string& pick(PyRandom& rng, const Weighted& items) {
    double tot = 0.0;
    for (const auto& it : items) tot += it.second;
    const double r = rng.random() * tot;
    double acc = 0.0;
    for (const auto& it : items) {
        acc += it.second;
        if (r <= acc) return it.first;
    }
    return items.back().first;
}

// The choices a section keeps for all its bars (its "A"); bars vary around them.
struct SectionChoices {
    std::string name;
    int e;
    std::string kick, snare, perc_cell, cowbell;
    double hat_step, roll_rate;
    bool layer, rim_backbeat, perc, dembow, shaker, open_hats, triplet_flow;

    SectionChoices(const std::string& family, bool half, const Section& s, int e_, double cx, int64_t seed, double)
        : name(s.name), e(e_) {
        PyRandom r = make_rng(seed, "drumsec|" + family + "|" + s.name + "|" + std::to_string(cx >= 0.6 ? s.occ : 0));
        const Grid& grid = KICKS.at(half ? "half" : "back");
        std::string tier;
        if (e <= 2)
            tier = "sparse";
        else if (e >= 5 && r.random() < 0.35 + 0.5 * cx)
            tier = "busy";
        else
            tier = "core";
        if ((family == "modern_rnb" || family == "neo_soul") && tier == "busy" && cx < 0.7) tier = "core";
        kick = r.choice(grid.at(tier));
        bool base16 = (e >= 4 && cx >= 0.3) || (e >= 3 && cx >= 0.7) || ((family == "rnb" || family == "neo_soul") && e >= 3);
        if (family == "modern_rnb" && half) base16 = e >= 5 && cx >= 0.5;
        hat_step = base16 ? 0.25 : 0.5;
        if (e <= 2) hat_step = TRAP_LIKE.count(family) && cx < 0.5 ? 1.0 : 0.5;
        const double fam_k = family == "rnb" ? 0.4 : family == "neo_soul" ? 0.25 : family == "modern_rnb" ? 0.75 : 1.0;
        roll_rate = (e <= 2 ? 0.0 : 0.15 + 0.9 * cx) * fam_k;
        snare = in(family, {"trap", "trap_modern", "phonk", "modern_rnb", "latin_trap"}) ? "clap" : "snare";
        layer = e >= 4 && family != "neo_soul";
        rim_backbeat = family == "neo_soul" && e <= 3 && r.random() < 0.6;
        perc = (e >= 4 && cx >= 0.45) || (family == "trap_modern" && e >= 3 && cx >= 0.35) || family == "phonk" ||
               (family == "latin_trap" && e >= 3);
        dembow = family == "latin_trap" && e >= 4;
        shaker = family == "rnb" && e >= 4 && cx >= 0.3;
        open_hats = e >= 4 && (cx >= 0.35 || in(family, {"trap_modern", "rnb", "neo_soul"}));
        triplet_flow = family == "trap_modern" && cx >= 0.45 && e >= 4;
        perc_cell = r.choice(std::vector<std::string>{"...x.....x....x.", "..x...x.......x.", ".....x.x......x.", "...x..x....x...."});
        cowbell = r.choice(std::vector<std::string>{"x.xx.x.xx.x.x.x.", "x..x..x.x.x..x..", "x.x.xx.x.x.xx.x."});
    }
};

bool in_spans(const std::vector<std::pair<double, double>>& spans, double t) {
    for (const auto& [a, z] : spans)
        if (a - 1e-6 <= t && t < z - 1e-6) return true;
    return false;
}

void drop_hats_where(BarPlan& bp, const std::function<bool(double)>& at) {
    std::vector<Hit> keep;
    for (const Hit& h : bp.hits)
        if (!((h.voice == "ch" || h.voice == "ph") && at(h.beat))) keep.push_back(h);
    bp.hits = std::move(keep);
}

BarPlan make_bar(DrumPlan& plan, const SectionChoices& sec, int bar, int k, int nbars, const std::string& family, bool half,
                 double cx, int64_t seed, double bpm, int nxt_e, const std::optional<std::string>& nxt_name) {
    BarPlan bp;
    bp.bar = bar;
    PyRandom r = make_rng(seed, "drumbar|" + family + "|" + sec.name + "|" + std::to_string(bar));
    const int e = sec.e;
    const int phrase = nbars >= 8 && cx >= 0.5 ? 8 : 4;
    const int pos = k % phrase;
    const bool last_of_phrase = pos == phrase - 1;
    const bool last_of_section = k == nbars - 1;
    const bool variant = (pos % 2 == 1 && r.random() < 0.25 + 0.7 * cx) || last_of_phrase;
    if (variant) plan.stats.variants += 1;
    const int vel_e = 6 * (e - 3);

    // -- kick: the section's figure, varied on the off bars (a hit moved by a 16th, one added)
    std::string kick = sec.dembow ? DEMBOW_KICK : sec.kick;
    if (variant && e >= 3) {
        std::vector<int> hits;
        for (int i = 0; i < 16; ++i)
            if (kick[size_t(i)] != '.') hits.push_back(i);
        if (!hits.empty() && r.random() < 0.5 + 0.4 * cx) {
            const std::vector<int> pool = hits.size() > 1 ? std::vector<int>(hits.begin() + 1, hits.end()) : hits;
            const int i = r.choice(pool);
            const int j = clamp(i + r.choice(std::vector<int>{-1, 1}), 1, 15);
            if ((!half || j != 8) && kick[size_t(j)] == '.' && i != 0) {
                kick[size_t(i)] = '.';
                kick[size_t(j)] = 'x';
            }
        }
        if (r.random() < 0.3 + 0.5 * cx) {
            std::vector<int> free;
            for (int i = 2; i < 16; ++i)
                if (kick[size_t(i)] == '.' && (!half || (i != 7 && i != 8 && i != 9)) && (half || (i != 4 && i != 12)))
                    free.push_back(i);
            if (!free.empty()) kick[size_t(r.choice(free))] = 'o';
        }
    }
    if (last_of_phrase && cx >= 0.55 && e >= 4 && r.random() < 0.6) {
        kick[14] = 'x';   // a stutter kick into the next phrase
        kick[15] = 'o';
    }
    if (e >= 3 || (e == 2 && TRAP_LIKE.count(family) && k % 2 == 0))
        for (const auto& [i, c] : pattern(kick)) {
            const double b = i / 4.0;
            bp.add("kick", b, (i == 0 ? 112 : c == 'x' ? 100 : 84) + vel_e);
            bp.kicks.push_back(b);
        }

    // -- the backbeat
    std::vector<double> back = half ? std::vector<double>{2.0} : std::vector<double>{1.0, 3.0};
    if (family == "latin_trap" && e >= 3) {
        for (int st : DEMBOW) {
            if (sec.dembow) {
                bp.add(sec.snare, st / 4.0, (st == 6 || st == 14 ? 104 : 96) + vel_e);
                if (sec.layer) bp.add(sec.snare == "clap" ? "snare" : "clap", st / 4.0, 84 + vel_e);
            } else {
                bp.add("rim", st / 4.0, 66 + vel_e);
            }
        }
        if (sec.dembow) back.clear();
    }
    if (!back.empty() && (e >= 3 || (e == 2 && (family == "neo_soul" || family == "rnb") && cx >= 0.3))) {
        for (double b : back) {
            if (sec.rim_backbeat) {
                bp.add("rim", b, 96 + vel_e);
            } else {
                bp.add(sec.snare, b, 108 + vel_e);
                if (sec.layer) bp.add(sec.snare == "clap" ? "snare" : "clap", b, 92 + vel_e);
            }
        }
        if (family == "drill" && bar % 2 == 1 && e >= 3) bp.add("snare", r.random() < 0.5 ? 3.25 : 3.5, 100 + vel_e);   // the late snare
    } else if (e == 2 && in(family, {"trap", "trap_modern", "phonk", "modern_rnb", "latin_trap"}) && cx >= 0.5) {
        bp.add("rim", back.at(0), 70);
    }

    // -- ghost notes: soft snares around the backbeat, more with complexity
    int ghost_n = 0;
    if (e >= 3) {
        const double base = family == "neo_soul" ? 0.45 : family == "rnb" ? 0.35 : (family == "modern_rnb" || family == "drill") ? 0.2 : 0.1;
        const double rate = base * cx;
        for (int st : {3, 6, 7, 9, 10, 14, 15}) {
            const double b = st / 4.0;
            bool on_back = false;
            for (double x : back) on_back = on_back || std::abs(b - x) < 1e-6;
            if (on_back) continue;
            if (r.random() < rate * (st == 7 || st == 15 ? 1.3 : 1.0)) {
                const std::string voice = family != "neo_soul" || r.random() < 0.6 ? "snare" : "rim";
                const int v = 30 + int(r.randrange(16));
                bp.add(voice, b, v);
                ++ghost_n;
            }
        }
        if (family == "neo_soul" && cx >= 0.5 && r.random() < 0.5) {   // a drag into the backbeat
            const double tgt = r.choice(back);
            bp.add("snare", tgt - 0.125, 38);
            bp.add("snare", tgt - 0.0625, 44);
            ghost_n += 2;
        }
    }
    plan.stats.ghosts += ghost_n;

    // -- hats: the section's grid, accents on the beats, a roll or two where the drummer chooses
    const double step = sec.hat_step;
    std::vector<std::pair<double, double>> roll_spans;
    const bool want_roll = (e >= 3 && r.random() < sec.roll_rate) || (last_of_phrase && e >= 3 && r.random() < 0.55 + 0.45 * cx);
    if (want_roll) {
        int n_rolls = 1;
        if (cx >= 0.6 && r.random() < cx - 0.35) n_rolls += 1;
        if (cx >= 0.85 && r.random() < 0.3) n_rolls += 1;
        const Weighted kinds = roll_kinds(family, cx, bpm);
        const std::vector<double> starts = half ? std::vector<double>{1.5, 3.0, 3.5, 2.5, 0.5} : std::vector<double>{1.5, 3.5, 3.0, 0.5, 2.5};
        for (int j = 0; j < n_rolls; ++j) {
            const std::string kind = pick(r, kinds);
            const RollKind rk = ROLLS.at(kind);
            double st, ln;
            if (kind == "r8t" && sec.triplet_flow) {
                st = r.choice(std::vector<double>{0.0, 2.0});
                ln = 2.0;
            } else {
                st = j == 0 && last_of_phrase ? starts[size_t(j)] : r.choice(starts);
                ln = std::min(rk.max_len, r.choice(std::vector<double>{0.25, 0.5, 0.5, 1.0}));
                ln = std::min(ln, 4.0 - st);
            }
            if (kind == "stutter") ln = 0.25;
            if (family == "rnb" || family == "neo_soul") ln = std::min(ln, 0.5);
            bool overlap = false;
            for (const auto& [a, z] : roll_spans) overlap = overlap || !(st + ln <= a || st >= z);
            if (overlap || ln <= 0) continue;
            roll_spans.emplace_back(st, st + ln);
            const bool up = r.random() < 0.65;
            const double lo = 52 + vel_e, hi = 100 + vel_e;
            const std::string voice = family == "trap_modern" && kind == "r8t" && r.random() < 0.5 ? "ph" : "ch";
            roll(bp, st, ln, rk.per_beat, up ? lo : hi, up ? hi : lo, voice, 0.05);
            plan.stats.rolls += 1;
            plan.stats.roll_kinds.insert(kind);
        }
    }
    if (e >= 2) {
        for (double t = 0.0; t < 4.0 - 1e-6; t += step) {
            if (in_spans(roll_spans, t)) continue;
            const bool on_beat = std::abs(fmod_py(t, 1.0)) < 1e-6;
            const bool on_8 = std::abs(fmod_py(t, 0.5)) < 1e-6;
            int v = (on_beat ? 96 : on_8 ? 80 : 62) + vel_e + int(r.randrange(-4, 5));
            std::string voice = "ch";
            if (family == "trap_modern" && !on_8 && cx >= 0.5 && r.random() < 0.3) voice = "ph";   // the bounce
            if ((family == "rnb" || family == "neo_soul") && !on_8) v -= 10;                    // ghosted 16ths
            bp.add(voice, t, v, 0.1);
        }
        if (sec.triplet_flow && roll_spans.empty() && r.random() < 0.35 + 0.4 * cx) {
            const double st = r.choice(std::vector<double>{1.0, 3.0});   // a beat of triplet hats (the modern flow)
            drop_hats_where(bp, [st](double b) { return st - 1e-6 <= b && b < st + 1.0 - 1e-6; });
            roll(bp, st, 1.0, 3, 88 + vel_e, 70 + vel_e, "ch", 0.1);
            plan.stats.roll_kinds.insert("r8t");
        }
    }
    // open hats: the off-beat lift
    if (sec.open_hats && e >= 3) {
        static const std::map<std::string, std::vector<int>> cells = {
            {"trap", {14}}, {"trap_modern", {2, 6, 10, 14}}, {"drill", {6}}, {"phonk", {14}}, {"rnb", {14}},
            {"modern_rnb", {6}}, {"neo_soul", {6, 14}}, {"latin_trap", {2, 10}}};
        for (int st : cells.at(family)) {
            if (r.random() < (0.35 + 0.5 * cx) * (bar % 2 == 1 || family == "trap_modern" ? 1.0 : 0.5)) {
                const double b = st / 4.0;
                if (!in_spans(roll_spans, b)) {
                    drop_hats_where(bp, [b](double hb) { return std::abs(hb - b) < 1e-6; });
                    bp.add("oh", b, 86 + vel_e, 0.4);
                }
            }
        }
    }

    // -- percussion layers
    if (sec.perc && e >= 3) {
        if (family == "phonk") {
            for (const auto& [i, c] : pattern(sec.cowbell)) bp.add("cowbell", i / 4.0, 84 + vel_e + (i % 4 == 0 ? 10 : 0));
        } else {
            std::string voice = cx >= 0.6 ? r.choice(std::vector<std::string>{"rim", "bongo_h", "conga_h", "block_h"}) : "rim";
            if (family == "latin_trap") voice = r.choice(std::vector<std::string>{"bongo_h", "bongo_l", "conga_h", "conga_m"});
            for (const auto& [i, c] : pattern(sec.perc_cell))
                if (r.random() < 0.6 + 0.4 * cx) bp.add(voice, i / 4.0, 70 + vel_e);
        }
        plan.stats.perc += 1;
    }
    if (sec.shaker)
        for (int st = 0; st < 16; ++st) bp.add("shaker", st / 4.0, (st % 4 == 2 ? 58 : st % 2 ? 46 : 40) + 2 * e, 0.1);

    // -- the phrase's end: a fill and, before a bigger section, a stop
    if (last_of_phrase && e >= 3) {
        if (cx >= 0.45 && r.random() < 0.4 + 0.5 * cx) {
            const std::string kind = family == "rnb" || family == "neo_soul"
                                         ? r.choice(std::vector<std::string>{"snare_roll", "snare_roll", "tom", "flam"})
                                         : r.choice(std::vector<std::string>{"snare_roll", "flam", "clap_trip"});
            if (kind == "snare_roll") {
                const double st = cx >= 0.7 ? 3.0 : 3.5;
                roll(bp, st, 4.0 - st, st == 3.0 && cx < 0.8 ? 4 : 8, 60 + vel_e, 112 + vel_e, "snare", 0.08);
            } else if (kind == "tom") {
                const char* toms[4] = {"tom_h", "tom_h", "tom_m", "tom_l"};
                for (int i = 0; i < 4; ++i) bp.add(toms[i], 3.0 + i * 0.25, 84 + 6 * i + vel_e);
            } else if (kind == "clap_trip") {
                roll(bp, 3.0, 1.0, 3, 80 + vel_e, 108 + vel_e, "clap", 0.1);
            } else {
                bp.add("snare", 3.75 - 0.0625, 70 + vel_e);
                bp.add("snare", 3.75, 104 + vel_e);
            }
            bp.fill = kind;
            plan.stats.fills += 1;
        }
    }
    if (last_of_section && nxt_e > e && nxt_name && in(*nxt_name, {"chorus", "drop", "hook"}) && cx >= 0.3 && e >= 2) {
        if (r.random() < 0.45 + 0.4 * cx) {
            bp.stop_from = r.random() < 0.5 ? 3.0 : 3.5;   // the drums hold their breath before the hook
            plan.stats.stops += 1;
        }
    }
    if (k == 0 && e >= 4)
        bp.add("crash", 0.0, 104 + vel_e, 1.0);
    else if (e >= 5 && pos == 0 && k > 0 && cx >= 0.5)
        bp.add("crash", 0.0, 96, 1.0);
    std::sort(bp.kicks.begin(), bp.kicks.end());
    return bp;
}

}  // namespace

std::optional<std::string> family_of(const std::string& genre, const std::optional<std::string>& drum_style) {
    auto it = FAMILY_OF.find(genre);
    if (it == FAMILY_OF.end()) return std::nullopt;
    if (drum_style && !TAKES_OVER.count(*drum_style) && *drum_style != "none") return std::nullopt;
    return it->second;
}

void BarPlan::add(const std::string& voice, double beat, double vel, double dur) {
    if (0.0 <= beat && beat < 4.0 - 1e-9) hits.push_back({pyround5(beat), voice, int(clamp(pyround(vel), 1.0, 127.0)), dur});
}

std::vector<double> DrumPlan::kicks_for(int bar) const {
    auto it = bars.find(bar);
    return it == bars.end() ? std::vector<double>{} : it->second.kicks;
}

std::vector<DrumNote> DrumPlan::notes() const {
    std::vector<DrumNote> out;
    for (const auto& [bar, bp] : bars) {
        std::vector<Hit> hs = bp.hits;
        std::sort(hs.begin(), hs.end());
        for (const Hit& h : hs) {
            if (bp.stop_from && h.beat >= *bp.stop_from - 1e-6 && h.voice != "ch" && h.voice != "ph" && h.voice != "crash") continue;
            out.push_back({bar * 4.0 + h.beat, h.dur, GM.at(h.voice), h.vel});
        }
    }
    return out;
}

JsonValue DrumPlan::describe() const {
    JsonValue::Object o;
    o["family"] = family;
    o["half_time"] = half_time;
    o["complexity"] = py::round(complexity, 2);
    o["bars"] = int(bars.size());
    o["rolls"] = stats.rolls;
    JsonValue::Array kinds;
    for (const auto& k : stats.roll_kinds) kinds.emplace_back(k);
    o["roll_kinds"] = JsonValue(std::move(kinds));
    o["ghosts"] = stats.ghosts;
    o["fills"] = stats.fills;
    o["stops"] = stats.stops;
    o["perc"] = stats.perc;
    o["variants"] = stats.variants;
    return JsonValue(std::move(o));
}

DrumPlan plan(const std::string& family, const std::vector<Section>& sections, double bpm, double complexity, int64_t seed,
              const std::function<double(double)>& energy_at) {
    if (std::find(FAMILIES.begin(), FAMILIES.end(), family) == FAMILIES.end())
        throw std::invalid_argument("no programmed drums for '" + family + "'");
    if (!std::isfinite(bpm) || bpm <= 0) throw std::invalid_argument("drum plan: bpm must be positive");
    const double cx = clamp(std::isfinite(complexity) ? complexity : 0.0, 0.0, 1.0);
    bool half = bpm >= HALF_TIME_BPM && family != "rnb" && family != "neo_soul";
    if ((family == "rnb" || family == "neo_soul") && bpm >= 130) half = true;   // a double-time R&B sheet: half time
    DrumPlan p(family, half, cx);
    for (size_t si = 0; si < sections.size(); ++si) {
        const Section& s = sections[si];
        const Section* nxt = si + 1 < sections.size() ? &sections[si + 1] : nullptr;
        std::map<int, SectionChoices> cache;
        for (int k = 0; k < s.bars; ++k) {
            const int bar = s.start + k;
            const int e = energy_at ? int(energy_at(bar * 4.0)) : s.energy;
            if (e <= 1) continue;
            auto it = cache.find(e);
            if (it == cache.end()) it = cache.emplace(e, SectionChoices(family, half, s, e, cx, seed, bpm)).first;
            p.bars[bar] = make_bar(p, it->second, bar, k, s.bars, family, half, cx, seed, bpm, nxt ? nxt->energy : 0,
                                   nxt ? std::optional<std::string>(nxt->name) : std::nullopt);
        }
    }
    return p;
}

std::map<double, int> subdivision_profile(const std::vector<DrumNote>& notes) {
    std::vector<double> hats;
    for (const auto& n : notes)
        if (n.note == 42 || n.note == 44) hats.push_back(n.beat);
    std::sort(hats.begin(), hats.end());
    std::map<double, int> out;
    for (size_t i = 1; i < hats.size(); ++i) {
        const double g = std::nearbyint((hats[i] - hats[i - 1]) * 1e4) / 1e4;
        if (g > 0 && g <= 1.0) out[g] += 1;
    }
    return out;
}

}  // namespace pmg::perform::drums
