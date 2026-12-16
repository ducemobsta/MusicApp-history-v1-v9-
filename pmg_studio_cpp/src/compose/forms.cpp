// Port of studio/music/compose/forms.py. Random draws are made in the original's order (see forms.h).
#include "pmg/compose/forms.h"

#include <algorithm>
#include <cctype>
#include <cmath>
#include <limits>

#include "pmg/pymath.h"

namespace pmg::compose::forms {

const std::map<std::string, int> NOTE = {{"c", 0},  {"c#", 1}, {"db", 1}, {"d", 2},   {"d#", 3}, {"eb", 3},
                                         {"e", 4},  {"f", 5},  {"f#", 6}, {"gb", 6},  {"g", 7},  {"g#", 8},
                                         {"ab", 8}, {"a", 9},  {"a#", 10}, {"bb", 10}, {"b", 11}};
const std::array<int, 7> MAJOR = {0, 2, 4, 5, 7, 9, 11};
const std::array<int, 7> MINOR = {0, 2, 3, 5, 7, 8, 10};
const std::map<std::string, int> TEMPO_TERMS = {{"grave", 40},   {"largo", 50},     {"lento", 56},
                                                {"adagio", 66},  {"andante", 84},   {"andantino", 92},
                                                {"moderato", 108}, {"allegretto", 116}, {"allegro", 132},
                                                {"vivace", 152}, {"presto", 176},   {"prestissimo", 200}};
const std::map<std::string, int> DYNAMICS = {{"ppp", 20}, {"pp", 34}, {"p", 50},   {"mp", 64},
                                             {"mf", 78},  {"f", 94},  {"ff", 110}, {"fff", 124}};
const std::vector<std::string> FORMS = {"sonata", "fugue", "serial", "atonal"};
const std::vector<std::string> HARMONIES = {"tertian", "quartal"};
const std::vector<std::string> TONALITIES = {"tonal", "bitonal", "polytonal"};
const std::vector<std::string> ANSWERS = {"tonal", "real"};

namespace {

Cell even(int n, double len) {
    Cell c;
    for (int i = 0; i < n; ++i) c.emplace_back(i * len, len);
    return c;
}

const std::map<std::string, std::vector<Cell>>& cell_table() {
    static const std::map<std::string, std::vector<Cell>> t = {
        {"bold",
         {{{0, 1.5}, {1.5, 0.5}, {2, 1}, {3, 1}},
          {{0, 1}, {1, 0.5}, {1.5, 0.5}, {2, 2}},
          {{0, 0.5}, {0.5, 0.5}, {1, 1}, {2, 1}, {3, 1}},
          {{0, 0.75}, {0.75, 0.25}, {1, 1}, {2, 1.5}, {3.5, 0.5}}}},
        {"lyrical",
         {{{0, 2}, {2, 1}, {3, 1}}, {{0, 1.5}, {1.5, 0.5}, {2, 2}}, {{0, 3}, {3, 1}}, {{0, 1}, {1, 1}, {2, 2}}}},
        {"running",
         {even(16, 0.25), even(8, 0.5),
          {{0, 0.5}, {0.5, 0.25}, {0.75, 0.25}, {1, 0.5}, {1.5, 0.25}, {1.75, 0.25}, {2, 0.5}, {2.5, 0.25},
           {2.75, 0.25}, {3, 1}}}},
    };
    return t;
}

bool has_pc(const std::set<int>& pcs, int p) { return pcs.count(py::mod(p, 12)) > 0; }

// A seeded generator for a Python seed expression that may not fit in 64 bits.
PyRandom rng_for(__int128 seed) {
    PyRandom r;
    r.seed_i128(seed);
    return r;
}

}  // namespace

const std::vector<Cell>& cells(const std::string& character) {
    const auto& t = cell_table();
    auto it = t.find(character);
    if (it == t.end()) throw std::invalid_argument("forms: no rhythm cells for '" + character + "'");
    return it->second;
}

// ---------------------------------------------------------------------------------------------------- Key
Key::Key(int tonic, const std::string& mode) : tonic_(py::mod(tonic, 12)), mode_(mode == "minor" ? "minor" : "major") {}

int Key::off(int deg, bool raised7) const {
    const long long o = py::floordiv(deg, 7);
    const int d = py::mod(deg, 7);
    const int s = scale()[size_t(d)] + ((raised7 && minor() && d == 6) ? 1 : 0);
    return s + 12 * int(o);
}

int Key::pitch(int deg, int ref, bool raised7) const {
    const int base = ref - py::mod(ref - tonic_, 12);
    return base + off(deg, raised7);
}

std::vector<int> Key::chord(int root_deg, bool seventh, bool quartal) const {
    const int rd = py::mod(root_deg, 7);
    const bool raised = rd == 4 || rd == 6;
    if (quartal) {
        const int r = off(root_deg);
        std::vector<int> c = {r, r + 5, r + 10};
        if (seventh) c.push_back(r + 15);
        return c;
    }
    std::vector<int> degs = {root_deg, root_deg + 2, root_deg + 4};
    if (seventh) degs.push_back(root_deg + 6);
    std::vector<int> out;
    for (int d : degs) out.push_back(off(d, raised));
    return out;
}

std::set<int> Key::pcs() const {
    std::set<int> s;
    for (int x : scale()) s.insert((tonic_ + x) % 12);
    return s;
}

Key Key::related(const std::string& kind) const {
    if (kind == "dominant") return Key(tonic_ + 7, mode_);
    if (kind == "relative") return minor() ? Key(tonic_ + 3, "major") : Key(tonic_ + 9, "minor");
    if (kind == "subdominant") return Key(tonic_ + 5, mode_);
    if (kind == "parallel") return Key(tonic_, minor() ? "major" : "minor");
    return *this;
}

std::string Key::name() const {
    static const char* names[] = {"C", "C#", "D", "Eb", "E", "F", "F#", "G", "Ab", "A", "Bb", "B"};
    return std::string(names[tonic_]) + " " + mode_;
}

Key parse_key(const std::string& text_in) {
    // strip + lower; the sharp / flat signs (UTF-8) to # / b; '-' to a space
    std::string t = text_in.empty() ? std::string("C") : text_in;
    auto replace_all = [&t](const std::string& a, const std::string& b) {
        for (size_t p = t.find(a); p != std::string::npos; p = t.find(a, p + b.size())) t.replace(p, a.size(), b);
    };
    replace_all("\xE2\x99\xAF", "#");   // U+266F
    replace_all("\xE2\x99\xAD", "b");   // U+266D
    for (char& c : t) {
        c = char(std::tolower(static_cast<unsigned char>(c)));
        if (c == '-') c = ' ';
    }
    std::vector<std::string> parts;
    std::string cur;
    for (char c : t) {
        if (std::isspace(static_cast<unsigned char>(c))) {
            if (!cur.empty()) parts.push_back(cur), cur.clear();
        } else {
            cur += c;
        }
    }
    if (!cur.empty()) parts.push_back(cur);
    std::string head = parts.empty() ? std::string("c") : parts[0];
    const bool m_suffix = head.size() > 0 && head.back() == 'm' && NOTE.count(head.substr(0, head.size() - 1));
    const bool minor = (parts.size() > 1 && parts[1].rfind("min", 0) == 0) || m_suffix;
    if (m_suffix) head = head.substr(0, head.size() - 1);
    auto it = NOTE.find(head);
    return Key(it == NOTE.end() ? 0 : it->second, minor ? "minor" : "major");
}

// ---------------------------------------------------------------------------------------------------- Piece
bool PNote::operator<(const PNote& o) const {
    if (beat != o.beat) return beat < o.beat;
    if (dur != o.dur) return dur < o.dur;
    if (pitch != o.pitch) return pitch < o.pitch;
    return role < o.role;
}
bool PNote::operator==(const PNote& o) const {
    return beat == o.beat && dur == o.dur && pitch == o.pitch && role == o.role;
}

std::string Section::str(const std::string& k) const {
    auto it = extra.find(k);
    return (it != extra.end() && it->second.is_string()) ? it->second.as_string() : std::string();
}

JsonValue Section::json() const {
    JsonValue::Object o = extra;
    o["name"] = name;
    o["bar"] = bar;
    o["bars"] = bars;
    o["key"] = key;
    o["dynamic"] = dynamic;
    o["character"] = character;
    return JsonValue(std::move(o));
}

bool ChordSpan::operator<(const ChordSpan& o) const {
    if (beat != o.beat) return beat < o.beat;
    if (span != o.span) return span < o.span;
    if (key != o.key) return key < o.key;
    return pcs < o.pcs;
}

Piece::Piece(std::string form_, Key key_, double bpm_, int meter_)
    : form(std::move(form_)), key(std::move(key_)), bpm(bpm_), meter(meter_) {}

void Piece::add(const std::string& hand, double beat, double dur, int pitch, const std::string& role) {
    PNote n{py::round(beat, 4), py::round(std::max(0.05, dur), 4), pitch, role};
    (hand == "rh" ? rh : lh).push_back(std::move(n));
}

Section& Piece::section(const std::string& name, int bar, int nbars, const Key& k, const std::string& dyn,
                        const std::string& character) {
    Section s;
    s.name = name;
    s.bar = bar;
    s.bars = nbars;
    s.key = k.name();
    s.dynamic = dyn;
    s.character = character;
    sections.push_back(std::move(s));
    bars = std::max(bars, bar + nbars);
    return sections.back();
}

JsonValue Piece::json() const {
    auto notes = [](const std::vector<PNote>& v) {
        JsonValue::Array a;
        a.reserve(v.size());
        for (const PNote& n : v) {
            JsonValue::Array row;
            row.emplace_back(n.beat);
            row.emplace_back(n.dur);
            row.emplace_back(n.pitch);
            row.emplace_back(n.role);
            a.emplace_back(std::move(row));
        }
        return a;
    };
    JsonValue::Object o;
    o["form"] = form;
    o["key"] = key.name();
    o["bpm"] = bpm;
    o["meter"] = meter;
    o["bars"] = bars;
    o["rh"] = notes(rh);
    o["lh"] = notes(lh);
    JsonValue::Array secs;
    for (const Section& s : sections) secs.push_back(s.json());
    o["sections"] = std::move(secs);
    JsonValue::Array ch;
    for (const ChordSpan& c : chords) {
        JsonValue::Array row, pcs;
        for (int p : c.pcs) pcs.emplace_back(p);
        row.emplace_back(c.beat);
        row.emplace_back(c.span);
        row.emplace_back(c.key);
        row.emplace_back(std::move(pcs));
        ch.emplace_back(std::move(row));
    }
    o["chords"] = std::move(ch);
    return JsonValue(std::move(o));
}

// ---------------------------------------------------------------------------------------------------- lines
int near_pc(const std::vector<int>& pcs_abs, double target, int lo, int hi) {
    std::optional<int> best;
    double bd = 1e9;
    for (int p = lo; p <= hi; ++p) {
        const int pc = py::mod(p, 12);
        if (std::find(pcs_abs.begin(), pcs_abs.end(), pc) != pcs_abs.end() && std::abs(p - target) < bd) {
            best = p;
            bd = std::abs(p - target);
        }
    }
    return best ? *best : int(py::round0(target));
}

static int step_in(const std::set<int>& pcs, int p, bool up) {
    int q = p + (up ? 1 : -1);
    while (!has_pc(pcs, q)) q += up ? 1 : -1;
    return q;
}

int step(const Key& key, int p, bool up) { return step_in(key.pcs(), p, up); }

int melody_bar(Piece& piece, const Key& key, int bar, const std::vector<int>& chord, const Cell& cell, int prev,
               double rise, PyRandom& rng, int lo, int hi, std::optional<int> end_on, const std::string& role) {
    std::set<int> cpcs;
    for (int c : chord) cpcs.insert(py::mod(key.tonic() + c, 12));
    const std::vector<int> cpcs_list(cpcs.begin(), cpcs.end());
    const std::set<int> kpcs = key.pcs();
    int p = prev;
    for (size_t i = 0; i < cell.size(); ++i) {
        const double on = cell[i].first, du = cell[i].second;
        const double ron = py::round0(on);
        const bool strong = std::abs(on - ron) < 1e-6 && (int(ron) == 0 || int(ron) == 2);
        const bool last = i + 1 == cell.size();
        if (last && end_on) {
            p = near_pc({py::mod(*end_on, 12)}, p, lo, hi);
        } else if (strong || du >= 1.0) {
            const double jitter = rng.uniform(-1.5, 1.5);
            int q = near_pc(cpcs_list, p + rise * 2.5 + jitter, lo, hi);
            if (q == p) {   // a tune moves: the next chord tone the way it is going
                const bool up = (lo < p && p < hi) ? rise >= 0 : p <= lo;
                q = p + (up ? 1 : -1);
                while (!has_pc(cpcs, q) && lo <= q && q <= hi) q += up ? 1 : -1;
                q = (lo <= q && q <= hi) ? q : p;
            }
            p = q;
        } else {
            const bool up = rng.random() < 0.75 ? rise > 0 : rise <= 0;
            p = step_in(kpcs, p, up);
            if (!(lo <= p && p <= hi)) p = step_in(kpcs, p, !up);
        }
        piece.add("rh", bar * piece.meter + on, du, p, role);
    }
    return p;
}

void bass_pattern(Piece& piece, const Key& key, double beat, double span, const std::vector<int>& chord,
                  const std::string& style, int ref, std::optional<int> bass_off) {
    if (chord.empty()) throw std::invalid_argument("bass_pattern: empty chord");
    int root = key.pitch(0, ref) + (bass_off ? *bass_off : chord[0]);
    while (root > ref + 7) root -= 12;
    while (root < ref - 7) root += 12;
    std::vector<int> tones;
    for (int c : chord) tones.push_back(root + py::mod(c - chord[0], 12));
    std::sort(tones.begin(), tones.end());
    const int third = tones.size() > 1 ? tones[1] + (tones[1] - root < 3 ? 12 : 0) : root + 4;
    const int fifth = tones.size() > 2 ? tones[2] : root + 7;
    const double end = beat + span;
    if (style == "alberti" || style == "broken") {
        const bool alb = style == "alberti";
        const int top = alb ? third : (third + 12 - root <= 16 ? third + 12 : third);
        const int seq[4] = {root, fifth, top, fifth};
        const double unit = 0.5;
        double t = beat;
        for (int k = 0; t < end - 1e-6; t += unit, ++k)
            piece.add("lh", t, unit * (alb ? 0.95 : 1.9), seq[k % 4], k % 4 == 0 ? "bass" : "inner");
    } else if (style == "stride") {
        for (double t = beat; t < end - 1e-6; t += 1.0) {
            const bool on_beat = py::mod((long long)py::round0(t - beat), 2LL) == 0;
            if (on_beat) {
                piece.add("lh", t, 0.9, root - 12 >= 28 ? root - 12 : root, "bass");
            } else {
                for (size_t j = 0; j < std::min<size_t>(3, tones.size()); ++j)
                    piece.add("lh", t, 0.6, tones[j] + (tones[j] < root + 3 ? 12 : 0), "chord");
            }
        }
    } else if (style == "tremolo") {
        double t = beat;
        for (int k = 0; t < end - 1e-6; t += 0.125, ++k)
            piece.add("lh", t, 0.12, k % 2 == 0 ? root : root + 12, k % 2 == 0 ? "bass" : "inner");
    } else if (style == "pedal") {
        piece.add("lh", beat, span, root, "bass");
        piece.add("lh", beat, span, root - 12 >= 28 ? root - 12 : root + 12, "bass");
    } else {   // block: the chord on each beat
        for (double t = beat; t < end - 1e-6; t += 1.0) {
            piece.add("lh", t, 0.9, root, "bass");
            for (size_t j = 1; j < std::min<size_t>(3, tones.size()); ++j) piece.add("lh", t, 0.9, tones[j], "chord");
        }
    }
    ChordSpan cs;
    cs.beat = py::round(beat, 4);
    cs.span = py::round(span, 4);
    cs.key = key.name();
    for (int c : chord) cs.pcs.push_back(py::mod(key.tonic() + c, 12));
    piece.chords.push_back(std::move(cs));
}

// ---------------------------------------------------------------------------------------------------- sonata
namespace {

struct PlanChord {
    int on, root;
    bool seventh;
};

const Cell kHalves = {{0, 2}, {2, 2}};

// An 8-bar period: antecedent to a half cadence, consequent to a perfect one; the motif returns in bars 3 and 5.
Cell theme(Piece& piece, const Key& key, int bar0, const std::string& character, PyRandom& rng,
           const Cell* motif_in, bool quartal, const std::string& lh, int lo = 62, int hi = 86) {
    static const std::vector<std::vector<PlanChord>> plan = {
        {{0, 0, false}}, {{0, 4, false}}, {{0, 1, false}, {2, 3, false}}, {{0, 4, false}},
        {{0, 0, false}}, {{0, 3, false}, {2, 1, false}}, {{0, 0, false}, {2, 4, true}}, {{0, 0, false}}};
    const std::vector<Cell>& cs = cells(character);
    const Cell motif = (motif_in && !motif_in->empty()) ? *motif_in : rng.choice(cs);
    int prev = key.pitch(4, int(py::floordiv(lo + hi, 2)));
    static const double rises[8] = {0.6, 0.2, 0.5, -0.4, 0.6, 0.1, -0.5, -0.6};
    for (int i = 0; i < 8; ++i) {
        const int bar = bar0 + i;
        Cell cell;
        if (i == 0 || i == 2 || i == 4) cell = motif;
        else if (i == 3 || i == 7) cell = kHalves;
        else cell = rng.choice(cs);
        if (i == 7) cell = {{0, 1}, {1, 1}, {2, 2}};
        const std::vector<PlanChord>& chords = plan[size_t(i)];
        const std::vector<int> ch = key.chord(chords[0].root, chords[0].seventh, quartal);
        std::optional<int> end_on;
        if (i == 3) end_on = key.tonic() + key.off(1);   // the half cadence: the 2nd degree over V
        if (i == 7) end_on = key.tonic();                 // the perfect cadence
        prev = melody_bar(piece, key, bar, ch, cell, prev, rises[i], rng, lo, hi, end_on);
        for (size_t j = 0; j < chords.size(); ++j) {
            const int on = chords[j].on;
            const int span = (j + 1 < chords.size() ? chords[j + 1].on : piece.meter) - on;
            const std::vector<int> chord = key.chord(chords[j].root, chords[j].seventh, quartal);
            bass_pattern(piece, key, bar * piece.meter + on, span, chord,
                         (i == 7 && j + 1 == chords.size()) ? std::string("block") : lh);
        }
    }
    return motif;
}

void transition(Piece& piece, const Key& old, const Key& nw, int bar0, PyRandom& rng, bool quartal, bool modulate) {
    const Key& k = modulate ? nw : old;
    static const int roots[4] = {3, 1, 4, 4};
    int prev = k.pitch(2, 74);
    for (int i = 0; i < 4; ++i) {
        const std::vector<int> ch = k.chord(roots[i], i == 3, quartal);
        const Cell cell = i < 3 ? cells("running")[0] : kHalves;
        prev = melody_bar(piece, k, bar0 + i, ch, cell, prev, i < 2 ? 0.5 : -0.3, rng, 62, 90,
                          i == 3 ? std::optional<int>(k.tonic() + k.off(1)) : std::nullopt, "run");
        bass_pattern(piece, k, (bar0 + i) * piece.meter, piece.meter, ch, "broken");
    }
}

void closing(Piece& piece, const Key& key, int bar0, PyRandom& rng, bool quartal, int bars = 4) {
    static const int plan_all[4] = {0, 3, 4, 0};
    const int n = std::clamp(bars, 0, 4);
    int prev = key.pitch(2, 76);
    for (int i = 0; i < n; ++i) {
        const int root = plan_all[i];
        const std::vector<int> ch = key.chord(root, root == 4, quartal);
        const Cell cell = i < bars - 1 ? cells("bold")[1] : Cell{{0, 4}};
        prev = melody_bar(piece, key, bar0 + i, ch, cell, prev, i < 2 ? 0.2 : -0.4, rng, 62, 86,
                          i == bars - 1 ? std::optional<int>(key.tonic()) : std::nullopt);
        bass_pattern(piece, key, (bar0 + i) * piece.meter, piece.meter, ch, i == bars - 1 ? "block" : "broken");
    }
}

}  // namespace

Piece sonata(const Key& key, double bpm, int64_t seed, const std::string& harmony, const std::string& tonality) {
    PyRandom rng = rng_for(__int128(seed) * 7919 + 17);
    const bool q = harmony == "quartal";
    const bool bi = tonality == "bitonal" || tonality == "polytonal";
    const bool poly = tonality == "polytonal";
    Piece pc("sonata", key, bpm);
    const Key k2 = key.related(key.minor() ? "relative" : "dominant");
    // exposition
    pc.section("first theme", 0, 8, key, "f", "bold");
    const Cell motif_a = theme(pc, key, 0, "bold", rng, nullptr, q, "alberti");
    pc.section("transition", 8, 4, k2, "cresc", "running");
    transition(pc, key, k2, 8, rng, q, true);
    pc.section("second theme", 12, 8, k2, "p", "lyrical").extra["articulation"] = "legato";
    const Cell motif_b = theme(pc, k2, 12, "lyrical", rng, nullptr, q, "broken");
    pc.section("closing", 20, 4, k2, "f", "bold");
    closing(pc, k2, 20, rng, q);
    // development: the first theme's motif sequenced through other keys, then a dominant pedal home
    const std::vector<Key> dev_keys = {k2.related("relative"), key.related("subdominant"), Key(key.tonic() + 2, "minor"),
                                       key};
    {
        Section& s = pc.section("development", 24, 12, dev_keys[0], "mf", "stormy");
        s.extra["bitonal"] = bi;
        s.extra["polytonal"] = poly;
    }
    for (int i = 0; i < 3; ++i) {
        const Key& k = dev_keys[size_t(i)];
        for (int j = 0; j < 2; ++j) {
            const int bar = 24 + i * 2 + j;
            const int root = j == 0 ? 0 : 4;
            const std::vector<int> ch = k.chord(root, j == 1, q);
            const int shift = bi ? 6 : 0;   // the right hand a tritone away
            const Key k_rh(k.tonic() + shift, k.mode());
            melody_bar(pc, k_rh, bar, k_rh.chord(root, false, q), motif_a, k_rh.pitch(4, 72), 0.5 - j, rng);
            if (poly) {   // a third key in the middle
                const Key k3(k.tonic() + 4, k.mode());
                std::vector<int> pcs;
                for (int c : k3.chord(root)) pcs.push_back(py::mod(k3.tonic() + c, 12));
                for (const auto& [on, du] : kHalves) pc.add("rh", bar * 4 + on, du, near_pc(pcs, 64, 58, 70), "inner");
            }
            bass_pattern(pc, k, bar * 4, 4, ch, i == 2 ? "tremolo" : "broken");
        }
    }
    pc.section("retransition", 30, 6, key, "cresc", "stormy").extra["pedal_point"] = "dominant";
    for (int i = 0; i < 6; ++i) {   // the dominant pedal, then home
        const int bar = 30 + i;
        const std::vector<int> ch = key.chord(4, i >= 3, q);
        melody_bar(pc, key, bar, ch, i < 4 ? cells("running")[1] : kHalves, key.pitch(4, 70) + i, i < 4 ? 0.6 : -0.5,
                   rng, 62, 86, std::nullopt, "run");
        bass_pattern(pc, key, bar * 4, 4, ch, i < 4 ? "tremolo" : "pedal", 48, key.off(4));
    }
    // recapitulation: both themes in the tonic (the first theme re-seeded, as the original does)
    pc.section("first theme (recapitulation)", 36, 8, key, "f", "bold");
    {
        PyRandom again = rng_for(__int128(seed) * 7919 + 17);
        theme(pc, key, 36, "bold", again, &motif_a, q, "alberti");
    }
    pc.section("transition (recapitulation)", 44, 4, key, "cresc", "running");
    transition(pc, key, key, 44, rng, q, false);
    pc.section("second theme (recapitulation)", 48, 8, key, "p", "lyrical").extra["articulation"] = "legato";
    theme(pc, key, 48, "lyrical", rng, &motif_b, q, "broken");
    pc.section("closing (recapitulation)", 56, 4, key, "f", "bold");
    closing(pc, key, 56, rng, q);
    pc.section("coda", 60, 6, key, "ff", "bold").extra["ending"] = "rit";
    static const int coda_roots[6] = {0, 3, 0, 4, 4, 0};
    for (int i = 0; i < 6; ++i) {
        const int bar = 60 + i;
        const std::vector<int> ch = key.chord(coda_roots[i], i == 4, q);
        const Cell cell = i < 4 ? Cell{{0, 1}, {1, 1}, {2, 1}, {3, 1}} : Cell{{0, 4}};
        melody_bar(pc, key, bar, ch, cell, key.pitch(0, 76), i < 3 ? 0.3 : -0.3, rng, 62, 86,
                   i == 5 ? std::optional<int>(key.tonic()) : std::nullopt);
        bass_pattern(pc, key, bar * 4, 4, ch, i >= 4 ? "block" : "broken");
    }
    return pc;
}

// ---------------------------------------------------------------------------------------------------- fugue
std::vector<Entry> subject(const Key& /*key*/, PyRandom& rng, int bars) {
    static const std::vector<int> starts = {0, 0, 4};
    static const std::vector<std::vector<double>> rhythms = {{1, 0.5, 0.5, 1, 1, 0.5, 0.5, 0.5, 0.5, 2},
                                                             {1.5, 0.5, 1, 1, 0.5, 0.5, 0.5, 0.5, 1, 1},
                                                             {1, 1, 0.5, 0.5, 0.5, 0.5, 1, 0.5, 0.5, 1, 1}};
    static const std::vector<int> leaps = {3, 4, -3};
    const int start = rng.choice(starts);
    std::vector<double> rhythm = rng.choice(rhythms);
    if (bars != 2)
        for (double& r : rhythm) r = r * bars / 2.0;
    std::vector<int> degs = {start};
    const std::vector<int> moves = {rng.choice(leaps), -1, -1, 1, 2, -1, -1, -1, 1, -1, -1, 1};
    for (size_t i = 0; i + 1 < rhythm.size() && i < moves.size(); ++i) degs.push_back(degs.back() + moves[i]);
    // the last note: the nearest tonic, 2nd or 3rd to where the line has got to (ties to the lower)
    const int before = degs[degs.size() - 2];
    int best = 0;
    bool have = false;
    for (int x = -7; x < 12; ++x) {
        const int m = py::mod(x, 7);
        if (m > 2) continue;
        if (!have || std::abs(x - before) < std::abs(best - before) ||
            (std::abs(x - before) == std::abs(best - before) && x < best)) {
            best = x;
            have = true;
        }
    }
    degs.back() = best;
    std::vector<Entry> out;
    double t = 0.0;
    for (size_t i = 0; i < degs.size() && i < rhythm.size(); ++i) {
        out.push_back({py::round(t, 4), py::round(rhythm[i], 4), degs[i]});
        t += rhythm[i];
    }
    return out;
}

std::vector<Entry> answer(const std::vector<Entry>& sub, const Key& key, const std::string& kind) {
    std::vector<Entry> out;
    if (kind == "real") {
        for (const Entry& e : sub) out.push_back({e.beat, e.dur, key.off(e.value) + 7});
        return out;
    }
    const Key dom = key.related("dominant");
    for (size_t i = 0; i < sub.size(); ++i) {
        const Entry& e = sub[i];
        const int g = e.value;
        if (i == 0 && py::mod(g, 7) == 4) out.push_back({e.beat, e.dur, key.off(g) + 5});   // dominant -> tonic
        else if (i == 0 && py::mod(g, 7) == 0) out.push_back({e.beat, e.dur, key.off(g) + 7});
        else out.push_back({e.beat, e.dur, py::mod(dom.tonic() - key.tonic(), 12) + dom.off(g)});
    }
    return out;
}

std::vector<Entry> countersubject(const std::vector<Entry>& ans, const Key& /*key*/, PyRandom& rng) {
    static const std::vector<int> below = {-3, -4, -8, -9};   // a third or a sixth below
    static const std::vector<int> moves = {-2, -1, 1, 2};
    std::vector<Entry> out;
    std::optional<int> prev_ans;
    for (const Entry& e : ans) {
        int iv = rng.choice(below);
        if (prev_ans && e.value > *prev_ans) iv -= rng.random() < 0.5 ? 1 : 0;
        if (e.dur >= 1.0) {   // it moves while the subject holds
            out.push_back({e.beat, e.dur / 2, e.value + iv});
            out.push_back({e.beat + e.dur / 2, e.dur / 2, e.value + iv + rng.choice(moves)});
        } else {
            out.push_back({e.beat, e.dur, e.value + iv});
        }
        prev_ans = e.value;
    }
    return out;
}

Piece fugue(const Key& key, double bpm, int64_t seed, const std::string& answer_kind, const std::string& harmony) {
    PyRandom rng = rng_for(__int128(seed) * 104729 + 3);
    const bool q = harmony == "quartal";
    Piece pc("fugue", key, bpm);
    const std::vector<Entry> sub = subject(key, rng);
    std::vector<Entry> sub_off;
    for (const Entry& e : sub) sub_off.push_back({e.beat, e.dur, key.off(e.value)});
    const std::vector<Entry> ans = answer(sub, key, answer_kind);
    const std::vector<Entry> cs = countersubject(ans, key, rng);
    const int alto = 60, sop = 72, bass = 48;

    auto put = [&pc](const std::string& hand, const std::vector<Entry>& line, int bar, int ref, const std::string& role,
                     int tonic) {
        const int base = ref - py::mod(ref - tonic, 12);
        for (const Entry& e : line) pc.add(hand, bar * 4 + e.beat, e.dur, base + e.value, role);
    };
    auto shifted = [](const std::vector<Entry>& line, int by) {
        std::vector<Entry> out = line;
        for (Entry& e : out) e.value += by;
        return out;
    };
    const int T = key.tonic();

    pc.section("exposition", 0, 6, key, "mf", "contrapuntal").extra["answer"] = answer_kind;
    put("rh", sub_off, 0, alto, "melody", T);                   // alto: the subject
    put("rh", ans, 2, sop, "melody", T);                        // soprano: the answer
    put("rh", shifted(cs, -12), 2, alto + 12, "inner", T);      // alto: the countersubject
    put("lh", sub_off, 4, bass, "melody", T);                   // bass: the subject again
    put("rh", shifted(cs, -7), 4, sop, "inner", T);             // soprano: the countersubject
    pc.section("episode", 6, 4, key, "mp", "sequence");
    const std::vector<Entry> head(sub_off.begin(), sub_off.begin() + std::min<size_t>(4, sub_off.size()));
    for (int i = 0; i < 4; ++i) {   // the head in sequence, a step down each bar
        put("rh", shifted(head, -2 * i), 6 + i, sop, "melody", T);
        bass_pattern(pc, key, (6 + i) * 4, 4, key.chord(py::mod(4 - i, 7), false, q), "broken");
    }
    const Key rel = key.related("relative");
    pc.section("middle entry", 10, 4, rel, "mf", "contrapuntal");
    std::vector<Entry> sub_rel;
    for (const Entry& e : sub) sub_rel.push_back({e.beat, e.dur, rel.off(e.value)});
    put("rh", sub_rel, 10, sop, "melody", rel.tonic());
    put("lh", shifted(countersubject(sub_rel, rel, rng), -12), 10, bass + 12, "inner", rel.tonic());
    for (int i = 0; i < 2; ++i) {
        bass_pattern(pc, rel, (12 + i) * 4, 4, rel.chord(i % 2 == 0 ? 0 : 4, false, q), "broken");
        put("rh", shifted(head, -2 * i), 12 + i, sop, "melody", rel.tonic());
    }
    pc.section("stretto", 14, 3, key, "f", "contrapuntal").extra["stretto"] = true;
    put("lh", sub_off, 14, bass, "melody", T);   // bass enters, the soprano a bar after it
    put("rh", ans, 15, sop, "melody", T);
    pc.section("pedal point", 17, 2, key, "cresc", "contrapuntal").extra["pedal_point"] = "tonic";
    pc.add("lh", 17 * 4, 8, key.pitch(0, bass), "bass");   // the tonic held under the last entry
    put("rh", sub_off, 17, sop, "melody", T);
    {
        Section& s = pc.section("final cadence", 19, 2, key, "f", "bold");
        s.extra["ending"] = "rit";
        s.extra["picardy"] = key.minor();
    }
    for (int i = 0; i < 2; ++i) {
        const int root = i == 0 ? 4 : 0;
        const Key k = (i == 0 || !key.minor()) ? key : key.related("parallel");   // a Picardy third
        const std::vector<int> ch = k.chord(root, i == 0, q);
        const int bar = 19 + i;
        bass_pattern(pc, k, bar * 4, 4, ch, i == 0 ? "block" : "pedal");
        for (size_t j = 1; j < ch.size(); ++j) pc.add("rh", bar * 4, i ? 4 : 3.5, k.pitch(0, 67) + py::mod(ch[j], 12), "chord");
        pc.add("rh", bar * 4, 4, k.pitch(0, 72) + py::mod(ch[0], 12) + (i ? 12 : 0), "melody");
    }
    pc.bars = 21;
    return pc;
}

// ---------------------------------------------------------------------------------------------------- serial
std::vector<int> tone_row(int64_t seed) {
    PyRandom rng = rng_for(__int128(seed) * 31337 + 1);
    static const std::vector<std::pair<int, int>> triads = {{4, 7}, {3, 7}, {3, 8}, {4, 9}, {5, 9}, {5, 8}};
    for (;;) {
        std::vector<int> row(12);
        for (int i = 0; i < 12; ++i) row[size_t(i)] = i;
        rng.shuffle(row);
        int x = py::mod(row[1] - row[0], 12), y = py::mod(row[2] - row[0], 12);
        if (x > y) std::swap(x, y);
        if (std::find(triads.begin(), triads.end(), std::make_pair(x, y)) == triads.end()) return row;
    }
}

std::map<std::string, std::vector<int>> row_forms(const std::vector<int>& row) {
    std::vector<int> i0;
    for (int p : row) i0.push_back(py::mod(2 * row.at(0) - p, 12));
    return {{"P0", row},
            {"I0", i0},
            {"R0", std::vector<int>(row.rbegin(), row.rend())},
            {"RI0", std::vector<int>(i0.rbegin(), i0.rend())}};
}

Piece serial(double bpm, int64_t seed, bool atonal_free) {
    PyRandom rng = rng_for(__int128(seed) * 65537 + 9);
    const std::vector<int> row = tone_row(seed);
    const auto forms = row_forms(row);
    Piece pc(atonal_free ? "atonal" : "serial", Key(row[0], "major"), bpm);
    static const char* order[4] = {"P0", "R0", "I0", "RI0"};
    static const char* dyns[4] = {"p", "f", "pp", "ff"};
    std::vector<int> chromatic(12);
    for (int i = 0; i < 12; ++i) chromatic[size_t(i)] = i;
    static const std::vector<std::vector<double>> rhythms = {{1, 0.5, 0.5, 1, 1, 1.5, 0.5, 1, 1, 2, 1, 2},
                                                             {0.5, 0.5, 0.5, 0.5, 1, 1, 2, 1, 1, 1, 2, 4}};
    static const std::vector<int> octaves = {60, 72, 84, 60};
    for (int ph = 0; ph < 4; ++ph) {
        const std::string name = order[ph];
        const std::vector<int> line = atonal_free ? rng.sample(chromatic, 12) : forms.at(name);
        {
            Section& s = pc.section("phrase " + std::to_string(ph + 1) + " (" + (atonal_free ? std::string("free") : name) + ")",
                                    ph * 4, 4, pc.key, dyns[ph], "atonal");
            JsonValue::Array r;
            for (int p : line) r.emplace_back(p);
            s.extra["row"] = std::move(r);
        }
        const std::vector<double>& rhythm = rng.choice(rhythms);
        double t = ph * 16.0;
        for (size_t i = 0; i < line.size() && i < rhythm.size(); ++i) {
            const int octave = rng.choice(octaves);
            pc.add("rh", t, rhythm[i] * 0.9, octave + line[i], "melody");
            t += rhythm[i];
        }
        const std::vector<int> chords_src =
            atonal_free ? rng.sample(chromatic, 12) : forms.at((name == "P0" || name == "R0") ? "I0" : "P0");
        for (int j = 0; j < 4; ++j) {
            const int a = chords_src[size_t(j * 3)];
            const int base = 36 + a;   // one hand: the trichord inside an octave
            for (int k = 0; k < 3; ++k)
                pc.add("lh", ph * 16 + j * 4, 3.6, base + py::mod(chords_src[size_t(j * 3 + k)] - a, 12), "chord");
        }
    }
    pc.bars = 16;
    return pc;
}

Piece make(const std::string& form, const Key& key, double bpm, int64_t seed, const std::string& harmony,
           const std::string& tonality, const std::string& answer_kind) {
    if (form == "sonata") return sonata(key, bpm, seed, harmony, tonality);
    if (form == "fugue") return fugue(key, bpm, seed, answer_kind, harmony);
    if (form == "serial" || form == "atonal") return serial(bpm, seed, form == "atonal");
    throw std::invalid_argument("form: sonata, fugue, serial, atonal");
}

}  // namespace pmg::compose::forms
