// The note writers: CHORDSMITH (chords and voicings), ARPSMITH (arpeggios for any sound), GROOVESMITH (bass grooves)
// and RIFFSMITH (lead guitar riffs for Cantador) (port of pmg_dsp/plugins/smiths.py).
//
// A writer is a Generator: make(song, p, ctx) reads a Song -- the key, the chord under every beat, where the kick
// lands -- and returns the notes of one part. Everything is seeded: the same seed writes the same notes.
#include "pmg/plugins/kit.h"
#include "pmg/plugins/patterns.h"
#include "pmg/plugins/shared.h"

#include <numeric>
#include <set>

namespace pmg::dsp {

// (in a major key, in a minor key) as roman numerals
const std::vector<std::pair<std::string, std::pair<std::string, std::string>>> SMITH_PROGRESSIONS = {
    {"pop", {"I V vi IV", "i bVI bIII bVII"}},
    {"soul", {"Imaj7 iii7 IVmaj7 V7", "i7 iv7 bVII7 bIIImaj7"}},
    {"neo_soul", {"IVmaj7 iii7 ii7 Imaj7", "i9 bVImaj7 iv9 v7"}},
    {"gospel", {"I IV I,vi ii7,V7", "i iv i,bVI iim7b5,V7"}},
    {"ballad", {"I vi IV V", "i bVI iv V7"}},
    {"trap", {"vi IV vi V", "i bVI i bVII"}},
    {"latin", {"vi V IV III", "i bVII bVI V"}},
    {"jazz_251", {"ii7 V7 Imaj7 vi7", "iim7b5 V7 i7 bVImaj7"}},
    {"sad", {"vi IV I V", "i bVI bIII v"}},
    {"epic", {"I V vi iii IV I IV V", "i bVII bVI bVII i bIII bVI V"}},
    {"horror", {"i bII i bVI", "i bII i bVI"}},
    {"funk", {"I7 I7 IV7 I7", "i7 i7 iv7 i7"}},
};

// A stand-alone Song from a named progression (or chord text) in a key.
Song progression_song(const std::string& prog, int tonic, const std::string& scale, double bpm, int bars,
                      const std::string& sig) {
    std::string text = prog;
    for (const auto& [k, v] : SMITH_PROGRESSIONS)
        if (k == prog) text = scale_minor(scale) ? v.second : v.first;
    return song_from_progression(text, "", bpm, bars, sig, nullptr, std::make_pair(tonic, scale));
}

namespace {

using namespace kit;

const std::map<std::string, std::pair<int, int>> REGISTERS = {{"low", {40, 60}}, {"mid", {48, 70}}, {"high", {57, 82}}};

double meanv(const std::vector<int>& v) {
    return v.empty() ? 0.0 : double(std::accumulate(v.begin(), v.end(), 0LL)) / double(v.size());
}

size_t wchoice(Rng& rng, const std::vector<double>& w) {
    const double tot = std::accumulate(w.begin(), w.end(), 0.0);
    double r = rng.random() * tot;
    for (size_t i = 0; i < w.size(); ++i) {
        r -= w[i];
        if (r < 0) return i;
    }
    return w.size() - 1;
}

bool contains(const std::vector<int>& v, int x) { return std::find(v.begin(), v.end(), x) != v.end(); }

// Intervals of a chord with more or less colour: triad -> 7th -> 9th -> 11th / 13th (inside the key if it can).
std::vector<int> colour(const Chord& ch, double color, const std::set<int>& scale_pcs) {
    std::vector<int> ivs = chord_intervals(ch.kind);
    const bool has7 = contains(ivs, 10) || contains(ivs, 11);
    const int third = contains(ivs, 3) ? 3 : 4;
    if (color >= 0.25 && !has7 && ivs.size() == 3)
        ivs.push_back(scale_pcs.count((ch.root + 11) % 12) && third == 4 ? 11 : 10);
    if (color >= 0.6 && !contains(ivs, 14) && !contains(ivs, 13) && !contains(ivs, 15))
        ivs.push_back(scale_pcs.count((ch.root + 2) % 12) || third == 4 ? 14 : 13);
    if (color >= 0.85) ivs.push_back(third == 3 ? 17 : 21);
    return ivs;
}

int floordiv12(int x) { return x >= 0 ? x / 12 : -((-x + 11) / 12); }

std::vector<int> voice_chord(const Chord& ch, double color, const std::string& voicing, int centre,
                             const std::vector<int>* prev, const std::set<int>& scale_pcs) {
    std::vector<int> ivs = colour(ch, color, scale_pcs);
    if (voicing == "shell") {
        std::vector<int> v;
        for (int i : ivs)
            if (i == 0 || i == 3 || i == 4 || i == 10 || i == 11) v.push_back(i);
        ivs = v;
    } else if (voicing == "rootless") {
        std::vector<int> v;
        for (int i : ivs)
            if (i != 0) v.push_back(i);
        if (!v.empty()) ivs = v;
    }
    const int base = 12 * floordiv12(centre) + ch.root;
    std::vector<int> best;
    double bd = 1e9;
    const double target = prev && !prev->empty() ? meanv(*prev) : double(centre);
    for (int octv : {-12, 0, 12}) {
        std::vector<int> tones;
        for (int i : ivs) tones.push_back(base + octv + i);
        std::sort(tones.begin(), tones.end());
        for (size_t inv = 0; inv < tones.size(); ++inv) {   // every inversion: the nearest to the last chord wins
            std::vector<int> v(tones.begin() + long(inv), tones.end());
            for (size_t j = 0; j < inv; ++j) v.push_back(tones[j] + 12);
            std::sort(v.begin(), v.end());
            const double m = meanv(v);
            const double d = std::fabs(m - target) + 0.15 * std::fabs(m - centre);
            if (d < bd) { best = v; bd = d; }
        }
    }
    std::vector<int> v = best;
    if (voicing == "open" && v.size() >= 3) {
        std::vector<int> w = {v[v.size() - 2] - 12};
        w.insert(w.end(), v.begin(), v.end() - 2);
        w.push_back(v.back());
        std::sort(w.begin(), w.end());
        v = w;
    } else if (voicing == "spread") {
        v.push_back(ch.root + 12 * (floordiv12(centre) - 2));
        std::sort(v.begin(), v.end());
    } else if (voicing == "gospel") {
        const int low = ch.root + 12 * (floordiv12(centre) - 2);
        v.push_back(low);
        v.push_back(low + 12);
        std::sort(v.begin(), v.end());
    }
    for (auto& x : v) x = std::clamp(x, 24, 108);
    return v;
}

std::set<int> pcs_of(const Song& s) {
    const auto v = s.scale_pcs();
    return std::set<int>(v.begin(), v.end());
}

template <class T>
std::vector<std::string> keys_of(const std::map<std::string, T>& m) {
    std::vector<std::string> v;
    for (const auto& [k, _] : m) v.push_back(k);
    return v;
}

// ============================================================================ ChordSmith
class ChordSmith final : public Generator {
public:
    ChordSmith() {
        name = "chordsmith";
        label = "ChordSmith";
        style = "chord generation tool (progressions, voicings, comping rhythms)";
        description = "writes the chords of a part: follows the song's harmony (or one of 12 progressions), colour "
                      "(triads .. 13ths), voicing (close / open / spread / shell / rootless / gospel) with voice "
                      "leading, 9 comping rhythms, strum, passing chords";
        writes = {"comp", "pad"};
        std::vector<std::string> progs = {"follow"};
        for (const auto& [k, _] : SMITH_PROGRESSIONS) progs.push_back(k);
        params = {
            P_enum("prog", "follow", progs, "PROGRESSION",
                   "follow: the song's own chords; a name: that progression (on its own, outside a song)"),
            P_float("color", 0.4, 0, 1, "", "COLOUR", false, "triads .. 7ths .. 9ths .. 11ths / 13ths"),
            P_enum("voicing", "close", {"close", "open", "spread", "shell", "rootless", "gospel"}, "VOICING"),
            P_int("register", 60, 40, 76, "REGISTER", "the middle of the voicing (MIDI note)"),
            P_enum("rhythm", "hold", {"hold", "halves", "pulse", "ballad", "stabs", "push", "comp", "gospel", "trap"},
                   "RHYTHM"),
            P_float("strum", 0.0, 0, 0.25, "beat", "STRUM", false, "the notes of a chord rolled upward"),
            P_float("passing", 0.0, 0, 1, "", "PASSING", false, "passing chords into the next chord"),
            P_float("swing", 0.0, 0, 1, "", "SWING"),
            P_float("humanize", 0.3, 0, 1, "", "HUMAN"),
            P_int("velocity", 84, 30, 120, "VEL"),
        };
        presets = {
            {"Follow: Held", {}},
            {"Soul Ballad Keys", {{"rhythm", "ballad"}, {"color", 0.65}, {"voicing", "spread"}, {"strum", 0.03},
                                  {"humanize", 0.5}}},
            {"Neo-Soul Rootless", {{"rhythm", "comp"}, {"color", 0.9}, {"voicing", "rootless"}, {"swing", 0.35},
                                   {"register", 62}}},
            {"Gospel Shout", {{"rhythm", "gospel"}, {"color", 0.6}, {"voicing", "gospel"}, {"passing", 0.8},
                              {"velocity", 96}}},
            {"Trap Pad", {{"rhythm", "trap"}, {"color", 0.3}, {"voicing", "open"}, {"register", 64},
                          {"humanize", 0.1}}},
            {"Funk Stabs", {{"rhythm", "stabs"}, {"color", 0.5}, {"voicing", "shell"}, {"register", 64},
                            {"velocity", 100}}},
            {"Pushed Pop", {{"rhythm", "push"}, {"color", 0.25}, {"voicing", "close"}}},
            {"Jazz Comp", {{"rhythm", "comp"}, {"color", 0.8}, {"voicing", "shell"}, {"passing", 0.5},
                           {"swing", 0.5}}},
            {"Guitar Strum", {{"rhythm", "pulse"}, {"strum", 0.12}, {"voicing", "open"}, {"color", 0.2},
                              {"register", 57}}},
        };
    }

