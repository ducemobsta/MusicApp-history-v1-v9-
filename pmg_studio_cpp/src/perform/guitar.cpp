// Ports of studio/music/perform/guitar.py and subbass.py.
#include "pmg/perform/guitar.h"

#include <algorithm>

#include "pmg/pymath.h"
#include <cmath>
#include <numeric>

namespace pmg::perform {

namespace {
double round4(double v) { return std::nearbyint(v * 1e4) / 1e4; }
}  // namespace

// ================================================================================================ subbass
namespace subbass {

double hz(double p) { return 440.0 * std::pow(2.0, (p - 69.0) / 12.0); }

JsonValue Report::json() const {
    JsonValue::Object o;
    o["shift"] = shift;
    o["folded"] = folded;
    if (!empty) {
        o["median_hz"] = median_hz;
        o["in_power_zone"] = in_power_zone;
    }
    return JsonValue(std::move(o));
}

std::pair<std::vector<Note>, Report> fit_sub(const std::vector<Note>& notes) {
    Report rep;
    if (notes.empty()) return {notes, rep};
    std::vector<int> ps;
    for (const Note& n : notes) ps.push_back(n.pitch);
    std::sort(ps.begin(), ps.end());
    const int med = ps[ps.size() / 2];
    // min over k in -4..4 of the distance to the power centre inside the region (first minimum wins, as min())
    int best = -4;
    int best_cost = 1 << 30;
    for (int k = -4; k <= 4; ++k) {
        const int q = med + 12 * k;
        const int cost = SUB_LO <= q && q <= SUB_HI ? std::abs(q - POWER_CENTRE) : 99 + std::abs(k);
        if (cost < best_cost) {
            best_cost = cost;
            best = k;
        }
    }
    const int shift = 12 * best;
    std::vector<Note> out;
    int folded = 0;
    for (const Note& n : notes) {
        int q = n.pitch + shift;
        const bool jumped = q > SUB_HI && q - 12 >= SUB_LO && q <= JUMP_MAX && (n.pitch - med) >= 10;   // meant as a jump
        while (q < FLAPPY_BELOW) q += 12;
        while (q > (jumped ? JUMP_MAX : SUB_HI)) q -= 12;
        folded += q != n.pitch + shift;
        out.push_back({n.beat, n.dur, q, n.vel});
    }
    std::vector<int> qs;
    for (const Note& n : out) qs.push_back(n.pitch);
    std::sort(qs.begin(), qs.end());
    const int m2 = qs[qs.size() / 2];
    int in_zone = 0;
    for (int q : qs) in_zone += POWER_LO <= q && q <= POWER_HI;
    rep.empty = false;
    rep.shift = shift;
    rep.folded = folded;
    rep.median_hz = py::round(hz(m2), 1);
    rep.in_power_zone = py::round(double(in_zone) / double(qs.size()), 2);
    return {out, rep};
}

}  // namespace subbass

// ================================================================================================ guitar
namespace guitar {

const std::vector<int> STRINGS = {40, 45, 50, 55, 59, 64};
const std::map<std::string, int> UST = {{"13b9", 9}, {"13#11", 2}, {"7#9b13", 8}};
namespace {
const std::vector<std::string> UST_ORDER = {"13b9", "13#11", "7#9b13"};   // list(UST): the dict's own order
}
const std::vector<int> ALTERED = {0, 1, 3, 4, 6, 8, 10};
const std::map<std::string, std::pair<std::string, std::string>> STYLE = {
    {"jazz", {"triad_pairs", "ust"}}, {"soul", {"superimposed", "ust"}}, {"gospel", {"superimposed", "ust"}},
    {"rnb", {"superimposed", "shells"}}, {"funk", {"pedal", "hybrid"}}, {"blues", {"pedal", "hybrid"}},
    {"rock", {"pedal", "hybrid"}}, {"metal", {"sweep", "pedal_chords"}}, {"country", {"pedal", "hybrid"}},
    {"pop", {"superimposed", "hybrid"}}, {"ambient", {"harp", "harp"}}, {"cinematic", {"harp", "harp"}},
    {"lo_fi", {"superimposed", "harp"}}, {"hip_hop", {"superimposed", "harp"}}, {"electronic", {"tapping", "harp"}}};

std::string quality(const std::set<int>& rel) {
    auto has = [&](std::initializer_list<int> v) {
        for (int x : v)
            if (!rel.count(x)) return false;
        return true;
    };
    if (has({4, 10})) return "dom7";
    if (has({3, 6, 10})) return "m7b5";
    if (has({4, 11})) return "maj7";
    if (has({3, 10})) return "m7";
    return rel.count(3) ? "minor" : "major";
}

std::vector<int> ust_voicing(int root, const std::string& kind, int ref) {
    auto it = UST.find(kind);
    int t = root + (it == UST.end() ? 9 : it->second);
    while (t < ref) t += 12;
    return {root < ref - 7 ? root : root - 12, t, t + 4, t + 7};
}

std::vector<int> shell_m7b5(int root, int ref) {
    int r = root;
    while (r < ref - 12) r += 12;
    return {r, r + 10, r + 15, r + 18};   // R b7 b3 b5
}

std::vector<LineNote> triad_pair_line(int root, double beat, double beats, double unit, int step, int ref) {
    const int a[3] = {0, 4, 7};
    const int b[3] = {step, step + 4, step + 7};
    std::vector<LineNote> out;
    const int base = ref - pymod(ref - root, 12);
    double t = beat;
    for (int k = 0; t < beat + beats - 1e-6; ++k) {
        const int* tri = (k / 3) % 2 == 0 ? a : b;
        const int inv = (k / 6) % 3;
        const int p = base + tri[(k % 3 + inv) % 3] + 12 * ((k % 3 + inv) / 3) + 12 * (k / 18);
        out.push_back({round4(t), unit * 0.95, p});
        t += unit;
    }
    return out;
}

std::vector<LineNote> superimposed(int root, const std::string& q, double beat, double beats, double unit, int ref) {
    int up0 = 7;
    std::vector<int> up1 = {0, 4, 7, 11};
    if (q == "maj7") up0 = 4, up1 = {0, 3, 7, 10};
    else if (q == "m7") up0 = 3, up1 = {0, 4, 7, 11};
    else if (q == "dom7") up0 = 4, up1 = {0, 3, 6, 10};
    else if (q == "m7b5") up0 = 3, up1 = {0, 3, 7, 10};
    const int base = ref - pymod(ref - (root + up0), 12);
    std::vector<int> shape = up1;
    for (int x : up1) shape.push_back(12 + x);
    const int L = int(shape.size());
    std::vector<LineNote> out;
    double t = beat;
    for (int k = 0; t < beat + beats - 1e-6; ++k) {
        const int i = k % (2 * L - 2);
        const int idx = i < L ? i : 2 * L - 2 - i;   // up, then back down
        out.push_back({round4(t), unit * 0.95, base + shape[size_t(idx)]});
        t += unit;
    }
    return out;
}

std::vector<LineNote> altered_run(int root, double beat, double beats, double unit, int ref) {
    const int base = ref - pymod(ref - root, 12) + 12;
    std::vector<int> pcs = ALTERED;
    std::sort(pcs.rbegin(), pcs.rend());
    const int L = int(pcs.size());
    std::vector<LineNote> out;
    double t = beat;
    for (int k = 0; t < beat + beats - 1e-6; ++k) {
        const int octv = k / L, i = k % L;
        out.push_back({round4(t), unit * 0.95, base + pcs[size_t(i)] - 12 * octv});
        t += unit;
    }
    return out;
}

std::vector<LineNote> sweep(const std::vector<int>& chord_pcs, double beat, double beats, double unit) {
    const std::set<int> pcs(chord_pcs.begin(), chord_pcs.end());
    std::vector<int> notes;
    for (size_t s = 1; s < STRINGS.size(); ++s)   // the nearest chord tone at or above each string, within 4 frets
        for (int f = 5; f < 10; ++f)
            if (pcs.count(pymod(STRINGS[s] + f, 12))) {
                notes.push_back(STRINGS[s] + f);
                break;
            }
    if (notes.size() < 3) return {};
    std::vector<int> path = notes;
    for (size_t i = notes.size() - 2; i >= 1; --i) path.push_back(notes[i]);   // notes[-2:0:-1]
    std::vector<LineNote> out;
    double t = beat;
    for (size_t k = 0; t < beat + beats - 1e-6; ++k) {
        out.push_back({round4(t), unit * 0.9, path[k % path.size()]});
        t += unit;
    }
    return out;
}

std::vector<LineNote> tapping(const std::vector<int>& chord_pcs, int root, double beat, double beats, double unit, int ref) {
    const std::set<int> pcs(chord_pcs.begin(), chord_pcs.end());
    const int base = ref - pymod(ref - root, 12);
    int third = 4;
    for (int i : {4, 3})
        if (pcs.count(pymod(root + i, 12))) {
            third = i;
            break;
        }
    const std::vector<int> shape = {base, base + 7, base + 12 + third, base + 24, base + 12 + third, base + 7};
    std::vector<LineNote> out;
    double t = beat;
    for (size_t k = 0; t < beat + beats - 1e-6; ++k) {
        out.push_back({round4(t), unit * 1.6, shape[k % shape.size()]});   // each note rings into the next
        t += unit;
    }
    return out;
}

std::vector<LineNote> harp_harmonics(const std::vector<int>& chord_tones, double beat, double beats, double unit) {
    std::vector<int> tones = chord_tones;
    std::sort(tones.begin(), tones.end());
    if (tones.empty()) return {};
    std::vector<int> seq;
    for (size_t i = 0; i < tones.size(); ++i) {
        seq.push_back(tones[i] + 12);
        seq.push_back(tones[(i + 2) % tones.size()]);
    }
    std::vector<LineNote> out;
    double t = beat;
    for (size_t k = 0; t < beat + beats - 1e-6; ++k) {
        out.push_back({round4(t), unit * 4.0, seq[k % seq.size()]});
        t += unit;
    }
    return out;
}

std::vector<LineNote> hybrid(const std::vector<int>& chord_tones, double beat, double beats) {
    std::vector<int> tones = chord_tones;
    std::sort(tones.begin(), tones.end());
    if (tones.empty()) return {};
    const int bass = tones[0];
    const std::vector<int> top(tones.end() - long(std::min<size_t>(2, tones.size())), tones.end());
    std::vector<LineNote> out;
    for (double t = beat; t < beat + beats - 1e-6; t += 1.0) {
        out.push_back({round4(t), 0.45, bass});
        for (int p : top) out.push_back({round4(t + 0.5), 0.35, p});
    }
    return out;
}

std::vector<LineNote> pedal_line(const std::vector<LineNote>& notes, int pedal, double unit) {
    std::vector<LineNote> out;
    for (const LineNote& n : notes) {
        const double half = std::max(unit / 2, std::min(n.dur / 2, unit));
        out.push_back({n.beat, half * 0.95, n.pitch});
        out.push_back({round4(n.beat + half), half * 0.95, pedal});
    }
    return out;
}

std::pair<std::vector<Note>, std::map<std::string, int>> techniques(const ChordSource& c, const std::string&,
                                                                    const std::vector<Note>& notes, const std::string& kind,
                                                                    double cx, PyRandom& rng) {
    std::map<std::string, int> used;
    if (cx < 0.45 || notes.empty()) return {notes, used};
    const std::string fam = c.family();
    auto st_it = STYLE.find(fam);
    auto [line_t, chord_t] = st_it == STYLE.end() ? STYLE.at("pop") : st_it->second;
    if (cx >= 0.85 && (fam == "rock" || fam == "metal" || fam == "electronic")) line_t = rng.random() < 0.5 ? "tapping" : "sweep";
    std::vector<Note> out = notes;
    long vsum = 0;
    double last = notes[0].beat;
    for (const Note& n : notes) {
        vsum += n.vel;
        last = std::max(last, n.beat);
    }
    const int vel = std::max(40, std::min(110, int(double(vsum) / double(notes.size()))));
    const double end = c.end_beat().value_or(last + 4);
    const double every = cx < 0.75 ? 16.0 : 8.0;
    for (double phrase_end = every - 2.0; phrase_end < end - 2.0; phrase_end += every) {
        if (!(rng.random() < 0.35 + 0.5 * cx)) continue;
        const Chord& ch = c.chord_at(phrase_end);
        const int root = pymod(c.tonic() + ch.root, 12);
        std::set<int> rel;
        for (int t : ch.tones) rel.insert(pymod(t - ch.root, 12));
        const std::string q = quality(rel);
        const std::vector<int> pcs(ch.pcs.begin(), ch.pcs.end());
        const double span = 2.0;
        std::vector<LineNote> add;
        std::string name;
        if (kind == "line") {
            if (line_t == "triad_pairs")
                add = triad_pair_line(root, phrase_end, span);
            else if (line_t == "sweep")
                add = sweep(pcs, phrase_end, span);
            else if (line_t == "tapping")
                add = tapping(pcs, root, phrase_end, span);
            else if (line_t == "harp") {
                std::vector<int> tones;
                for (int t : ch.tones) tones.push_back(60 + pymod(root + t - ch.root, 12));
                add = harp_harmonics(tones, phrase_end, span);
            } else if (line_t == "pedal")
                add = pedal_line(triad_pair_line(root, phrase_end, span, 0.5, 2), 52);
            else
                add = q == "dom7" ? altered_run(root, phrase_end, span) : superimposed(root, q, phrase_end, span);
            name = line_t != "superimposed" || q != "dom7" ? line_t : "altered run";
        } else {
            std::vector<int> tones;
            for (size_t i = 0; i < ch.tones.size(); ++i) tones.push_back(48 + pymod(root + ch.tones[i] - ch.root, 12) + (i ? 12 : 0));
            if (chord_t == "harp") {
                add = harp_harmonics(tones, phrase_end, span);
                name = "harp harmonics";
            } else if (chord_t == "hybrid" || chord_t == "pedal_chords") {
                add = hybrid(tones, phrase_end, span);
                name = "hybrid picking";
            } else if (chord_t == "shells" && q == "m7b5") {
                for (int p : shell_m7b5(root)) add.push_back({phrase_end, span * 0.9, p});
                name = "m7b5 shell";
            }
        }
        if (!add.empty()) {
            std::vector<Note> kept;
            for (const Note& n : out)
                if (!(phrase_end - 1e-6 <= n.beat && n.beat < phrase_end + span - 1e-6)) kept.push_back(n);
            out = std::move(kept);
            for (size_t i = 0; i < add.size(); ++i)
                out.push_back({add[i].beat, add[i].dur, add[i].pitch, std::max(1, vel - 6 + (i == 0 ? 8 : 0))});
            used[name] += 1;
        }
    }
    // upper structures on the comp's dominant chords (jazz, soul, gospel)
    if (kind == "chords" && chord_t == "ust") {
        std::map<double, std::vector<Note>> by;   // keyed by the rounded beat, notes in their order
        for (const Note& n : out) by[round4(n.beat)].push_back(n);
        std::vector<Note> fresh;
        for (const auto& [b, group] : by) {
            const Chord& ch = c.chord_at(b);
            std::set<int> rel;
            for (int t : ch.tones) rel.insert(pymod(t - ch.root, 12));
            if (group.size() >= 3 && quality(rel) == "dom7" && rng.random() < cx) {
                const std::string kind_u = rng.choice(UST_ORDER);
                const double d = group[0].dur;
                const int v = group[0].vel;
                for (int p : ust_voicing(pymod(c.tonic() + ch.root, 12) + 36, kind_u)) fresh.push_back({b, d, p, v});
                used["upper structure " + kind_u] += 1;
            } else {
                fresh.insert(fresh.end(), group.begin(), group.end());
            }
        }
        out = std::move(fresh);
    }
    std::sort(out.begin(), out.end());
    return {out, used};
}

}  // namespace guitar

}  // namespace pmg::perform
