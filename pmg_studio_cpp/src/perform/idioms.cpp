// Port of studio/music/perform/idioms.py. Random draws follow the original's order and short-circuits.
#include "pmg/perform/idioms.h"

#include <algorithm>
#include <cmath>
#include <stdexcept>

#include "pmg/pymath.h"

namespace pmg::perform::idioms {

const std::vector<std::pair<std::string, double>> UNITS = {{"1/4", 1.0},         {"1/8", 0.5},  {"1/8T", 1.0 / 3.0},
                                                           {"1/16", 0.25},       {"1/16T", 1.0 / 6.0},
                                                           {"1/32", 0.125},      {"1/32T", 1.0 / 12.0}};
const std::vector<int> GUITAR = {40, 45, 50, 55, 59, 64};   // E2 A2 D3 G3 B3 E4
const std::vector<int> BASS4 = {28, 33, 38, 43};            // E1 A1 D2 G2

namespace {
#include "idioms_tables.inc"

template <class T>
bool contains(const std::vector<T>& v, const T& x) {
    return std::find(v.begin(), v.end(), x) != v.end();
}

std::vector<int> sorted_unique(const std::vector<int>& v) {
    std::set<int> s(v.begin(), v.end());
    return std::vector<int>(s.begin(), s.end());
}

// ORN_STYLE: how much each genre group ornaments a line (w.get(name, 0.7) when the group or entry is missing).
double orn_weight(const std::string& style, const std::string& orn) {
    static const std::map<std::string, std::map<std::string, double>> table = {
        {"orchestral", {{"grace", 1.0}, {"turn", 1.0}, {"mordent", 0.8}, {"trill", 1.0}, {"run", 1.0}}},
        {"jazz", {{"grace", 1.2}, {"turn", 0.7}, {"mordent", 0.2}, {"trill", 0.2}, {"run", 1.2}}},
        {"soul", {{"grace", 1.3}, {"turn", 0.8}, {"mordent", 0.15}, {"trill", 0.1}, {"run", 0.9}}},
        {"rnb", {{"grace", 1.3}, {"turn", 0.8}, {"mordent", 0.15}, {"trill", 0.1}, {"run", 0.9}}},
        {"gospel", {{"grace", 1.4}, {"turn", 1.0}, {"mordent", 0.2}, {"trill", 0.2}, {"run", 1.2}}},
        {"funk", {{"grace", 1.0}, {"turn", 0.3}, {"mordent", 0.3}, {"trill", 0.1}, {"run", 0.6}}},
        {"trap", {{"grace", 0.6}, {"turn", 0.25}, {"mordent", 0.1}, {"trill", 0.05}, {"run", 0.5}}},
        {"hiphop", {{"grace", 0.6}, {"turn", 0.3}, {"mordent", 0.1}, {"trill", 0.05}, {"run", 0.5}}},
        {"lofi", {{"grace", 0.8}, {"turn", 0.4}, {"mordent", 0.1}, {"trill", 0.05}, {"run", 0.4}}},
        {"electronic", {{"grace", 0.4}, {"turn", 0.2}, {"mordent", 0.1}, {"trill", 0.1}, {"run", 0.8}}},
        {"rock", {{"grace", 1.0}, {"turn", 0.2}, {"mordent", 0.3}, {"trill", 0.4}, {"run", 1.0}}},
        {"metal", {{"grace", 0.8}, {"turn", 0.1}, {"mordent", 0.3}, {"trill", 0.6}, {"run", 1.3}}},
        {"blues", {{"grace", 1.2}, {"turn", 0.3}, {"mordent", 0.2}, {"trill", 0.3}, {"run", 0.8}}},
        {"country", {{"grace", 1.2}, {"turn", 0.4}, {"mordent", 0.3}, {"trill", 0.3}, {"run", 0.8}}},
    };
    auto it = table.find(style);
    if (it == table.end()) return 0.7;
    auto jt = it->second.find(orn);
    return jt == it->second.end() ? 0.7 : jt->second;
}

}  // namespace

// ---------------------------------------------------------------------------------------------------- profiles
bool Profile::has_ornament(const std::string& o) const { return contains(ornaments, o); }
bool Profile::has_technique(const std::string& t) const { return contains(techniques, t); }

JsonValue Profile::json() const {
    auto list = [](const std::vector<std::string>& v) {
        JsonValue::Array a;
        for (const auto& s : v) a.emplace_back(s);
        return a;
    };
    JsonValue::Object o;
    o["id"] = id;
    o["family"] = family;
    o["name"] = name;
    o["poly"] = poly;
    o["hands"] = hands;
    o["span"] = span;
    o["nps"] = nps;
    o["burst"] = burst;
    o["breath"] = breath ? JsonValue(*breath) : JsonValue();
    o["mono"] = mono;
    o["sustain"] = sustain;
    o["ornaments"] = list(ornaments);
    o["techniques"] = list(techniques);
    if (strings) {
        JsonValue::Array a;
        for (int s : *strings) a.emplace_back(s);
        o["strings"] = std::move(a);
    } else {
        o["strings"] = JsonValue();
    }
    o["frets"] = frets;
    o["fret_span"] = fret_span;
    o["notes"] = notes;
    return JsonValue(std::move(o));
}

const std::vector<Profile>& profiles() { return kProfiles; }

const Profile* find_profile(const std::string& id) {
    for (const Profile& p : kProfiles)
        if (p.id == id) return &p;
    return nullptr;
}

const Profile& profile(const std::string& id) {
    const Profile* p = find_profile(id);
    if (!p) throw std::out_of_range("no instrument profile '" + id + "'");
    return *p;
}

const std::vector<std::pair<std::string, std::string>>& kind_profiles() { return kKindProfile; }

static const std::string* kind_to_pid(const std::string& kind) {
    for (const auto& [k, v] : kKindProfile)
        if (k == kind) return &v;
    return nullptr;
}

std::string gm_profile(int p) {
    struct Row {
        int lo, hi;
        const char* pid;
    };
    static const Row table[] = {
        {0, 3, "piano"},          {4, 5, "electric_piano"}, {6, 7, "piano"},          {8, 10, "glock"},
        {11, 11, "vibraphone"},   {12, 12, "marimba"},      {13, 13, "xylophone"},    {14, 15, "glock"},
        {16, 23, "organ"},        {24, 31, "guitar"},       {32, 32, "upright"},      {33, 37, "bass_guitar"},
        {38, 39, "synth_bass"},   {40, 40, "violin"},       {41, 41, "viola"},        {42, 42, "cello"},
        {43, 43, "contrabass"},   {44, 44, "strings_section"}, {45, 45, "pizzicato"}, {46, 46, "harp"},
        {47, 47, "percussion_melodic"}, {48, 51, "strings_section"}, {52, 54, "choir"}, {55, 55, "brass_section"},
        {56, 56, "trumpet"},      {57, 57, "trombone"},     {58, 58, "tuba"},         {59, 59, "trumpet"},
        {60, 60, "horn"},         {61, 63, "brass_section"}, {64, 67, "sax"},         {68, 69, "oboe"},
        {70, 70, "bassoon"},      {71, 71, "clarinet"},     {72, 79, "flute"},        {80, 87, "synth_lead"},
        {88, 95, "synth_pad"},    {96, 103, "synth_pad"},   {104, 107, "plucked_world"},
        {108, 108, "percussion_melodic"}, {109, 111, "plucked_world"}, {112, 119, "percussion_melodic"},
        {120, 127, "synth_pad"}};
    for (const Row& r : table)
        if (r.lo <= p && p <= r.hi) return r.pid;
    return "synth_poly";
}

const Profile& profile_for(const std::optional<std::string>& kind, std::optional<int> program, const std::string& role) {
    if (role == "sub") return profile("808");
    const std::string* pid = kind_to_pid(kind ? *kind : std::string());
    if (pid) return profile(*pid);
    return profile(program ? gm_profile(*program) : std::string("synth_poly"));
}

// ---------------------------------------------------------------------------------------------------- ladder
std::vector<std::pair<std::string, Rung>> ladder(const Profile& pr, double bpm) {
    std::vector<std::pair<std::string, Rung>> out;
    for (const auto& [name, unit] : UNITS) {
        const double nps = bpm / 60.0 / unit;
        out.emplace_back(name, nps <= pr.nps + 1e-9 ? Rung::Sustained : (nps <= pr.burst + 1e-9 ? Rung::Burst : Rung::None));
    }
    return out;
}

double finest(const Profile& pr, double bpm, bool burst) {
    const auto lad = ladder(pr, bpm);
    double best = 0.0;
    bool any = false;
    for (size_t i = 0; i < UNITS.size(); ++i) {
        const Rung r = lad[i].second;
        if (r == Rung::Sustained || (burst && r == Rung::Burst)) {
            if (!any || UNITS[i].second < best) best = UNITS[i].second;
            any = true;
        }
    }
    return any ? best : 1.0;
}

std::vector<FlowSeg> flow(const Profile& pr, double bpm, double length, double cx, PyRandom& rng) {
    static const std::vector<double> burst_len = {0.25, 0.5}, line_len = {0.5, 1.0};
    double base = std::max(0.25, finest(pr, bpm));
    if (cx < 0.3) base = std::max(base, 0.5);
    const double fine = finest(pr, bpm, true);
    std::vector<FlowSeg> out;
    double t = 0.0;
    while (t < length - 1e-6) {
        const double left = length - t;
        double ln;
        if (fine < base - 1e-9 && left >= 0.5 && rng.random() < 0.15 + 0.55 * cx) {
            ln = std::min(left, rng.choice(burst_len));
            const double unit = rng.random() < 0.7 ? fine : (1.0 / 6.0 >= fine - 1e-9 ? 1.0 / 6.0 : fine);
            out.push_back({t, ln, unit});
        } else {
            ln = std::min(left, rng.choice(line_len));
            out.push_back({t, ln, base});
        }
        t += ln;
    }
    return out;
}

// ---------------------------------------------------------------------------------------------------- reach
namespace {

// A complete fingering of `want` (one note a string, low notes on low strings, fretted notes within `span`
// frets, open strings free)? Depth-first, like the original.
bool fingering(const std::vector<int>& want, const std::vector<int>& strings, int frets, int span, size_t i,
               size_t s_from, std::vector<int>& fretted) {
    if (i == want.size()) return true;
    for (size_t s = s_from; s < strings.size(); ++s) {
        const int f = want[i] - strings[s];
        if (0 <= f && f <= frets) {
            if (f > 0) fretted.push_back(f);
            bool ok = true;
            if (!fretted.empty()) {
                const auto [mn, mx] = std::minmax_element(fretted.begin(), fretted.end());
                ok = *mx - *mn <= span;
            }
            const bool got = ok && fingering(want, strings, frets, span, i + 1, s + 1, fretted);
            if (f > 0) fretted.pop_back();
            if (got) return true;
        }
    }
    return false;
}

bool fingerable(const std::vector<int>& want, const std::vector<int>& strings, int frets, int span) {
    std::vector<int> fretted;
    return fingering(want, strings, frets, span, 0, 0, fretted);
}

std::vector<int> hand(const std::vector<int>& g, int span, int per_hand, bool keep_top) {
    if (g.empty()) return {};
    std::pair<size_t, bool> best_score{0, false};
    std::vector<int> best;
    bool have = false;
    for (size_t i = 0; i < g.size(); ++i) {
        std::vector<int> w;
        for (int x : g)
            if (g[i] <= x && x <= g[i] + span) w.push_back(x);
        const bool outer = keep_top ? contains(w, g.back()) : contains(w, g.front());
        const std::pair<size_t, bool> score{w.size(), outer};
        if (!have || score > best_score) best_score = score, best = w, have = true;
    }
    while (int(best.size()) > per_hand) best.erase(best.begin() + std::ptrdiff_t(best.size() / 2));
    return best;
}

}  // namespace

std::vector<int> guitar_voicing(const std::vector<int>& pitches, const std::vector<int>& strings, int frets, int span) {
    std::vector<int> want = sorted_unique(pitches);
    if (want.size() <= 1) return want;
    if (fingerable(want, strings, frets, span)) return want;
    // Hardening (not in the original): a chord of more than 20 distinct pitches is trimmed to its outer voices
    // and the lowest inner ones before the subset search, which is combinatorial. Real chords never get here.
    if (want.size() > 20) {
        std::vector<int> t(want.begin(), want.begin() + 19);
        t.push_back(want.back());
        want = t;
    }
    const int lo = want.front(), hi = want.back();
    const std::vector<int> inner(want.begin() + 1, want.end() - 1);
    const size_t n = want.size();
    for (size_t k = std::min(strings.size(), n); k > 0; --k) {
        // itertools.combinations order, scored (-score, combo) and sorted
        std::vector<std::pair<double, std::vector<int>>> cands;
        std::vector<size_t> idx(k);
        for (size_t i = 0; i < k; ++i) idx[i] = i;
        for (;;) {
            std::vector<int> combo;
            for (size_t i : idx) combo.push_back(want[i]);
            int isum = 0;
            for (size_t i = 0; i < inner.size(); ++i)
                if (contains(combo, inner[i])) isum += int(i);
            const double score = double(int(contains(combo, lo)) * 2 + int(contains(combo, hi)) * 2) - isum * 0.01;
            cands.emplace_back(-score, std::move(combo));
            // next combination
            size_t i = k;
            while (i > 0 && idx[i - 1] == i - 1 + n - k) --i;
            if (i == 0) break;
            ++idx[i - 1];
            for (size_t j = i; j < k; ++j) idx[j] = idx[j - 1] + 1;
        }
        std::sort(cands.begin(), cands.end());
        for (const auto& c : cands)
            if (fingerable(c.second, strings, frets, span)) return c.second;
    }
    return {hi};
}

std::vector<int> bowed_stop(const std::vector<int>& pitches, const std::vector<int>& strings) {
    const std::vector<int> ps = sorted_unique(pitches);
    if (ps.size() <= 1) return ps;
    const int hi = ps.back();
    for (size_t li = ps.size() - 1; li-- > 0;) {
        const int lo = ps[li];
        if (hi - lo > 16) continue;
        for (size_t s = 0; s + 1 < strings.size(); ++s)
            if (strings[s] <= lo && strings[s + 1] <= hi && hi - strings[s + 1] <= 19 && lo - strings[s] <= 19)
                return {lo, hi};
    }
    return {hi};
}

std::vector<int> hand_reach(const std::vector<int>& pitches, const Profile& pr) {
    const std::vector<int> ps = sorted_unique(pitches);
    const bool keys = pr.family == "keys" || pr.family == "organ" || pr.family == "harp";
    const int per_hand = keys ? 5 : std::max(1, int(py::floordiv(pr.poly, std::max(1, pr.hands))));
    if (ps.size() <= 1) return ps;
    if (std::max(1, pr.hands) == 1) return hand(ps, pr.span, per_hand, true);
    std::tuple<int, size_t, long long> best_score{0, 0, 0};
    std::vector<int> best;
    bool have = false;
    for (size_t cut = 0; cut <= ps.size(); ++cut) {
        const std::vector<int> l = hand(std::vector<int>(ps.begin(), ps.begin() + std::ptrdiff_t(cut)), pr.span, per_hand, false);
        const std::vector<int> r = hand(std::vector<int>(ps.begin() + std::ptrdiff_t(cut), ps.end()), pr.span, per_hand, true);
        const size_t kept = l.size() + r.size();
        const int outer = int(contains(l, ps.front()) || contains(r, ps.front())) +
                          int(contains(r, ps.back()) || contains(l, ps.back()));
        const std::tuple<int, size_t, long long> score{outer, kept, -std::llabs((long long)l.size() - (long long)r.size())};
        if (!have || score > best_score) {
            best_score = score;
            best = l;
            best.insert(best.end(), r.begin(), r.end());
            have = true;
        }
    }
    return sorted_unique(best);
}

std::vector<int> limit_chord(const std::vector<int>& pitches, const Profile& pr) {
    if (pr.family == "plucked" && pr.strings && !pr.strings->empty())
        return guitar_voicing(pitches, *pr.strings, pr.frets ? pr.frets : 19, pr.fret_span ? pr.fret_span : 4);
    if (pr.family == "bowed" && pr.strings && !pr.strings->empty()) return bowed_stop(pitches, *pr.strings);
    if (pr.family == "keys" || pr.family == "organ" || pr.family == "mallet" || pr.family == "harp")
        return hand_reach(pitches, pr);
    const std::vector<int> ps = sorted_unique(pitches);
    if (pr.mono || pr.poly <= 1) return ps.empty() ? ps : std::vector<int>{ps.back()};
    if (int(ps.size()) > pr.poly) return std::vector<int>(ps.end() - pr.poly, ps.end());
    return ps;
}

// ---------------------------------------------------------------------------------------------------- playable
JsonValue report_json(const Report& r) {
    JsonValue::Object o;
    for (const auto& [k, v] : r) o[k] = v;
    return JsonValue(std::move(o));
}

static int& counter(Report& r, const std::string& k) {
    for (auto& [name, v] : r)
        if (name == k) return v;
    r.emplace_back(k, 0);
    return r.back().second;
}

namespace {

struct MN {   // a mutable note [beat, dur, pitch, vel]
    double b, d;
    int p, v;
};

int fold(int p, int lo, int hi) {
    while (p < lo) p += 12;
    while (p > hi && p - 12 >= lo) p -= 12;
    return p;
}

}  // namespace

std::pair<std::vector<Note>, Report> playable(const std::vector<Note>& notes, const Profile& pr, double bpm,
                                              std::optional<std::pair<int, int>> range, bool tune) {
    Report rep = {{"folded", 0}, {"chord_cut", 0}, {"too_fast", 0}, {"breaths", 0}, {"overlaps", 0}, {"rolled", 0}};
    if (notes.empty()) return {{}, rep};
    if (!(bpm > 0.0) || !std::isfinite(bpm)) throw std::invalid_argument("playable: bpm must be positive");
    const double spb = 60.0 / bpm;
    std::vector<MN> out;
    out.reserve(notes.size());
    for (const Note& n : notes) {
        int q = n.pitch;
        if (range) {
            const int q2 = fold(q, range->first - 2, range->second + 2);
            if (q2 != q) ++counter(rep, "folded");
            q = q2;
        }
        out.push_back({n.beat, n.dur, q, n.vel});
    }
    // chords: what the hands / strings / mouth can play at once
    std::map<double, std::vector<size_t>> by;
    for (size_t i = 0; i < out.size(); ++i) by[py::round(out[i].b, 4)].push_back(i);
    std::vector<MN> kept;
    for (const auto& [t, grp] : by) {
        (void)t;
        if (grp.size() == 1) {
            kept.push_back(out[grp[0]]);
            continue;
        }
        std::vector<int> ps;
        for (size_t i : grp) ps.push_back(out[i].p);
        const std::vector<int> ok = limit_chord(ps, pr);
        size_t in_ok = 0;
        for (size_t i : grp)
            if (contains(ok, out[i].p)) ++in_ok;
        const int cut = int(grp.size() - in_ok);
        if (cut) counter(rep, "chord_cut") += cut;
        std::vector<size_t> by_vel = grp;
        std::stable_sort(by_vel.begin(), by_vel.end(), [&out](size_t a, size_t b) { return -out[a].v < -out[b].v; });
        std::set<int> seen;
        for (size_t i : by_vel)
            if (contains(ok, out[i].p) && !seen.count(out[i].p)) {
                kept.push_back(out[i]);
                seen.insert(out[i].p);
            }
    }
    std::stable_sort(kept.begin(), kept.end(), [](const MN& a, const MN& b) {
        return a.b != b.b ? a.b < b.b : a.p < b.p;
    });
    // one line: no overlaps, the top note where two start together
    if (pr.mono) {
        std::vector<MN> line;
        for (const MN& n : kept) {
            if (!line.empty() && std::abs(line.back().b - n.b) < 1e-6 && tune) {
                line.push_back(n);   // a doubled tune: a section plays it
                continue;
            }
            if (!line.empty() && std::abs(line.back().b - n.b) < 1e-6) {
                if (n.p > line.back().p) line.back() = n;
                ++counter(rep, "overlaps");
                continue;
            }
            if (!line.empty() && line.back().b + line.back().d > n.b - 0.01) {
                line.back().d = std::max(0.03, n.b - line.back().b - 0.01);
                ++counter(rep, "overlaps");
            }
            line.push_back(n);
        }
        kept = std::move(line);
        // agility: onsets closer than the burst limit allows are thinned (a strong beat wins)
        const double min_ioi = 1.0 / pr.burst / spb;
        std::vector<MN> thin;
        for (const MN& n : kept) {
            if (!thin.empty() && n.b - thin.back().b < min_ioi - 1e-6 && !tune) {
                ++counter(rep, "too_fast");
                const bool strong = std::abs(py::mod(n.b, 1.0)) < 1e-6 && !(std::abs(py::mod(thin.back().b, 1.0)) < 1e-6);
                if (strong) thin.back() = n;
                continue;
            }
            thin.push_back(n);
        }
        kept = std::move(thin);
        // breath: a phrase longer than the player can hold gets a gap
        if (pr.breath && *pr.breath != 0.0) {
            std::optional<double> run_start, last_end;
            const double gap_b = 0.3 / spb;
            for (size_t k = 0; k < kept.size(); ++k) {
                const MN& n = kept[k];
                if (!last_end || !run_start || n.b - *last_end >= gap_b * 0.8) run_start = n.b;
                if ((n.b + n.d - *run_start) * spb > *pr.breath) {
                    MN& target = n.d > gap_b * 1.5 ? kept[k] : (k ? kept[k - 1] : kept[k]);
                    target.d = std::max(0.05, target.d - gap_b);
                    ++counter(rep, "breaths");
                    run_start.reset();
                    last_end = target.b + target.d;
                    continue;
                }
                last_end = n.b + n.d;
            }
        }
    }
    // rolled sustain: a long marimba / xylophone note is a roll
    if (pr.sustain == "roll") {
        std::vector<MN> rolled;
        const double unit = std::max(finest(pr, bpm, true), 0.125);
        for (const MN& n : kept) {
            if (n.d >= 0.75) {
                if (!(n.d / unit < 1e6)) throw std::invalid_argument("playable: a note too long to roll");
                const int k = int(n.d / unit);
                for (int i = 0; i < k; ++i)
                    rolled.push_back({n.b + i * unit, unit * 0.9, n.p, std::max(1, n.v - 8 + (i % 2 == 0 ? 6 : 0))});
                ++counter(rep, "rolled");
            } else {
                rolled.push_back(n);
            }
        }
        kept = std::move(rolled);
    }
    std::vector<Note> res;
    res.reserve(kept.size());
    for (const MN& n : kept) res.push_back({py::round(n.b, 5), std::max(0.02, n.d), n.p, std::max(1, std::min(127, n.v))});
    return {res, rep};
}

// ---------------------------------------------------------------------------------------------------- embellish
int scale_step(int p, const std::set<int>& pcs, bool up) {
    int q = p + (up ? 1 : -1);
    for (int i = 0; i < 12; ++i) {
        if (pcs.count(py::mod(q, 12))) return q;
        q += up ? 1 : -1;
    }
    return p + (up ? 2 : -2);
}

static std::vector<Note> run_into(const Profile& pr, int frm, int to, double start, double length, double bpm,
                                  const std::set<int>& pcs, double cx, PyRandom& rng, int vel) {
    const std::vector<FlowSeg> segs = flow(pr, bpm, length, cx, rng);
    std::vector<Note> out;
    int cur = frm;
    bool up = to > frm;
    long long total = 0;
    for (const FlowSeg& s : segs) total += (long long)py::round0(s.length / s.unit);
    long long i = 0;
    for (const FlowSeg& s : segs) {
        const long long k = std::max<long long>(1, (long long)py::round0(s.length / s.unit));
        for (long long j = 0; j < k; ++j) {
            const long long remaining = total - i;
            if (std::abs(to - cur) <= 2 && remaining > 1) up = rng.random() < 0.5 ? !up : up;
            cur = scale_step(cur, pcs, up);
            const double b = start + s.start + double(j) * s.unit;
            if (b >= start + length - 1e-6) break;
            const double v = double(vel - 14) + 10.0 * double(i) / double(std::max<long long>(1, total));
            out.push_back({b, s.unit * 0.9, cur, int(std::max(1.0, std::min(127.0, v)))});
            ++i;
        }
    }
    return out;
}

std::pair<std::vector<Note>, Report> embellish_line(const std::vector<Note>& notes, const Profile& pr, double bpm,
                                                    double cx, const PcsAt& pcs_at, PyRandom& rng_in,
                                                    const LineOptions& opt) {
    Report rep = {{"grace", 0}, {"turn", 0}, {"mordent", 0}, {"trill", 0}, {"run", 0}};
    if (cx < 0.2 || notes.empty()) return {notes, rep};
    std::set<std::string> orn(pr.ornaments.begin(), pr.ornaments.end());
    if (opt.sings) {
        std::set<std::string> keep;
        for (const char* o : {"grace", "turn"})
            if (orn.count(o)) keep.insert(o);
        orn = keep;
    }
    std::vector<Note> ns = notes;
    std::sort(ns.begin(), ns.end());
    std::vector<Note> out;
    const auto lad = ladder(pr, bpm);
    const bool can_32 = lad[5].second != Rung::None;   // "1/32"
    const double rate = 0.05 + 0.25 * cx;
    const std::string& st = opt.style;
    PyRandom reseeded;
    PyRandom* rng = &rng_in;
    for (size_t k = 0; k < ns.size(); ++k) {
        const double b = ns[k].beat, d = ns[k].dur;
        const int p = ns[k].pitch, v = ns[k].vel;
        if (opt.seed_of) {
            reseeded.seed_int(opt.seed_of(b));
            rng = &reseeded;
        }
        const Note* prev = k ? &ns[k - 1] : nullptr;
        const Note* nxt = k + 1 < ns.size() ? &ns[k + 1] : nullptr;
        const double gap_before = prev ? b - (prev->beat + prev->dur) : 4.0;
        const std::set<int> pcs = pcs_at(b);
        const bool phrase_start = gap_before >= 0.75;
        const bool phrase_end = !nxt || nxt->beat - (b + d) >= 0.75;
        // a run into a phrase that follows a rest
        if (orn.count("run") && phrase_start && prev && gap_before >= 1.0 && cx >= 0.45 &&
            rng->random() < (0.25 + 0.5 * (cx - 0.45)) * orn_weight(st, "run") && (!opt.gaps_ok || opt.gaps_ok(b)) &&
            gap_before <= 4.0) {
            const double ln = std::min(gap_before - 0.25, cx < 0.75 ? 1.0 : 1.5);
            if (ln >= 0.5) {
                const int frm = p + (rng->random() < 0.5 ? 5 : -5);
                const std::vector<Note> run = run_into(pr, frm, p, b - ln, ln, bpm, pcs, cx, *rng, v);
                out.insert(out.end(), run.begin(), run.end());
                ++counter(rep, "run");
            }
        }
        // ornaments on the note itself
        const double r = rng->random();
        const double wt = orn_weight(st, "turn"), wm = orn_weight(st, "mordent");
        if (orn.count("grace") && (phrase_start || d >= 1.0) && r < rate * orn_weight(st, "grace")) {
            int g;
            if (rng->random() < 0.6) {
                const bool up = rng->random() < 0.4;
                g = scale_step(p, pcs, up);
            } else {
                g = p - 1;
            }
            const double gl = can_32 ? 0.0625 : 0.125;
            if (!prev || b - gl > prev->beat + 1e-6) {
                out.push_back({b - gl, gl * 0.9, g, std::max(1, v - 18)});
                ++counter(rep, "grace");
            }
        } else if (d >= 1.5 && r < rate * 0.9 * std::max(wt, wm) && (orn.count("turn") || orn.count("mordent")) && can_32) {
            if (orn.count("turn") && (phrase_end || rng->random() < wt / (wt + wm))) {
                const int up_ = scale_step(p, pcs, true), dn = scale_step(p, pcs, false);
                const double t0 = b + d - 0.5;
                out.push_back({b, d - 0.5, p, v});
                const std::pair<double, int> fig[4] = {{t0, up_}, {t0 + 0.125, p}, {t0 + 0.25, dn}, {t0 + 0.375, p}};
                for (const auto& [t, q] : fig) out.push_back({t, 0.11, q, std::max(1, v - 10)});
                ++counter(rep, "turn");
                continue;
            }
            if (orn.count("mordent")) {
                const int up_ = scale_step(p, pcs, true);
                out.push_back({b, 0.0625, p, v});
                out.push_back({b + 0.0625, 0.0625, up_, std::max(1, v - 12)});
                out.push_back({b + 0.125, d - 0.125, p, v});
                ++counter(rep, "mordent");
                continue;
            }
        } else if (orn.count("trill") && phrase_end && d >= 1.5 && cx >= 0.6 &&
                   r < (0.2 + 0.4 * (cx - 0.6)) * orn_weight(st, "trill") && can_32) {
            const int up_ = scale_step(p, pcs, true);
            const double unit = 0.125;
            double t = b;
            for (int i = 0; t < b + d - unit - 1e-6; t += unit, ++i)
                out.push_back({t, unit * 0.9, i % 2 == 0 ? p : up_, std::max(1, v - (i % 2 == 0 ? 0 : 8))});
            ++counter(rep, "trill");
            continue;
        }
        out.push_back({b, d, p, v});
    }
    std::sort(out.begin(), out.end());
    return {out, rep};
}

std::pair<std::vector<Note>, Report> embellish_chords(const std::vector<Note>& notes, const Profile& pr, double /*bpm*/,
                                                      double cx, const std::vector<double>& chord_starts,
                                                      PyRandom& rng) {
    Report rep = {{"push", 0}, {"approach", 0}, {"ghost_strum", 0}};
    if (cx < 0.35 || notes.empty()) return {notes, rep};
    std::map<double, std::vector<MN>> out_by;   // onset -> notes, each group in its original order
    for (const Note& n : notes) out_by[py::round(n.beat, 4)].push_back({n.beat, n.dur, n.pitch, n.vel});
    std::vector<double> starts;
    for (const auto& kv : out_by) starts.push_back(kv.first);
    std::set<double> cs;
    for (double c : chord_starts) cs.insert(py::round(c, 4));
    const double push_rate = 0.15 + 0.6 * (cx - 0.35);
    auto give_way = [&out_by](double at) {   // notes sounding across `at` end just before it
        for (auto& kv : out_by)
            for (MN& n : kv.second)
                if (n.b < at && at < n.b + n.d) n.d = std::max(0.05, at - n.b - 0.02);
    };
    const bool comping = pr.family == "keys" || pr.family == "plucked" || pr.family == "organ";
    for (double t : starts) {
        if (!cs.count(t) || t <= 0) continue;
        if (rng.random() < push_rate) {
            const double amt = (cx >= 0.75 && rng.random() < 0.5) ? 0.25 : 0.5;
            auto it = out_by.find(t);
            std::vector<MN> grp = it != out_by.end() ? std::move(it->second) : std::vector<MN>{};
            if (it != out_by.end()) out_by.erase(it);
            const double nt = py::round(t - amt, 4);
            give_way(nt);   // the previous chord gives way to the push
            for (MN& n : grp) {
                n.b = nt;
                n.d = n.d + amt;
                n.v = std::min(127, n.v + 6);
            }
            std::vector<MN>& dst = out_by[nt];
            dst.insert(dst.end(), grp.begin(), grp.end());
            ++counter(rep, "push");
        } else if (cx >= 0.7 && comping && rng.random() < 0.25 + 0.4 * (cx - 0.7)) {
            auto it = out_by.find(t);
            const std::vector<MN> grp = it != out_by.end() ? it->second : std::vector<MN>{};
            const double at = py::round(t - 0.5, 4);
            bool taken = false;
            for (const auto& kv : out_by)
                if (std::abs(kv.first - at) < 1e-6) taken = true;
            if (!grp.empty() && !taken) {
                const int shift = rng.random() < 0.6 ? -1 : 1;
                give_way(at);
                std::vector<MN> ap;
                for (const MN& n : grp) ap.push_back({at, 0.45, n.p + shift, std::max(1, n.v - 14)});
                out_by[at] = std::move(ap);
                ++counter(rep, "approach");
            }
        }
    }
    if (pr.family == "plucked" && cx >= 0.6 && pr.has_technique("strum")) {
        std::vector<double> times;
        for (const auto& kv : out_by) times.push_back(kv.first);
        for (size_t i = 0; i < times.size(); ++i) {
            const double t = times[i];
            if (i + 1 >= times.size() || times[i + 1] - t < 0.75) continue;
            const double nxt = times[i + 1];
            const double g = py::round(rng.random() < 0.5 ? t + 0.25 : t + 0.75, 4);
            if (g < nxt - 0.2 && rng.random() < 0.3 + 0.4 * cx) {
                const std::vector<MN> grp = out_by[t];
                std::vector<MN> gh;
                for (size_t j = 0; j < grp.size() && j < 4; ++j)
                    gh.push_back({g, 0.06, grp[j].p, 24 + int(rng.randrange(10))});
                out_by[g] = std::move(gh);
                ++counter(rep, "ghost_strum");
            }
        }
    }
    std::vector<Note> out;
    for (const auto& kv : out_by)
        for (const MN& n : kv.second) out.push_back({n.b, n.d, n.p, n.v});
    std::sort(out.begin(), out.end());
    return {out, rep};
}

std::pair<std::vector<Note>, Report> embellish_bass(const std::vector<Note>& notes, const Profile& pr, double /*bpm*/,
                                                    double cx, const std::vector<double>& chord_starts,
                                                    const RootAt& root_at, const PcsAt& pcs_at, PyRandom& rng,
                                                    const std::vector<double>& phrase_ends) {
    Report rep = {{"approach", 0}, {"ghost", 0}, {"octave", 0}, {"fill", 0}};
    if (cx < 0.35 || notes.empty() || (pr.family != "fretted_bass" && pr.family != "synth")) return {notes, rep};
    std::vector<Note> sorted_in = notes;
    std::sort(sorted_in.begin(), sorted_in.end());
    std::vector<MN> ns;
    for (const Note& n : sorted_in) ns.push_back({n.beat, n.dur, n.pitch, n.vel});
    std::set<double> cs_set;
    for (double c : chord_starts) cs_set.insert(py::round(c, 4));
    std::vector<MN> extra;
    for (double t : cs_set) {
        if (t <= 0) continue;
        if (rng.random() < 0.2 + 0.6 * (cx - 0.35)) {
            const std::optional<int> target = root_at(t);
            std::optional<size_t> last_i;
            for (size_t i = 0; i < ns.size(); ++i)
                if (ns[i].b < t - 1e-6) last_i = i;
            if (!last_i || !target) continue;
            MN& last = ns[*last_i];
            const double at = cx >= 0.6 ? t - 0.25 : t - 0.5;
            if (at <= last.b + 0.05) continue;
            const int q = rng.random() < 0.6 ? *target - 1 : *target + 1;
            last.d = std::max(0.05, std::min(last.d, at - last.b - 0.02));
            extra.push_back({at, (t - at) * 0.9, q, std::max(1, last.v - 6)});
            ++counter(rep, "approach");
        }
    }
    if (pr.family == "fretted_bass" && cx >= 0.5 && pr.has_ornament("ghost")) {
        for (size_t k = 0; k + 1 < ns.size(); ++k) {
            const MN& n = ns[k];
            const double nxt = ns[k + 1].b;
            const double gap = nxt - (n.b + n.d);
            if (gap >= 0.25 && rng.random() < 0.25 + 0.5 * (cx - 0.5)) {
                const double g = n.b + n.d + 0.02;
                const double gq = std::floor((g + 0.25 - 1e-6) / 0.25) * 0.25;
                if (gq < nxt - 0.1) {
                    extra.push_back({gq, 0.08, n.p, 20 + int(rng.randrange(12))});
                    ++counter(rep, "ghost");
                }
            }
        }
    }
    if (pr.has_ornament("octave") && cx >= 0.7) {
        for (MN& n : ns) {
            if (n.d >= 1.0 && rng.random() < 0.18) {
                extra.push_back({n.b + 0.5, 0.2, n.p + 12, std::max(1, n.v - 4)});
                n.d = 0.45;
                ++counter(rep, "octave");
            }
        }
    }
    if (cx >= 0.7 && pr.has_ornament("run")) {
        for (double pe : phrase_ends) {
            const std::optional<int> target = root_at(pe);
            if (!target || rng.random() > 0.5) continue;
            const std::set<int> pcs = pcs_at(pe - 1.0);
            std::vector<MN> run;
            int q = *target + 7 < 60 ? *target + 7 : *target - 5;
            for (int i = 0; i < 4; ++i) {
                run.push_back({pe - 1.0 + 0.25 * i, 0.22, q, 80 + 4 * i});
                q = scale_step(q, pcs, q < *target);
            }
            std::vector<MN> keep;
            for (const MN& n : ns)
                if (!(pe - 1.0 - 1e-6 <= n.b && n.b < pe - 1e-6)) keep.push_back(n);
            ns = std::move(keep);
            for (MN& n : ns)
                if (n.b < pe - 1.0 && pe - 1.0 < n.b + n.d) n.d = std::max(0.05, pe - 1.0 - n.b - 0.02);
            extra.insert(extra.end(), run.begin(), run.end());
            ++counter(rep, "fill");
        }
    }
    std::vector<Note> out;
    for (const MN& n : ns) out.push_back({n.b, n.d, n.p, n.v});
    for (const MN& n : extra) out.push_back({n.b, n.d, n.p, n.v});
    std::sort(out.begin(), out.end());
    return {out, rep};
}

std::pair<std::vector<Note>, Report> embellish_arp(const std::vector<Note>& notes, const Profile& pr, double bpm,
                                                   double cx, PyRandom& rng) {
    Report rep = {{"burst", 0}};
    if (cx < 0.55 || notes.empty()) return {notes, rep};
    static const std::vector<int> beats = {1, 3};
    const double fine = finest(pr, bpm, true);
    std::vector<Note> ns = notes;
    std::sort(ns.begin(), ns.end());
    std::map<long long, std::vector<Note>> bars;
    for (const Note& n : ns) bars[(long long)std::floor(n.beat / 4.0)].push_back(n);
    std::vector<Note> out;
    for (auto& [bar, grp_in] : bars) {
        std::vector<Note> grp = grp_in;
        if (rng.random() < 0.2 + 0.6 * (cx - 0.55) && grp.size() >= 4) {
            const double beat = double(bar * 4 + rng.choice(beats));
            std::vector<Note> inside;
            for (const Note& n : grp)
                if (beat - 1e-6 <= n.beat && n.beat < beat + 1.0 - 1e-6) inside.push_back(n);
            std::vector<Note> by_beat = grp;
            std::stable_sort(by_beat.begin(), by_beat.end(), [](const Note& a, const Note& b) { return a.beat < b.beat; });
            std::vector<int> tones;
            for (size_t i = 0; i < by_beat.size() && i < 4; ++i) tones.push_back(by_beat[i].pitch);
            const double unit = std::max(fine, rng.random() < 0.4 ? 1.0 / 6.0 : 0.125);
            double shortest = 0.0;
            for (size_t i = 0; i < inside.size(); ++i) shortest = i ? std::min(shortest, inside[i].dur) : inside[i].dur;
            if (!inside.empty() && unit < shortest - 1e-6) {
                std::vector<Note> rest;
                for (const Note& n : grp)
                    if (!contains(inside, n)) rest.push_back(n);
                grp = std::move(rest);
                const long long k = (long long)py::round0(1.0 / unit);
                const int v = inside[0].vel;
                for (long long i = 0; i < k; ++i)
                    grp.push_back({beat + double(i) * unit, unit * 0.85, tones[size_t(i) % tones.size()],
                                   std::max(1, v - 6 + (i == 0 ? 6 : 0))});
                ++counter(rep, "burst");
            }
        }
        out.insert(out.end(), grp.begin(), grp.end());
    }
    std::sort(out.begin(), out.end());
    return {out, rep};
}

std::pair<std::vector<Note>, Report> suspend_pad(const std::vector<Note>& notes, double cx, const PcsAt& pcs_at,
                                                 PyRandom& rng) {
    Report rep = {{"suspension", 0}};
    if (cx < 0.6 || notes.empty()) return {notes, rep};
    std::vector<MN> ns;
    for (const Note& n : notes) ns.push_back({n.beat, n.dur, n.pitch, n.vel});
    // groups in order of first appearance (the original's dict order decides the order of the draws)
    std::vector<std::pair<double, std::vector<size_t>>> by;
    std::map<double, size_t> where;
    for (size_t i = 0; i < ns.size(); ++i) {
        const double key = py::round(ns[i].b, 4);
        auto it = where.find(key);
        if (it == where.end()) {
            where[key] = by.size();
            by.push_back({key, {i}});
        } else {
            by[it->second].second.push_back(i);
        }
    }
    std::vector<MN> extra;
    for (const auto& [t, grp] : by) {
        size_t top = grp[0];
        for (size_t i : grp)
            if (ns[i].p > ns[top].p) top = i;
        MN& tn = ns[top];
        if (tn.d >= 3.5 && rng.random() < 0.3 + 0.4 * (cx - 0.6)) {
            const int up = scale_step(tn.p, pcs_at(t), true);
            const double half = tn.d / 2.0;
            extra.push_back({t, half - 0.03, up, tn.v});
            tn.b = t + half;
            tn.d = tn.d - half;
            ++counter(rep, "suspension");
        }
    }
    std::vector<Note> out;
    for (const MN& n : ns) out.push_back({n.b, n.d, n.p, n.v});
    for (const MN& n : extra) out.push_back({n.b, n.d, n.p, n.v});
    std::sort(out.begin(), out.end());
    return {out, rep};
}

// ---------------------------------------------------------------------------------------------------- reports
JsonValue describe(const std::string& pid_or_kind, double bpm) {
    const Profile* pr = find_profile(pid_or_kind);
    if (!pr) {
        const std::string* pid = kind_to_pid(pid_or_kind);
        if (pid) pr = find_profile(*pid);
    }
    if (!pr) throw std::out_of_range("no instrument '" + pid_or_kind + "' (pmg_idioms lists them)");
    JsonValue::Object d = pr->json().as_object();
    JsonValue::Object lad;
    lad["bpm"] = bpm;
    for (const auto& [name, r] : ladder(*pr, bpm))
        lad[name] = r == Rung::Sustained ? JsonValue("sustained") : r == Rung::Burst ? JsonValue("burst") : JsonValue();
    d["ladder_at_bpm"] = std::move(lad);
    std::vector<std::string> kinds;
    for (const auto& [k, v] : kKindProfile)
        if (v == pr->id) kinds.push_back(k);
    std::sort(kinds.begin(), kinds.end());
    JsonValue::Array ka;
    for (const auto& k : kinds) ka.emplace_back(k);
    d["kinds"] = std::move(ka);
    return JsonValue(std::move(d));
}

JsonValue check_score(const JsonValue& score, std::optional<double> bpm_in) {
    double bpm = 120.0;
    if (bpm_in && *bpm_in) bpm = *bpm_in;
    else if (score.has("bpm") && score["bpm"].is_number() && score["bpm"].as_number() != 0.0) bpm = score["bpm"].as_number();
    if (!(bpm > 0.0) || !std::isfinite(bpm)) throw std::invalid_argument("check_score: bpm must be positive");
    constexpr double kTPB = 480.0;
    JsonValue::Object out;
    const JsonValue& band = score["band"];
    const JsonValue& tracks = score["tracks"];
    if (!tracks.is_array()) return JsonValue(std::move(out));
    for (const JsonValue& t : tracks.as_array()) {
        if (!t.is_object()) continue;
        auto truthy = [&t](const char* k) {
            if (!t.has(k)) return false;
            const JsonValue& v = t[k];
            if (v.is_bool()) return v.as_bool();
            if (v.is_number()) return v.as_number() != 0.0;
            if (v.is_string()) return !v.as_string().empty();
            if (v.is_array()) return !v.as_array().empty();
            if (v.is_object()) return !v.as_object().empty();
            return false;
        };
        if (truthy("kit") || (t["channel"].is_number() && t["channel"].as_number() == 9) || !truthy("notes") ||
            truthy("voice"))
            continue;
        const std::string name = t["name"].is_string() ? t["name"].as_string() : std::string();
        std::optional<std::string> kind;
        if (band.is_object() && band.has(name) && band[name].is_object() && band[name]["kind"].is_string())
            kind = band[name]["kind"].as_string();
        std::optional<int> program;
        if (t["program"].is_number()) program = py::to_int(t["program"].as_number());
        const Profile& pr = profile_for(kind, program, name);
        std::vector<Note> notes;
        for (const JsonValue& n : t["notes"].as_array()) {
            if (!n.is_array() || n.as_array().size() < 4) throw std::invalid_argument("check_score: a note is [tick, dur, pitch, vel]");
            notes.push_back({n[size_t(0)].as_number() / kTPB, n[size_t(1)].as_number() / kTPB, int(py::to_ll(n[size_t(2)].as_number(), 1e6)),   // pitch arithmetic stays in range
                             int(py::to_ll(n[size_t(3)].as_number(), 1e6))});
        }
        const auto res = playable(notes, pr, bpm);
        bool any = false;
        JsonValue::Object o;
        o["instrument"] = pr.name;
        for (const auto& [k, v] : res.second)
            if (v) o[k] = v, any = true;
        if (any) out[name] = std::move(o);
    }
    return JsonValue(std::move(out));
}

}  // namespace pmg::perform::idioms