    std::vector<Chord> chords_of(const Song& song, const Params& p) const {
        if (p.s("prog") == "follow" || song.chords.empty()) return song.chords;
        return progression_song(p.s("prog"), song.tonic, song.scale, song.bpm, song.bars).chords;
    }

    std::vector<NoteEv> make(const Song& song, const Params& p, RenderCtx& ctx) const override {
        Rng rng = Rng::of({uint64_t(ctx.seed.value_or(0)), 31, 7});
        const auto chords = chords_of(song, p);
        const auto pcs = pcs_of(song);
        std::vector<NoteEv> out;
        std::vector<int> prev;
        bool have_prev = false;
        const double hum = p.f("humanize"), swing = p.f("swing"), strum = p.f("strum");
        auto hit = [&](double t, double d, const std::vector<int>& notes, int vel, std::optional<double> st_o = {}) {
            const double st = st_o.value_or(strum);
            for (size_t i = 0; i < notes.size(); ++i) {
                const double tt = swing_time(t, swing, 0.5) + double(i) * st + (t > 0 ? rng.normal(0, 0.008) * hum : 0.0);
                const double vv = vel + double(rng.integers(-6, 7)) * hum -
                                  (st != 0.0 ? 3.0 * double(notes.size() - 1 - i) : 0.0);
                out.push_back({std::max(0.0, tt), std::max(0.08, d - double(i) * st), notes[i],
                               int(clip(double(int(vv)), 1, 127))});
            }
        };
        const std::string r = p.s("rhythm"), voicing = p.s("voicing");
        const int reg = p.i("register");
        for (size_t ci = 0; ci < chords.size(); ++ci) {
            const Chord& ch = chords[ci];
            const auto v = voice_chord(ch, p.f("color"), voicing, reg, have_prev ? &prev : nullptr, pcs);
            prev = v;
            have_prev = true;
            const double t0 = ch.start, d = ch.dur;
            const int vel = p.i("velocity");
            const std::vector<int> rest(v.begin() + (v.size() > 1 ? 1 : 0), v.end());
            const std::vector<int> rest_or = v.size() > 1 ? rest : v;
            if (r == "hold") {
                hit(t0, d * 0.98, v, vel);
            } else if (r == "halves") {
                for (int k = 0; k < int(std::ceil(d / 2.0)); ++k) hit(t0 + 2 * k, std::min(1.9, d - 2 * k), v, vel - 6 * (k % 2));
            } else if (r == "pulse") {
                for (int k = 0; k < int(std::ceil(d)); ++k) hit(t0 + k, std::min(0.9, d - k), v, vel - 8 * (k % 2));
            } else if (r == "ballad") {   // the left hand lands, the right hand breaks the chord
                hit(t0, d * 0.98, std::vector<int>(v.begin(), v.begin() + 1), vel);
                if (v.size() > 1) hit(t0, std::min(d, 1.4), rest, vel - 6);
                const auto& top = rest_or;
                int k = 0;
                for (double off : {1.5, 2.0, 2.5, 3.0, 3.5}) {
                    if (off < d - 0.2)
                        hit(t0 + off, std::min(1.2, d - off), {top[size_t(k * 2 + int(ci)) % top.size()]}, vel - 14, 0.0);
                    ++k;
                }
            } else if (r == "stabs") {
                for (double off : {0.0, 1.5, 3.0})
                    if (off < d) hit(t0 + off, 0.35, v, off == 0 ? vel : vel - 6);
            } else if (r == "push") {   // the chord arrives an eighth early
                hit(std::max(0.0, t0 - 0.5), std::min(d, 2.9), v, vel);
                if (d > 2.6) hit(t0 + 2.5, d - 2.6, v, vel - 8);
            } else if (r == "comp") {
                const double cells[3][3] = {{0.0, 1.2, 0}, {1.5, 0.9, -6}, {3.5, 0.4, -10}};
                for (const auto& c : cells)
                    if (c[0] < d - 0.1) hit(t0 + c[0], c[1], v, vel + int(c[2]));
            } else if (r == "gospel") {
                hit(t0, std::min(d, 1.9), v, vel);
                for (double off : {2.0, 3.0})
                    if (off < d - 0.1) hit(t0 + off, 0.8, rest_or, vel - 4);
            } else {   // trap: held, re-struck softly late in the bar
                hit(t0, d * 0.98, v, vel);
                if (d > 2.7) hit(t0 + 2.5, d - 2.55, std::vector<int>(v.end() - long(std::min<size_t>(3, v.size())), v.end()), vel - 18);
            }
            if (ci + 1 < chords.size() && p.f("passing") > 0 && d >= 2.0 && chords[ci + 1].root != ch.root &&
                rng.random() < p.f("passing")) {   // a chord that leans into the next one
                const Chord& nxt = chords[ci + 1];
                const size_t kind = wchoice(rng, {0.55, 0.2, 0.25});
                Chord pc;
                if (kind == 0) { pc.root = (nxt.root + 7) % 12; pc.kind = "7"; }
                else if (kind == 1) { pc.root = (nxt.root + 1) % 12; pc.kind = "7"; }
                else { pc.root = (nxt.root + 11) % 12; pc.kind = "dim7"; }
                hit(t0 + d - 0.5, 0.42, voice_chord(pc, 0.3, voicing, reg, &v, pcs), vel - 8);
            }
        }
        return out;
    }
};

// ============================================================================ ArpSmith
class ArpSmith final : public Generator {
public:
    ArpSmith() {
        name = "arpsmith";
        label = "ArpSmith";
        style = "arpeggio maker for SoundFont and DSP sounds";
        description = "writes an arpeggio from the song's chords for any sound (a SoundFont preset or a plugin): 11 "
                      "modes, rate, octaves, gate, swing, a time signature's accent cycle, scale passing notes, "
                      "complexity";
        writes = {"arp", "comp", "lead"};
        params = {
            P_enum("mode", "up", ARP_MODES, "MODE"),
            P_enum("rate", "1/16", keys_of(RATES), "RATE"),
            P_int("octaves", 2, 1, 4, "OCTAVES"),
            P_float("gate", 0.8, 0.1, 1.5, "", "GATE"),
            P_float("swing", 0.0, 0, 1, "", "SWING"),
            P_enum("sig", "4/4", keys_of(SIGS), "TIME SIG", "the accent cycle; an odd one over a 4/4 song turns around the bar"),
            P_enum("scale", "chord", {"chord", "song", "major", "minor", "dorian", "pent_major", "pent_minor", "blues",
                                      "harm_minor"}, "SCALE"),
            P_float("complexity", 0.0, 0, 1, "", "COMPLEX"),
            P_float("accent", 0.5, 0, 1, "", "ACCENT"),
            P_float("color", 0.3, 0, 1, "", "COLOUR", false, "triads .. 7ths .. 9ths in the arpeggio"),
            P_int("register", 60, 36, 84, "REGISTER"),
            P_bool("retrig", true, "RESTART", "the pattern starts again at every chord"),
            P_int("velocity", 92, 30, 120, "VEL"),
        };
        presets = {
            {"Up Sixteenths", {}},
            {"Trance Updown", {{"mode", "updown"}, {"octaves", 3}, {"gate", 0.6}, {"accent", 0.7}}},
            {"Celesta Rain", {{"mode", "down"}, {"rate", "1/16"}, {"octaves", 3}, {"register", 72}, {"gate", 1.2},
                              {"color", 0.6}}},
            {"Thumb Guitar", {{"mode", "thumb"}, {"rate", "1/8"}, {"octaves", 1}, {"register", 52}, {"gate", 1.1},
                              {"color", 0.5}}},
            {"Triplet Harp", {{"mode", "updown"}, {"rate", "1/8t"}, {"octaves", 3}, {"gate", 1.3},
                              {"complexity", 0.3}, {"scale", "song"}}},
            {"Seven-Eight Turnaround", {{"mode", "converge"}, {"sig", "7/8"}, {"retrig", false},
                                        {"complexity", 0.35}, {"accent", 0.8}}},
            {"Six-Eight Lilt", {{"mode", "up"}, {"rate", "1/8"}, {"sig", "6/8"}, {"octaves", 2}, {"accent", 0.8}}},
            {"Complex Glitch", {{"mode", "random"}, {"complexity", 0.9}, {"scale", "song"}, {"gate", 0.5},
                                {"octaves", 3}}},
            {"Chord Pulse", {{"mode", "chord"}, {"rate", "1/8"}, {"gate", 0.5}, {"accent", 0.8}}},
            {"Walking Scale", {{"mode", "walk"}, {"scale", "song"}, {"complexity", 0.5}, {"rate", "1/8"},
                               {"swing", 0.4}}},
        };
    }

