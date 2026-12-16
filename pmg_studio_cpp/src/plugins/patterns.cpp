// Harmony and pattern tools (port of pmg_dsp/patterns.py).
#include "pmg/plugins/patterns.h"
#include "pmg/plugins/shared.h"

#include <algorithm>
#include <cmath>
#include <regex>
#include <set>

namespace pmg::dsp {

const std::vector<std::pair<std::string, std::vector<int>>> CHORDS = {
    {"", {0, 4, 7}}, {"m", {0, 3, 7}}, {"dim", {0, 3, 6}}, {"aug", {0, 4, 8}}, {"sus2", {0, 2, 7}},
    {"sus4", {0, 5, 7}}, {"5", {0, 7}}, {"6", {0, 4, 7, 9}}, {"m6", {0, 3, 7, 9}}, {"7", {0, 4, 7, 10}},
    {"maj7", {0, 4, 7, 11}}, {"m7", {0, 3, 7, 10}}, {"mmaj7", {0, 3, 7, 11}}, {"m7b5", {0, 3, 6, 10}},
    {"dim7", {0, 3, 6, 9}}, {"9", {0, 4, 7, 10, 14}}, {"maj9", {0, 4, 7, 11, 14}}, {"m9", {0, 3, 7, 10, 14}},
    {"add9", {0, 4, 7, 14}}, {"madd9", {0, 3, 7, 14}}, {"11", {0, 7, 10, 14, 17}}, {"m11", {0, 3, 7, 10, 14, 17}},
    {"13", {0, 4, 10, 14, 21}}, {"7#9", {0, 4, 7, 10, 15}}, {"7b9", {0, 4, 7, 10, 13}}, {"7sus4", {0, 5, 7, 10}},
    {"6/9", {0, 4, 7, 9, 14}},
};
const std::vector<std::string> MINORISH = {"m", "dim", "m6", "m7", "mmaj7", "m7b5", "dim7", "m9", "madd9", "m11"};
const std::map<std::string, SigInfo> SIGS = {
    {"4/4", {4.0, {4}}},       {"3/4", {3.0, {3}}},       {"6/8", {3.0, {3, 3}}},
    {"5/4", {5.0, {3, 2}}},    {"7/8", {3.5, {2, 2, 3}}}, {"12/8", {6.0, {3, 3, 3, 3}}},
    {"2/4", {2.0, {2}}},       {"9/8", {4.5, {3, 3, 3}}}, {"5/8", {2.5, {3, 2}}}};
const std::map<std::string, double> RATES = {{"1/2", 2.0},         {"1/4", 1.0},  {"1/4t", 2.0 / 3.0},
                                             {"1/8", 0.5},         {"1/8t", 1.0 / 3.0}, {"1/16", 0.25},
                                             {"1/16t", 1.0 / 6.0}, {"1/32", 0.125}};
const std::vector<std::string> ARP_MODES = {"up",    "down",  "updown", "downup", "converge", "diverge",
                                            "thumb", "pinky", "random", "walk",   "chord"};

namespace {

int note_pc(char c) {
    switch (std::toupper(static_cast<unsigned char>(c))) {
        case 'C': return 0; case 'D': return 2; case 'E': return 4; case 'F': return 5;
        case 'G': return 7; case 'A': return 9; case 'B': return 11;
    }
    return 0;
}
int acc(const std::string& a) { return a == "#" ? 1 : (a == "b" ? -1 : 0); }
int pmod(int a, int m) { return ((a % m) + m) % m; }

std::string replace_all(std::string s, const std::string& from, const std::string& to) {
    size_t i = 0;
    while ((i = s.find(from, i)) != std::string::npos) {
        s.replace(i, from.size(), to);
        i += to.size();
    }
    return s;
}

const std::vector<int>& scale_of(const std::string& s) {
    auto it = SCALES.find(s);
    return it == SCALES.end() ? SCALES.at("major") : it->second;
}

std::string chord_kind_list() {
    std::string s;
    for (const auto& [k, _] : CHORDS) s += (s.empty() ? "" : ", ") + (k.empty() ? std::string("major") : k);
    return s;
}

}  // namespace

const std::vector<int>& chord_intervals(const std::string& kind) {
    for (const auto& [k, v] : CHORDS)
        if (k == kind) return v;
    return CHORDS[0].second;
}
bool has_chord_kind(const std::string& kind) {
    return std::any_of(CHORDS.begin(), CHORDS.end(), [&](const auto& c) { return c.first == kind; });
}

std::vector<int> Chord::pcs() const {
    std::vector<int> v;
    for (int i : chord_intervals(kind)) v.push_back(pmod(root + i, 12));
    return v;
}
bool Chord::minor() const { return std::find(MINORISH.begin(), MINORISH.end(), kind) != MINORISH.end(); }
std::string Chord::name() const {
    std::string s = NOTE_NAMES[size_t(pmod(root, 12))] + kind;
    if (bass >= 0 && bass != root) s += "/" + NOTE_NAMES[size_t(pmod(bass, 12))];
    return s;
}
std::vector<int> Chord::tones(int lo, int hi) const {
    const auto p = pcs();
    const std::set<int> ps(p.begin(), p.end());
    std::vector<int> v;
    for (int m = lo; m <= hi; ++m)
        if (ps.count(pmod(m, 12))) v.push_back(m);
    return v;
}

Chord Song::chord_at(double beat) const {
    const Chord* best = nullptr;
    for (const auto& c : chords) {
        if (c.start <= beat + 1e-6) best = &c;
        else break;
    }
    if (best) return *best;
    return Chord{0.0, beats(), tonic, scale_minor(scale) ? "m" : "", -1};
}
std::vector<int> Song::scale_pcs() const {
    std::vector<int> v;
    for (int i : scale_of(scale)) v.push_back(pmod(tonic + i, 12));
    return v;
}
double Song::energy_at(double beat) const {
    const double bar = beat / beats_per_bar;
    for (const auto& s : sections)
        if (s.start_bar <= bar && bar < s.start_bar + s.bars) return s.energy;
    return 0.6;
}

bool scale_minor(const std::string& scale) {
    const auto& s = scale_of(scale);
    return std::find(s.begin(), s.end(), 3) != s.end();
}

std::pair<int, std::string> parse_key(const std::string& text_in) {
    static const std::regex re("\\s*([A-Ga-g])([#b]?)\\s*(.*)\\s*");
    const std::string text = text_in.empty() ? "C" : text_in;
    std::smatch m;
    if (!std::regex_match(text, m, re))
        throw PluginError("key '" + text.substr(0, 20) + "': a note name like C, F#m, Bb or 'D dorian'");
    const int pc = pmod(note_pc(m[1].str()[0]) + acc(m[2].str()), 12);
    std::string rest = replace_all(lower(trim(m[3].str())), " ", "_");
    if (rest.empty() || rest == "maj" || rest == "major") return {pc, "major"};
    if (rest == "m" || rest == "min" || rest == "minor") return {pc, "minor"};
    if (SCALES.count(rest)) return {pc, rest};
    std::string all;
    for (const auto& [k, _] : SCALES) all += (all.empty() ? "" : ", ") + k;
    throw PluginError("key '" + text + "': scale '" + rest + "' is not one of " + all);
}

ChordTok parse_chord(const std::string& tok_in) {
    static const std::regex re("([A-G])([#b]?)([^/]*)(?:/([A-G])([#b]?))?");
    const std::string tok = trim(tok_in);
    std::smatch m;
    if (!std::regex_match(tok, m, re)) throw PluginError("chord '" + tok.substr(0, 16) + "': like Am, F#m7, Bbmaj9, C/E");
    ChordTok c;
    c.root = pmod(note_pc(m[1].str()[0]) + acc(m[2].str()), 12);
    std::string kind = m[3].str();
    kind = replace_all(kind, "min", "m");
    kind = replace_all(kind, "M7", "maj7");
    kind = replace_all(kind, "Maj", "maj");
    kind = replace_all(kind, "\xC2\xB0", "dim");   // degree sign
    kind = replace_all(kind, "\xC3\xB8", "m7b5");  // o-slash
    kind = replace_all(kind, "+", "aug");
    if (!has_chord_kind(kind))
        throw PluginError("chord '" + tok.substr(0, 16) + "': kind '" + kind.substr(0, 10) + "' is not one of " +
                          chord_kind_list());
    c.kind = kind;
    c.bass = m[4].matched && m[4].length() ? pmod(note_pc(m[4].str()[0]) + acc(m[5].str()), 12) : -1;
    return c;
}

ChordTok roman_chord(const std::string& tok_in, int tonic, const std::string& scale) {
    static const std::regex re("([#b]?)([ivIV]+)(.*)");
    static const std::map<std::string, int> ROMAN = {{"i", 0}, {"ii", 1}, {"iii", 2}, {"iv", 3},
                                                      {"v", 4}, {"vi", 5}, {"vii", 6}};
    const std::string tok = trim(tok_in);
    std::smatch m;
    if (!std::regex_match(tok, m, re) || !ROMAN.count(lower(m[2].str())))
        throw PluginError("chord '" + tok.substr(0, 16) + "': a roman numeral like i, IV, bVII, ii7, V7");
    const int deg = ROMAN.at(lower(m[2].str()));
    const auto& major_scale = SCALES.at("major");
    const std::vector<int>* ref = &scale_of(scale);
    if (ref->size() != 7) ref = scale_minor(scale) ? &SCALES.at("minor") : &major_scale;
    const std::string a = m[1].str();
    const int semis = pmod(a.empty() ? (*ref)[size_t(deg)] : major_scale[size_t(deg)] + acc(a), 12);
    std::string kind = m[3].str();
    const std::string numeral = m[2].str();
    const bool upper = std::all_of(numeral.begin(), numeral.end(), [](char c) { return std::isupper((unsigned char)c); });
    static const std::map<std::string, std::string> TO_MINOR = {{"", "m"},   {"7", "m7"}, {"9", "m9"},
                                                                {"11", "m11"}, {"6", "m6"}, {"add9", "madd9"}};
    if (!upper && TO_MINOR.count(kind)) kind = TO_MINOR.at(kind);
    if (!has_chord_kind(kind)) throw PluginError("chord '" + tok.substr(0, 16) + "': kind '" + kind.substr(0, 10) + "' is not known");
    return {pmod(tonic + semis, 12), kind, -1};
}

std::vector<std::vector<ChordTok>> parse_progression(const std::string& text, int tonic, const std::string& scale) {
    static const std::regex roman_start("^[#b]?[ivIV]");
    std::vector<std::vector<ChordTok>> bars;
    std::string cur;
    std::vector<std::string> toks;
    for (char ch : trim(text) + " ") {
        if (std::isspace(static_cast<unsigned char>(ch)) || ch == '|') {
            if (!cur.empty()) toks.push_back(cur);
            cur.clear();
        } else {
            cur += ch;
        }
    }
    for (const auto& bar : toks) {
        std::vector<ChordTok> row;
        size_t a = 0;
        while (a <= bar.size()) {
            size_t b = bar.find(',', a);
            if (b == std::string::npos) b = bar.size();
            const std::string tok = bar.substr(a, b - a);
            if (!tok.empty())
                row.push_back(std::regex_search(tok, roman_start) ? roman_chord(tok, tonic, scale) : parse_chord(tok));
            a = b + 1;
        }
        if (!row.empty()) {
            if (row.size() > 4) row.resize(4);
            bars.push_back(row);
        }
        if (bars.size() >= 64) break;
    }
    if (bars.empty()) throw PluginError("give chords: 'Am F C G' or 'i VI III VII'");
    return bars;
}

Song song_from_progression(const std::string& prog, const std::string& key, double bpm, int bars,
                           const std::string& sig, const std::vector<double>* kicks,
                           std::optional<std::pair<int, std::string>> key_pc) {
    const auto [tonic, scale] = key_pc ? *key_pc : parse_key(key);
    auto si = SIGS.find(sig);
    if (si == SIGS.end()) {
        std::string all;
        for (const auto& [k, _] : SIGS) all += (all.empty() ? "" : ", ") + k;
        throw PluginError("time signature '" + sig + "' is not one of " + all);
    }
    const double bpb = si->second.beats;
    const auto rows = parse_progression(prog, tonic, scale);
    const int nb = std::min(MAX_BARS, bars > 0 ? bars : int(rows.size()));
    Song s;
    s.bpm = bpm; s.beats_per_bar = bpb; s.bars = nb; s.tonic = tonic; s.scale = scale;
    for (int b = 0; b < nb; ++b) {
        const auto& row = rows[size_t(b) % rows.size()];
        const double d = bpb / double(row.size());
        for (size_t i = 0; i < row.size(); ++i)
            s.chords.push_back({b * bpb + double(i) * d, d, row[i].root, row[i].kind, row[i].bass});
    }
    if (kicks) {
        s.kicks = *kicks;
    } else {
        for (int b = 0; b < nb; ++b) {
            s.kicks.push_back(b * bpb);
            if (bpb >= 4) s.kicks.push_back(b * bpb + 2.5);
        }
    }
    std::sort(s.kicks.begin(), s.kicks.end());
    for (int b = 0; b < nb; ++b) {
        if (bpb >= 4) { s.snares.push_back(b * bpb + 1.0); s.snares.push_back(b * bpb + 3.0); }
        else s.snares.push_back(b * bpb + bpb - 1.0);
    }
    return s;
}

std::pair<int, std::string> estimate_chord(const std::vector<double>& weights, int bass_pc,
                                           const std::vector<int>& scale_pcs) {
    static const std::vector<std::pair<std::string, std::vector<int>>> TEMPLATES = {
        {"", {0, 4, 7}}, {"m", {0, 3, 7}}, {"dim", {0, 3, 6}}, {"sus4", {0, 5, 7}}, {"7", {0, 4, 7, 10}},
        {"maj7", {0, 4, 7, 11}}, {"m7", {0, 3, 7, 10}}, {"m7b5", {0, 3, 6, 10}}};
    double tot = 0.0;
    for (size_t i = 0; i < 12 && i < weights.size(); ++i) tot += weights[i];
    if (!(tot > 0)) return {bass_pc >= 0 ? bass_pc : -1, ""};
    double w[12] = {};
    for (size_t i = 0; i < 12 && i < weights.size(); ++i) w[i] = weights[i] / tot;
    const std::set<int> in_key(scale_pcs.begin(), scale_pcs.end());
    double best_s = -1e9;
    int best_r = 0;
    std::string best_k;
    for (int root = 0; root < 12; ++root)
        for (const auto& [kind, ivs] : TEMPLATES) {
            std::vector<int> pcs;
            for (int i : ivs) pcs.push_back((root + i) % 12);
            double cover = 0.0;
            for (int pc : pcs) cover += w[pc];
            int miss = 0;
            for (size_t k = 0; k < 3; ++k) miss += w[pcs[k]] < 0.03;
            double score = cover - 0.12 * miss - 0.05 * (double(ivs.size()) - 3);
            if (root == bass_pc) score += 0.22;
            if (std::all_of(pcs.begin(), pcs.end(), [&](int pc) { return in_key.count(pc) > 0; })) score += 0.06;
            if (ivs.size() == 4 && w[pcs[3]] < 0.08) score -= 0.2;
            if (score > best_s) { best_s = score; best_r = root; best_k = kind; }
        }
    return {best_r, best_k};
}

Song song_from_parts(const std::vector<PartNotes>& parts, double bpm, int bars_in, int tonic, const std::string& scale,
                     double beats_per_bar, const std::vector<Section>* sections, int per_bar) {
    const int bars = std::max(1, std::min(MAX_BARS, bars_in));
    const int pb = std::max(1, per_bar);
    const double seg = beats_per_bar / pb;
    const int nseg = bars * pb;
    std::vector<std::vector<double>> W(size_t(nseg), std::vector<double>(12, 0.0));
    std::vector<std::pair<int, double>> low(size_t(nseg), {-1, 1e9});
    std::vector<double> kicks, snares;
    const std::map<std::string, double> role_w = {{"bass", 2.0}, {"comp", 1.0}, {"pad", 1.0}, {"arp", 0.7},
                                                  {"lead", 0.45}};
    for (const auto& part : parts) {
        if (part.role == "drums") {
            for (const auto& n : part.notes) {
                if (n.pitch == 35 || n.pitch == 36) kicks.push_back(n.t);
                else if (n.pitch == 38 || n.pitch == 40 || n.pitch == 39 || n.pitch == 37) snares.push_back(n.t);
            }
            continue;
        }
        auto rit = role_w.find(part.role);
        const double rw = rit == role_w.end() ? 0.6 : rit->second;
        for (const auto& n : part.notes) {
            const double a = n.t, b = n.t + std::max(0.05, n.d);
            const int s0 = int(std::floor(a / seg));
            const int s1 = int(std::min(double(nseg - 1), std::floor((b - 1e-6) / seg)));
            for (int s = std::max(0, s0); s <= s1; ++s) {
                const double ov = std::min(b, (s + 1) * seg) - std::max(a, s * seg);
                if (ov <= 0) continue;
                W[size_t(s)][size_t(pmod(n.pitch, 12))] += ov * rw * (0.5 + n.vel / 254.0);
                if ((part.role == "bass" || n.pitch < 52) && ov > 0.2 && n.pitch < low[size_t(s)].second)
                    low[size_t(s)] = {pmod(n.pitch, 12), double(n.pitch)};
            }
        }
    }
    std::vector<int> sc;
    for (int i : scale_of(scale)) sc.push_back(pmod(tonic + i, 12));
    Song song;
    song.bpm = bpm; song.beats_per_bar = beats_per_bar; song.bars = bars; song.tonic = tonic; song.scale = scale;
    std::pair<int, std::string> last = {tonic, scale_minor(scale) ? "m" : ""};
    for (int s = 0; s < nseg; ++s) {
        auto [root, kind] = estimate_chord(W[size_t(s)], low[size_t(s)].first, sc);
        if (root < 0) { root = last.first; kind = last.second; }
        last = {root, kind};
        auto& ch = song.chords;
        if (!ch.empty() && ch.back().root == root && ch.back().kind == kind &&
            std::fmod(s * seg, beats_per_bar) > 1e-6)
            ch.back().dur += seg;
        else
            ch.push_back({s * seg, seg, root, kind, -1});
    }
    std::sort(kicks.begin(), kicks.end());
    kicks.erase(std::unique(kicks.begin(), kicks.end()), kicks.end());
    std::sort(snares.begin(), snares.end());
    snares.erase(std::unique(snares.begin(), snares.end()), snares.end());
    song.kicks = kicks;
    song.snares = snares;
    if (sections) song.sections = *sections;
    return song;
}

std::pair<int, std::string> detect_tonic(const std::vector<PartNotes>& parts) {
    Vec h(12, 0.0);
    for (const auto& part : parts) {
        if (part.role == "drums") continue;
        for (const auto& n : part.notes) h[size_t(pmod(n.pitch, 12))] += std::max(0.05, n.d);
    }
    double s = 0.0;
    for (double v : h) s += v;
    if (s <= 0) return {0, "major"};
    for (auto& v : h) v /= s;
    const auto k = analysis::estimate_key(h);
    return {k.tonic, k.mode};
}

double swing_time(double t, double amount, double grid) {
    if (amount <= 0) return t;
    const long k = std::lround(t / grid);
    if (std::fabs(t - k * grid) > 1e-6 || k % 2 == 0) return t;
    return t + grid * amount / 3.0;
}

std::pair<int, std::vector<double>> accents(const std::string& sig, double steps_per_beat) {
    auto it = SIGS.find(sig);
    const SigInfo& si = it == SIGS.end() ? SIGS.at("4/4") : it->second;
    const int cycle = std::max(1, int(std::lround(si.beats * steps_per_beat)));
    std::vector<double> w(size_t(cycle), 0.0);
    int gsum = 0;
    for (int g : si.groups) gsum += g;
    const double unit = cycle / double(gsum);
    double pos = 0.0;
    for (size_t gi = 0; gi < si.groups.size(); ++gi) {
        const int g = si.groups[gi];
        const long i = std::lround(pos);   // Python round(): banker's; positions here are whole or .5-free in practice
        if (i < cycle) w[size_t(i)] = gi == 0 ? 1.0 : 0.7;
        for (int k = 1; k < g; ++k) {
            const long j = std::lround(pos + k * unit);
            if (j < cycle) w[size_t(j)] = std::max(w[size_t(j)], 0.3);
        }
        pos += g * unit;
    }
    return {cycle, w};
}

std::vector<int> scale_between(int a, int b, const std::vector<int>& pcs) {
    const int lo = std::min(a, b), hi = std::max(a, b);
    std::vector<int> v;
    for (int m = lo + 1; m < hi; ++m)
        if (std::find(pcs.begin(), pcs.end(), pmod(m, 12)) != pcs.end()) v.push_back(m);
    return v;
}

int nearest_tone(double pitch, const std::vector<int>& pcs, int lo, int hi) {
    int best = int(std::lround(pitch));
    double bd = 99.0;
    for (int m = std::max(lo, int(pitch) - 7); m <= std::min(hi, int(pitch) + 8); ++m)
        if (std::find(pcs.begin(), pcs.end(), pmod(m, 12)) != pcs.end() && std::fabs(m - pitch) < bd) {
            best = m;
            bd = std::fabs(m - pitch);
        }
    return std::min(hi, std::max(lo, best));
}

namespace {
std::vector<int> arp_order(const std::string& mode, int n, int steps, Rng& rng) {
    if (n <= 0) return {};
    if (n == 1) return std::vector<int>(size_t(steps), 0);
    std::vector<int> up(static_cast<size_t>(n));
    for (int i = 0; i < n; ++i) up[size_t(i)] = i;
    std::vector<int> seq;
    if (mode == "up") {
        seq = up;
    } else if (mode == "down") {
        seq.assign(up.rbegin(), up.rend());
    } else if (mode == "updown") {
        seq = up;
        for (int i = n - 2; i >= 1; --i) seq.push_back(i);
    } else if (mode == "downup") {
        seq.assign(up.rbegin(), up.rend());
        for (int i = 1; i <= n - 2; ++i) seq.push_back(i);
    } else if (mode == "converge" || mode == "diverge") {
        for (int i = 0; i < n; ++i) seq.push_back(i % 2 == 0 ? up[size_t(i / 2)] : up[size_t(n - 1 - i / 2)]);
        if (mode == "diverge") std::reverse(seq.begin(), seq.end());
    } else if (mode == "thumb") {
        for (int i = 1; i < n; ++i) { seq.push_back(0); seq.push_back(i); }
    } else if (mode == "pinky") {
        for (int i = 0; i < n - 1; ++i) { seq.push_back(i); seq.push_back(n - 1); }
    } else if (mode == "walk") {
        static const std::vector<int> moves = {-1, 1, 1, -1, 2, -2};
        int i = int(rng.integers(0, n));
        for (int k = 0; k < steps; ++k) {
            seq.push_back(i);
            i = std::min(n - 1, std::max(0, i + rng.choice(moves)));
        }
        return seq;
    } else {   // random
        for (int k = 0; k < steps; ++k) seq.push_back(int(rng.integers(0, n)));
        return seq;
    }
    std::vector<int> out(static_cast<size_t>(steps));
    for (int i = 0; i < steps; ++i) out[size_t(i)] = seq[size_t(i) % seq.size()];
    return out;
}
}  // namespace

std::vector<NoteEv> arpeggiate(const std::vector<HeldChord>& chords, const ArpOptions& o) {
    if (std::find(ARP_MODES.begin(), ARP_MODES.end(), o.mode) == ARP_MODES.end() || !RATES.count(o.rate))
        throw PluginError("arpeggio: unknown mode or rate");
    const double step = RATES.at(o.rate);
    Rng rng(static_cast<uint64_t>(o.seed));
    const auto [cycle, acc_w] = accents(o.sig, 1.0 / step);
    const double cx = clip(o.complexity, 0.0, 1.0);
    std::vector<NoteEv> out;
    long gstep = 0;
    for (const auto& ch : chords) {
        std::set<int> bs(ch.pitches.begin(), ch.pitches.end());
        const std::vector<int> base(bs.begin(), bs.end());
        if (base.empty()) continue;
        std::vector<int> pool;
        for (int oc = 0; oc < std::max(1, std::min(4, o.octaves)); ++oc)
            for (int p : base) pool.push_back(p + 12 * oc);
        pool.erase(std::remove_if(pool.begin(), pool.end(), [](int p) { return p > 120; }), pool.end());
        while (!pool.empty() && pool[0] < o.lo - 12)
            for (auto& p : pool) p += 12;
        if (o.scale_pcs && cx > 0.25 && pool.size() > 1) {   // passing tones from the scale
            std::vector<int> ext;
            for (size_t i = 0; i + 1 < pool.size(); ++i) {
                ext.push_back(pool[i]);
                const auto mid = scale_between(pool[i], pool[i + 1], *o.scale_pcs);
                if (!mid.empty() && rng.random() < (cx - 0.25) * 1.1) ext.push_back(mid[mid.size() / 2]);
            }
            ext.push_back(pool.back());
            pool = ext;
        }
        const int nsteps = int(std::lround(ch.dur / step));
        if (nsteps <= 0) continue;
        const std::vector<int> order =
            o.mode == "chord" ? std::vector<int>(size_t(nsteps), 0) : arp_order(o.mode, int(pool.size()), nsteps, rng);
        int k = 0;
        while (k < nsteps) {
            const long cyc_i = (o.retrig ? k : gstep) % cycle;
            const double w = acc_w[size_t(cyc_i)];
            const double t = ch.start + k * step;
            if (o.end && t >= *o.end) break;
            int length = 1;
            if (cx > 0 && w < 0.5 && rng.random() < 0.28 * cx) {   // a rest on a weak step
                ++k;
                ++gstep;
                continue;
            }
            if (cx > 0.2 && k + 1 < nsteps && rng.random() < 0.2 * cx) length = 2;   // a tie
            const int v = int(clip(o.vel * (1.0 - o.accent * 0.45 * (1.0 - w)) + double(rng.integers(-4, 5)), 1, 127));
            const double ts = step <= 0.5 ? swing_time(t, o.swing, step) : t;
            const double d = step * length * o.gate;
            if (o.mode == "chord") {
                for (int p : base) out.push_back({ts, d, p, v});
            } else {
                int p = pool[size_t(order[size_t(k)])];
                if (cx > 0.35 && rng.random() < 0.18 * cx) p = p + 12 <= o.hi ? p + 12 : p - 12;   // an octave leap
                if (cx > 0.7 && w < 0.4 && length == 1 && rng.random() < 0.22 * cx) {             // a ratchet
                    out.push_back({ts, step * 0.45, p, v});
                    out.push_back({ts + step * 0.5, step * 0.4, p, std::max(1, v - 14)});
                } else {
                    out.push_back({ts, d, std::min(o.hi + 12, std::max(0, p)), v});
                }
            }
            k += length;
            gstep += length;
        }
    }
    return out;
}

std::vector<ChordEvent> chord_events(const std::vector<NoteEv>& notes_in, double, double window) {
    std::vector<NoteEv> notes = notes_in;
    std::stable_sort(notes.begin(), notes.end(), [](const NoteEv& a, const NoteEv& b) {
        return a.t != b.t ? a.t < b.t : a.pitch < b.pitch;
    });
    std::vector<ChordEvent> evs;
    std::optional<ChordEvent> cur;
    for (const auto& n : notes) {
        if (cur && n.t - cur->start <= window) {
            cur->dur = std::max(cur->dur, n.t + n.d - cur->start);
            cur->pitches.push_back(n.pitch);
            cur->vel = std::max(cur->vel, n.vel);
        } else {
            if (cur) evs.push_back(*cur);
            cur = ChordEvent{n.t, n.d, {n.pitch}, n.vel};
        }
    }
    if (cur) evs.push_back(*cur);
    return evs;
}

}  // namespace pmg::dsp