    std::vector<NoteEv> make(const Song& song, const Params& p, RenderCtx& ctx) const override {
        const auto pcs = pcs_of(song);
        std::optional<std::vector<int>> sc;
        if (p.s("scale") == "song") sc = std::vector<int>(pcs.begin(), pcs.end());
        else if (p.s("scale") != "chord") {
            std::set<int> s;
            for (int i : SCALES.at(p.s("scale"))) s.insert((song.tonic + i) % 12);
            sc = std::vector<int>(s.begin(), s.end());
        }
        std::vector<HeldChord> held;
        std::vector<int> prev;
        bool have = false;
        for (const auto& ch : song.chords) {
            auto v = voice_chord(ch, p.f("color"), "close", p.i("register"), have ? &prev : nullptr, pcs);
            prev = v;
            have = true;
            held.push_back({ch.start, ch.dur, v});
        }
        ArpOptions o;
        o.mode = p.s("mode");
        o.rate = p.s("rate");
        o.octaves = p.i("octaves");
        o.gate = p.f("gate");
        o.swing = p.f("swing");
        o.sig = p.s("sig");
        o.scale_pcs = sc;
        o.complexity = p.f("complexity");
        o.accent = p.f("accent");
        o.vel = p.i("velocity");
        o.retrig = p.b("retrig");
        o.lo = p.i("register") - 12;
        o.hi = p.i("register") + 12 * p.i("octaves") + 7;
        o.seed = ctx.seed.value_or(0) * 7919 + 3;
        o.end = song.beats();
        return arpeggiate(held, o);
    }
};

// ============================================================================ GrooveSmith
// positions are sixteenths of a 4-beat bar; a weight is how likely a note is there
const std::map<std::string, std::vector<double>> GROOVES = {
    {"stutter", {1., .0, .1, .7, .0, .1, .6, .7, .1, .0, .7, .6, .0, .1, .5, .3}},
    {"space", {1., .0, .0, .0, .0, .0, .3, .2, .0, .0, .8, .0, .0, .0, .6, .1}},
    {"bounce", {1., .0, .0, .2, .0, .0, .4, .0, .1, .0, .6, .2, .0, .0, .4, .2}},
    {"pocket", {1., .0, .2, .3, .0, .1, .5, .2, .6, .0, .3, .3, .0, .1, .4, .3}},
};

class GrooveSmith final : public Generator {
public:
    GrooveSmith() {
        name = "groovesmith";
        label = "GrooveSmith";
        style = "bass groove creator (syncopated club-R&B styles: stutter / space, 808 bounce, pocket, bossa, walking)";
        description = "writes a bass line that grooves: stutter (double-time 16th stabs and octave pops around the "
                      "backbeat), space (few staccato notes, big gaps, a pickup into the one), 808 bounce (long "
                      "sliding notes on the kick), pocket, bossa, walking; kick lock, syncopation, slides, ghost "
                      "notes, fills";
        writes = {"bass", "sub"};
        params = {
            P_enum("style", "stutter", {"stutter", "space", "bounce", "pocket", "bossa", "walking"}, "STYLE"),
            P_float("density", 0.5, 0, 1, "", "DENSITY"),
            P_float("syncopation", 0.5, 0, 1, "", "SYNCOP"),
            P_float("kick_lock", 0.6, 0, 1, "", "KICK LOCK", false, "how much the line follows the song's kick"),
            P_float("octave_pops", 0.4, 0, 1, "", "OCT POPS"),
            P_float("slides", 0.3, 0, 1, "", "SLIDES", false, "notes tied into the next (a glide on a mono bass)"),
            P_float("ghosts", 0.2, 0, 1, "", "GHOSTS"),
            P_float("staccato", 0.6, 0, 1, "", "STACCATO"),
            P_float("approach", 0.5, 0, 1, "", "APPROACH", false, "a leading note into the next chord"),
            P_float("variation", 0.4, 0, 1, "", "FILLS", false, "how much every 4th bar changes"),
            P_float("swing", 0.0, 0, 1, "", "SWING"),
            P_int("register", 36, 28, 52, "REGISTER"),
            P_int("velocity", 100, 40, 124, "VEL"),
        };
        presets = {
            {"Stutter Funk", {}},
            {"Space Funk", {{"style", "space"}, {"density", 0.4}, {"staccato", 0.85}, {"octave_pops", 0.3},
                            {"slides", 0.1}, {"approach", 0.8}}},
            {"808 Bounce", {{"style", "bounce"}, {"slides", 0.6}, {"staccato", 0.1}, {"density", 0.5},
                            {"kick_lock", 0.9}, {"register", 33}, {"ghosts", 0.0}}},
            {"Pocket R&B", {{"style", "pocket"}, {"density", 0.5}, {"staccato", 0.35}, {"ghosts", 0.4},
                            {"swing", 0.25}}},
            {"Cry River Stabs", {{"style", "stutter"}, {"density", 0.65}, {"syncopation", 0.75}, {"staccato", 0.8},
                                 {"octave_pops", 0.6}, {"kick_lock", 0.4}, {"variation", 0.6}}},
            {"Minimal Thump", {{"style", "space"}, {"density", 0.2}, {"staccato", 0.7}, {"octave_pops", 0.0},
                               {"approach", 0.3}, {"variation", 0.2}}},
            {"Bossa Nights", {{"style", "bossa"}, {"staccato", 0.3}, {"slides", 0.0}, {"register", 40}}},
            {"Walking Upright", {{"style", "walking"}, {"swing", 0.55}, {"staccato", 0.2}, {"register", 40},
                                 {"approach", 0.9}}},
            {"Drill Slides", {{"style", "bounce"}, {"slides", 0.9}, {"octave_pops", 0.7}, {"density", 0.7},
                              {"staccato", 0.0}, {"register", 33}}},
        };
    }

    std::vector<NoteEv> make(const Song& song, const Params& p, RenderCtx& ctx) const override {
        Rng rng = Rng::of({uint64_t(ctx.seed.value_or(0)), 53, 11});
        const double bpb = song.beats_per_bar;
        const int steps = std::max(1, int(std::lround(bpb * 4)));
        std::vector<NoteEv> out;
        const int lo = p.i("register") - 5;
        const int vel0 = p.i("velocity");
        auto root_of = [&](double beat) {
            const Chord ch = song.chord_at(beat);
            const int pc = ch.bass >= 0 ? ch.bass : ch.root;
            return std::make_pair(lo + (((pc - lo) % 12) + 12) % 12, ch);
        };
        std::optional<std::vector<bool>> base_pat;
        const std::string style = p.s("style");
        for (int bar = 0; bar < song.bars; ++bar) {
            const double b0 = bar * bpb;
            const bool fill = (bar % 4 == 3) && rng.random() < p.f("variation");
            if (style == "bossa") {
                const std::tuple<double, double, bool> cells[] = {{0.0, 1.4, false}, {1.5, 0.45, true},
                                                                  {2.0, 1.4, false}, {3.5, 0.45, true}};
                for (const auto& [off, dd, fifth] : cells)
                    if (off < bpb) {
                        const int r = root_of(b0 + off).first;
                        out.push_back({b0 + off, dd * (1.0 - 0.4 * p.f("staccato")), r + (fifth ? 7 : 0),
                                       vel0 - (fifth ? 10 : 0)});
                    }
                continue;
            }
            if (style == "walking") {
                for (int q = 0; q < int(bpb); ++q) {
                    const auto [r, ch] = root_of(b0 + q);
                    std::vector<int> tones = ch.tones(lo, lo + 19);
                    if (tones.empty()) tones = {r};
                    const int nxt_r = root_of(b0 + q + 1).first;
                    int n;
                    const Chord prevc = root_of(b0 + q - 1).second;
                    if (q == 0 || prevc.start != ch.start || prevc.root != ch.root) n = r;
                    else if (q == int(bpb) - 1 && rng.random() < p.f("approach")) n = nxt_r + rng.choice(std::vector<int>{-1, 1, -2, 2});
                    else n = rng.choice(tones);
                    out.push_back({swing_time(b0 + q, 0.0), 0.95 - 0.4 * p.f("staccato"), n, vel0 - int(rng.integers(0, 10))});
                    if (rng.random() < p.f("ghosts") * 0.5)
                        out.push_back({b0 + q + 0.5 + p.f("swing") / 6.0, 0.2, n, vel0 - 40});
                }
                continue;
            }
            const auto& g = GROOVES.at(style);
            std::vector<double> w(static_cast<size_t>(steps));
            for (int i = 0; i < steps; ++i) w[size_t(i)] = g[size_t(i) % g.size()];
            const double sy = p.f("syncopation");
            for (int i = 0; i < steps; ++i) {
                const bool on = i % 4 == 0;
                if (on && i > 0) w[size_t(i)] *= 1.0 - 0.6 * sy;
                if (!on) w[size_t(i)] *= 0.55 + 0.9 * sy;
            }
            for (double k : song.kicks)   // lean onto the song's kick
                if (k >= b0 && k < b0 + bpb) {
                    const int i = int(std::lround((k - b0) * 4)) % steps;
                    w[size_t(i)] = std::max(w[size_t(i)], 0.35 + 0.65 * p.f("kick_lock"));
                }
            for (int sn : {4, 12})   // room for the backbeat
                if (sn < steps && (style == "stutter" || style == "space")) w[size_t(sn)] *= 0.25;
            std::vector<bool> play(static_cast<size_t>(steps));
            if (!base_pat || bar % 2 == 0 || fill) {
                const double dens = 0.45 + 1.1 * p.f("density");
                for (int i = 0; i < steps; ++i) play[size_t(i)] = rng.random() < clip(w[size_t(i)] * dens, 0.0, 1.0);
                play[0] = true;
                if (!fill) base_pat = play;
            } else {   // the second bar answers the first: mostly the same
                play = *base_pat;
                for (int i = 0; i < steps; ++i) {
                    const bool flip = rng.random() < 0.12;
                    if (flip && i > 0) play[size_t(i)] = !play[size_t(i)] && w[size_t(i)] > 0.25;
                }
            }
            if (fill)
                for (int i = std::max(0, steps - 4); i < steps; ++i) play[size_t(i)] = play[size_t(i)] || rng.random() < 0.6;
            std::vector<int> idx;
            for (int i = 0; i < steps; ++i)
                if (play[size_t(i)]) idx.push_back(i);
            for (size_t j = 0; j < idx.size(); ++j) {
                const int i = idx[j];
                const double t = b0 + i * 0.25;
                const auto [r, ch] = root_of(t);
                const int nxt = j + 1 < idx.size() ? idx[j + 1] : steps;
                const double gap = (nxt - i) * 0.25;
                int n = r;
                if (i % 4 != 0 && rng.random() < p.f("octave_pops") * 0.6) n = r + 12;
                else if (i % 4 != 0 && rng.random() < 0.18)
                    n = r + (rng.random() < 0.6 ? 7 : ((ch.minor() || ch.kind == "7" || ch.kind == "9") ? 10 : 9));
                if (nxt >= steps && i >= steps - 2 && bar + 1 < song.bars && rng.random() < p.f("approach")) {
                    const int nr = root_of(b0 + bpb).first;
                    if (nr != r) n = nr + (nr > r ? -1 : 1);   // a chromatic neighbour of the next root
                }
                double d;
                if (style == "bounce") {
                    d = gap * (1.0 - 0.5 * p.f("staccato"));
                    if (rng.random() < p.f("slides") && j + 1 < idx.size()) d = gap + 0.06;   // tied: the next glides
                } else {
                    const bool long_ok = i == 0 && style != "stutter";
                    d = long_ok ? std::min(gap, 1.5) * (1.0 - 0.75 * p.f("staccato"))
                                : std::min(gap, 0.5) * (1.0 - 0.6 * p.f("staccato")) + 0.06;
                    if (rng.random() < p.f("slides") * 0.4 && j + 1 < idx.size() && gap <= 0.5) d = gap + 0.05;
                }
                const int v = vel0 + (i == 0 ? 6 : 0) - int(rng.integers(0, 12)) - (n > r + 6 ? 8 : 0);
                out.push_back({swing_time(t, p.f("swing"), 0.25), std::max(0.08, d), n, std::clamp(v, 1, 127)});
                if (rng.random() < p.f("ghosts") * 0.5 && gap >= 0.5)
                    out.push_back({t + gap - 0.25, 0.12, r, std::max(1, vel0 - 45)});
            }
        }
        return out;
    }
};

// ============================================================================ RiffSmith
const std::vector<std::string> RIFF_SCALES = {"auto", "dorian", "pent_minor", "blues", "harm_minor", "spanish",
                                              "minor", "major", "pent_major", "mixolydian"};
using Cell = std::vector<std::pair<double, double>>;   // (start, length) in one 4-beat bar
const std::map<std::string, std::vector<Cell>> CELLS = {
    {"sing", {{{0.0, 2.5}, {3.0, 1.0}}, {{0.5, 0.5}, {1.0, 3.0}}, {{0.0, 1.5}, {1.5, 0.5}, {2.0, 2.0}}, {{0.0, 4.0}},
              {{1.0, 0.5}, {1.5, 2.5}}}},
    {"mid", {{{0.0, 0.5}, {0.5, 0.5}, {1.0, 1.0}, {2.5, 0.5}, {3.0, 1.0}}, {{0.0, 0.75}, {0.75, 0.75}, {1.5, 0.5}, {2.5, 1.5}},
             {{0.5, 0.5}, {1.0, 0.5}, {1.5, 1.5}, {3.0, 1.0}}, {{0.0, 1.0}, {1.0, 0.5}, {1.5, 0.5}, {2.0, 1.0}, {3.5, 0.5}}}},
    {"run", {{{0.0, 0.25}, {0.25, 0.25}, {0.5, 0.25}, {0.75, 0.25}, {1.0, 1.0}, {2.0, 0.25}, {2.25, 0.25}, {2.5, 0.25},
              {2.75, 0.25}, {3.0, 1.0}},
             {{0.0, 1.0}, {2.0, 0.25}, {2.25, 0.25}, {2.5, 0.25}, {2.75, 0.25}, {3.0, 0.25}, {3.25, 0.25}, {3.5, 0.5}},
             {{0.0, 0.5}, {0.5, 0.25}, {0.75, 0.25}, {1.0, 0.5}, {1.5, 0.5}, {2.0, 2.0}}}},
    {"trip", {{{0.0, 1 / 3.}, {1 / 3., 1 / 3.}, {2 / 3., 1 / 3.}, {1.0, 2.0}, {3.0, 1 / 3.}, {3 + 1 / 3., 1 / 3.}, {3 + 2 / 3., 1 / 3.}},
              {{0.0, 2 / 3.}, {2 / 3., 1 / 3.}, {1.0, 2 / 3.}, {1 + 2 / 3., 1 / 3.}, {2.0, 2.0}}}},
};

class RiffSmith final : public Generator {
public:
    RiffSmith() {
        name = "riffsmith";
        label = "RiffSmith";
        style = "lead guitar riff creator (Latin-rock / blues lead phrasing)";
        description = "writes lead guitar riffs: call-and-response phrases in dorian / pentatonic / blues / harmonic "
                      "minor / Spanish scales, sung long notes on chord tones, sixteenth and triplet runs, repeated "
                      "motifs; legato runs so Cantador slides and bends them";
        writes = {"lead"};
        params = {
            P_enum("scale", "auto", RIFF_SCALES, "SCALE", "auto: dorian in a minor song, major pentatonic in a major one"),
            P_float("density", 0.5, 0, 1, "", "DENSITY"),
            P_float("sustain", 0.5, 0, 1, "", "SING", false, "how much of the riff is long, held notes"),
            P_float("runs", 0.4, 0, 1, "", "RUNS"),
            P_float("triplets", 0.2, 0, 1, "", "TRIPLETS"),
            P_float("motif", 0.6, 0, 1, "", "MOTIF", false, "how often a phrase is repeated (with a new ending)"),
            P_float("leaps", 0.3, 0, 1, "", "LEAPS"),
            P_float("space", 0.3, 0, 1, "", "SPACE", false, "bars left empty between phrases"),
            P_enum("register", "mid", {"low", "mid", "high"}, "REGISTER"),
            P_float("swing", 0.0, 0, 1, "", "SWING"),
            P_int("velocity", 100, 40, 124, "VEL"),
        };
        presets = {
            {"Latin Sustain", {}},
            {"Blues Call + Answer", {{"scale", "blues"}, {"sustain", 0.4}, {"runs", 0.3}, {"space", 0.45},
                                     {"motif", 0.8}, {"swing", 0.4}}},
            {"Fiery Runs", {{"density", 0.8}, {"runs", 0.85}, {"sustain", 0.3}, {"triplets", 0.4}, {"leaps", 0.5},
                            {"space", 0.1}, {"register", "high"}}},
            {"Slow Hand Ballad", {{"density", 0.25}, {"sustain", 0.9}, {"runs", 0.1}, {"space", 0.4},
                                  {"register", "mid"}}},
            {"Spanish Night", {{"scale", "spanish"}, {"triplets", 0.5}, {"runs", 0.5}, {"sustain", 0.5}}},
            {"Pentatonic Hook", {{"scale", "pent_minor"}, {"motif", 0.95}, {"density", 0.5}, {"sustain", 0.45},
                                 {"leaps", 0.2}}},
            {"Harmonic Minor Cry", {{"scale", "harm_minor"}, {"sustain", 0.7}, {"runs", 0.35}, {"leaps", 0.4}}},
            {"Low String Riff", {{"register", "low"}, {"density", 0.7}, {"sustain", 0.2}, {"runs", 0.5},
                                 {"motif", 0.9}, {"space", 0.1}}},
        };
    }

    std::string scale_of(const Song& song, const Params& p) const {
        if (p.s("scale") != "auto") return p.s("scale");
        if (song.scale != "major" && song.scale != "minor" && !song.scale.empty() && SCALES.count(song.scale))
            return song.scale;
        return scale_minor(song.scale) ? "dorian" : "pent_major";
    }

    std::vector<NoteEv> make(const Song& song, const Params& p, RenderCtx& ctx) const override {
        Rng rng = Rng::of({uint64_t(ctx.seed.value_or(0)), 71, 5});
        const std::string sc = scale_of(song, p);
        std::set<int> pcs;
        for (int i : SCALES.at(sc)) pcs.insert((song.tonic + i) % 12);
        const auto [lo, hi] = REGISTERS.at(p.s("register"));
        std::vector<int> ladder;
        for (int m = lo; m <= hi; ++m)
            if (pcs.count(m % 12)) ladder.push_back(m);
        if (ladder.empty()) return {};
        const double bpb = song.beats_per_bar;
        std::vector<NoteEv> out;
        int pos = int(ladder.size()) / 2;
        std::optional<std::pair<Cell, std::vector<int>>> motif;   // the last call
        const int vel0 = p.i("velocity");
        int bar = 0;
        while (bar < song.bars) {
            const bool answer = bar % 2 == 1;
            if (!answer && bar > 0 && rng.random() < p.f("space") * 0.5) { ++bar; continue; }   // the guitar breathes
            const double dn = p.f("density");
            const std::vector<double> wts = {p.f("triplets") * 0.8 + 1e-3, p.f("runs") * (0.4 + dn) + 1e-3,
                                             p.f("sustain") * (1.6 - dn) + 1e-3, 0.35 + 0.5 * dn + 1e-3};
            static const char* kinds[] = {"trip", "run", "sing", "mid"};
            const std::string kind = kinds[wchoice(rng, wts)];
            Cell cell;
            std::vector<int> steps;
            if (motif && answer && rng.random() < p.f("motif")) {
                cell = motif->first;
                steps = motif->second;
            } else {
                const auto& opts = CELLS.at(kind);
                cell = opts[size_t(rng.integers(0, int64_t(opts.size())))];
                for (size_t k = 0; k < cell.size(); ++k) {
                    if (rng.random() < p.f("leaps") * 0.35) steps.push_back(rng.choice(std::vector<int>{-4, -3, 3, 4, 5}));
                    else steps.push_back(rng.choice(std::vector<int>{-2, -1, -1, 1, 1, 2}));
                }
            }
            if (!answer) motif = std::make_pair(cell, steps);
            const double b0 = bar * bpb;
            const int top = int(ladder.size()) - 1;
            for (size_t k = 0; k < cell.size(); ++k) {
                const auto [st, ln] = cell[k];
                if (st >= bpb) continue;
                const double t = b0 + st;
                pos = std::clamp(pos + steps[k], 0, top);
                if (pos == 0 || pos == top)
                    for (auto& s : steps) s = -s;   // turn round at the ends of the neck
                int n = ladder[size_t(pos)];
                const Chord ch = song.chord_at(t);
                const bool last = k == cell.size() - 1;
                if (ln >= 1.0 || last) {   // a held note lands on the chord
                    std::vector<int> tones = ch.tones(lo, hi);
                    if (answer && last) {
                        std::vector<int> f;
                        for (int x : tones)
                            if (x % 12 == ch.root || x % 12 == (ch.root + 7) % 12) f.push_back(x);
                        if (!f.empty()) tones = f;
                    }
                    if (!tones.empty()) {
                        const int nn = n;
                        n = *std::min_element(tones.begin(), tones.end(), [nn](int a, int b) { return std::abs(a - nn) < std::abs(b - nn); });
                        int bi = 0;
                        for (int i = 0; i <= top; ++i)
                            if (std::abs(ladder[size_t(i)] - n) < std::abs(ladder[size_t(bi)] - n)) bi = i;
                        pos = bi;
                    }
                }
                const bool legato = k + 1 < cell.size() && std::fabs(cell[k + 1].first - (st + ln)) < 1e-6 && ln <= 0.5;
                double d = legato ? ln + 0.04 : ln * (ln >= 1.0 ? 0.96 : 0.8);
                d = std::min(d, b0 + bpb + (last && ln >= 2.0 ? 1.0 : 0.0) - t);
                const int v = vel0 + (ln >= 1.0 ? 10 : -4) - int(rng.integers(0, 10)) - (legato && k ? 6 : 0);
                out.push_back({swing_time(t, p.f("swing"), ln >= 0.5 ? 0.5 : 0.25), std::max(0.1, d), n,
                               std::clamp(v, 1, 127)});
            }
            ++bar;
        }
        return out;
    }
};

}  // namespace

PMG_PLUGIN_FACTORY(ChordSmith, make_chordsmith)
PMG_PLUGIN_FACTORY(ArpSmith, make_arpsmith)
PMG_PLUGIN_FACTORY(GrooveSmith, make_groovesmith)
PMG_PLUGIN_FACTORY(RiffSmith, make_riffsmith)

}  // namespace pmg::dsp
