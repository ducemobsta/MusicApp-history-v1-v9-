// Port of studio/music/perform/piano.py. Random draws follow the original's order and short-circuits.
#include "pmg/perform/piano.h"

#include <algorithm>
#include <cmath>
#include <fstream>
#include <map>
#include <optional>
#include <stdexcept>

#include "pmg/pymath.h"
#include "pmg/pyrandom.h"

namespace pmg::perform::piano {

using compose::forms::DYNAMICS;
using compose::forms::Piece;
using compose::forms::PNote;
using compose::forms::Section;

double repeat_hz(const std::string& instrument) {
    if (instrument == "upright") return 8.0;
    return 14.0;   // grand, and the default
}

double touch_exp(const std::string& touch) {
    if (touch == "light") return 0.85;
    if (touch == "heavy") return 1.18;
    return 1.0;
}

// ---------------------------------------------------------------------------------------------------- tuning
double stretch_cents(int key) {
    const int d = key - 64;
    return d < 0 ? -0.00766 * std::pow(std::abs(d), 2.2) : 0.00849 * std::pow(d, 2.2);
}

static Bytes vlq(int64_t n) {
    uint64_t v = n < 0 ? 0 : uint64_t(n);
    Bytes out = {uint8_t(v & 127)};
    v >>= 7;
    while (v) {
        out.push_back(uint8_t((v & 127) | 128));
        v >>= 7;
    }
    std::reverse(out.begin(), out.end());
    return out;
}

static void append(Bytes& a, const Bytes& b) { a.insert(a.end(), b.begin(), b.end()); }

Bytes mts_stretch(int program, double amount) {
    Bytes body = {0x7F, 0x7F, 0x08, 0x02, uint8_t(program & 127), uint8_t(108 - 21 + 1)};
    for (int k = 21; k < 109; ++k) {
        const double f = k + amount * stretch_cents(k) / 100.0;
        const int semi = int(std::floor(f));
        const int frac = std::min(16383, std::max(0, int(py::round0((f - semi) * 16384))));
        body.push_back(uint8_t(k));
        body.push_back(uint8_t(std::clamp(semi, 0, 127)));
        body.push_back(uint8_t(frac >> 7));
        body.push_back(uint8_t(frac & 127));
    }
    Bytes out = {0xF0};
    append(out, vlq(int64_t(body.size()) + 1));
    append(out, body);
    out.push_back(0xF7);
    return out;
}

std::vector<Bytes> select_tuning(int ch, int program) {
    const uint8_t st = uint8_t(0xB0 | (ch & 15));
    return {{st, 101, 0}, {st, 100, 3}, {st, 6, uint8_t(program & 127)}, {st, 101, 127}, {st, 100, 127}};
}

// ---------------------------------------------------------------------------------------------------- tempo
TempoMap tempo_map(const Piece& piece, double base_bpm, double cx) {
    const int m = piece.meter;
    const int beats = piece.bars * m;
    const int phrase = 4 * m;
    const double depth = 0.04 * std::max(0.0, std::min(1.0, cx));
    std::vector<const Section*> storm;
    for (const Section& s : piece.sections)
        if (s.character == "stormy") storm.push_back(&s);
    TempoMap out;
    for (int b = 0; b <= beats; ++b) {
        double k = 1.0 + depth * std::sin(2 * M_PI * py::mod(b, phrase) / phrase);   // robbed, then given back
        for (const Section* s : storm) {
            const int a = s->bar * m, z = (s->bar + s->bars) * m;
            if (a <= b && b < z) k *= 1.0 + 0.06 * (b - a) / double(std::max(1, z - a));   // accel.
        }
        if (b >= beats - 2 * m) k *= 1.0 - 0.28 * (b - (beats - 2 * m)) / double(2 * m);   // rit.
        if (b >= beats - 1) k *= 0.55;                                                     // the fermata
        out.emplace_back(b, py::round(base_bpm * k, 3));
    }
    return out;
}

double seconds_of(const TempoMap& tmap, double beat) {
    if (tmap.empty()) return 0.0;
    double t = 0.0;
    for (size_t i = 0; i + 1 < tmap.size(); ++i) {
        const double b0 = tmap[i].first, bpm = tmap[i].second, b1 = tmap[i + 1].first;
        if (beat <= b0) break;
        t += (std::min(beat, b1) - b0) * 60.0 / bpm;
    }
    if (beat > tmap.back().first) t += (beat - tmap.back().first) * 60.0 / tmap.back().second;
    return t;
}

// ---------------------------------------------------------------------------------------------------- playing
namespace {

const Section& fallback_section() {
    static const Section s = [] {
        Section x;
        x.dynamic = "mf";
        x.character = "bold";
        x.bar = 0;
        x.bars = 1;
        return x;
    }();
    return s;
}

// The section a beat falls in and its index (-1 for the fallback when the piece has none).
std::pair<const Section*, int> section_at(const Piece& piece, double beat) {
    const long long bar = (long long)std::floor(beat / piece.meter);
    for (size_t i = 0; i < piece.sections.size(); ++i) {
        const Section& s = piece.sections[i];
        if (s.bar <= bar && bar < s.bar + s.bars) return {&s, int(i)};
    }
    if (!piece.sections.empty()) return {&piece.sections.back(), int(piece.sections.size()) - 1};
    return {&fallback_section(), -1};
}

int dyn_of(const std::string& d, int def) {
    auto it = DYNAMICS.find(d);
    return it == DYNAMICS.end() ? def : it->second;
}

double dyn_at(const Piece& piece, double beat) {
    const auto [s, idx] = section_at(piece, beat);
    const int i = idx < 0 ? 0 : idx;
    const std::string& d = s->dynamic;
    const std::string nxt = (size_t(i) + 1 < piece.sections.size()) ? piece.sections[size_t(i) + 1].dynamic : "f";
    if (d == "cresc" || d == "dim") {
        std::string frm = i > 0 ? piece.sections[size_t(i) - 1].dynamic : "mf";
        if (!DYNAMICS.count(frm)) frm = "mf";
        const std::string to = DYNAMICS.count(nxt) ? nxt : (d == "cresc" ? "ff" : "p");
        const double w = (beat - s->bar * piece.meter) / std::max(1.0, double(s->bars * piece.meter));
        return DYNAMICS.at(frm) + (DYNAMICS.at(to) - DYNAMICS.at(frm)) * w;
    }
    return dyn_of(d, 78);
}

int vel_of(double v, const std::string& touch) {
    const double x = std::pow(std::max(0.0, std::min(1.0, v / 127.0)), touch_exp(touch));
    return std::max(LET_OFF + 2, std::min(127, int(py::round0(x * 127))));   // under the let-off no sound
}

// A played note before ticks: (beat, dur, pitch, vel), ordered like the Python tuple.
struct PN {
    double b = 0.0, d = 0.0;
    int p = 0, v = 0;
    bool operator<(const PN& o) const {
        if (b != o.b) return b < o.b;
        if (d != o.d) return d < o.d;
        if (p != o.p) return p < o.p;
        return v < o.v;
    }
    bool operator==(const PN& o) const { return b == o.b && d == o.d && p == o.p && v == o.v; }
};

void remove_first(std::vector<PN>& v, const PN& n) {
    auto it = std::find(v.begin(), v.end(), n);
    if (it != v.end()) v.erase(it);
}

template <class F>
std::vector<PNote> repeats(const std::vector<PNote>& notes_in, F bpm_at, double hz) {
    std::vector<PNote> notes = notes_in;
    std::sort(notes.begin(), notes.end());
    std::vector<PNote> out;
    std::map<int, std::pair<double, size_t>> last;
    for (const PNote& n : notes) {
        auto it = last.find(n.pitch);
        if (it != last.end()) {
            const double gap_s = (n.beat - it->second.first) * 60.0 / bpm_at(n.beat);
            if (gap_s < 1.0 / hz) {   // too fast for the action: merged into the held note
                PNote& h = out[it->second.second];
                h.dur = std::max(h.dur, n.beat + n.dur - h.beat);
                continue;
            }
        }
        last[n.pitch] = {n.beat, out.size()};
        out.push_back(n);
    }
    return out;
}

struct Work {
    std::string name;
    int channel = 0, program = 0;
    std::vector<PN> notes;
};

std::vector<TickNote> to_ticks(std::vector<PN> notes) {
    std::sort(notes.begin(), notes.end());
    std::vector<TickNote> out;
    out.reserve(notes.size());
    for (const PN& n : notes)
        out.push_back({std::max<int64_t>(0, int64_t(py::round0(n.b * TPB))),
                       std::max<int64_t>(1, int64_t(py::round0(n.d * TPB))), n.p, n.v});
    return out;
}

bool is_white(int p) {
    const int m = py::mod(p, 12);
    return m == 0 || m == 2 || m == 4 || m == 5 || m == 7 || m == 9 || m == 11;
}

}  // namespace

std::vector<PNote> hands_fit(const std::vector<PNote>& notes, int span, int most) {
    // group by onset (insertion order inside a group is kept: the stable sort by pitch decides what is dropped)
    std::map<double, std::vector<PNote>> by;
    for (const PNote& n : notes) by[py::round(n.beat, 4)].push_back(n);
    std::vector<PNote> out;
    for (auto& [b, group] : by) {
        (void)b;
        std::stable_sort(group.begin(), group.end(), [](const PNote& x, const PNote& y) { return x.pitch < y.pitch; });
        while (group.size() > 1 && (group.back().pitch - group.front().pitch > span || int(group.size()) > most)) {
            if (group.size() > 2) {
                group.erase(group.begin() + std::ptrdiff_t(group.size() / 2));
            } else {
                const PNote top = group.back();
                group = top.role == "melody" ? std::vector<PNote>{top} : std::vector<PNote>{group.front()};
            }
        }
        out.insert(out.end(), group.begin(), group.end());
    }
    std::sort(out.begin(), out.end());
    return out;
}

Performance perform(const Piece& piece, double bpm, double cx, const std::string& touch, int64_t seed,
                    const std::string& instrument, bool stretch) {
    if (piece.meter <= 0) throw std::invalid_argument("piano: meter must be positive");
    if (!(bpm > 0.0) || !std::isfinite(bpm)) throw std::invalid_argument("piano: bpm must be positive");
    PyRandom rng;
    {
        __int128 s = (__int128)seed * 2654435761LL;
        const __int128 m = (__int128)1 << 31;
        s %= m;
        if (s < 0) s += m;
        rng.seed_i128(s);
    }
    const TempoMap tmap = tempo_map(piece, bpm, cx);
    auto bpm_at = [&tmap](double b) {
        const long long i = std::min<long long>((long long)tmap.size() - 1, std::max<long long>(0, (long long)std::trunc(b)));
        return tmap[size_t(i)].second;
    };
    std::set<std::string> used;
    const double hz = repeat_hz(instrument);
    const std::vector<PNote> hand_rh = repeats(hands_fit(piece.rh), bpm_at, hz);
    const std::vector<PNote> hand_lh = repeats(hands_fit(piece.lh), bpm_at, hz);
    const std::set<int> key_pcs = piece.key.pcs();
    const int M = piece.meter;

    std::vector<Work> tracks;
    for (int h = 0; h < 2; ++h) {
        const std::string name = h == 0 ? "rh" : "lh";
        const std::vector<PNote>& notes = h == 0 ? hand_rh : hand_lh;
        std::vector<PN> out;
        for (size_t i = 0; i < notes.size(); ++i) {
            const PNote& n = notes[i];
            const double b = n.beat, d = n.dur;
            const int p = n.pitch;
            const std::string& role = n.role;
            const Section& sec = *section_at(piece, b).first;
            double v = dyn_at(piece, b);
            v += role == "melody" ? 10 : ((role == "inner" || role == "chord") ? -6 : -2);
            if (name == "lh") v -= 6;
            if (std::abs(py::mod(b, double(M))) < 1e-6) v += 6;   // the bar's first beat
            std::string art = sec.str("articulation");
            if (art.empty()) art = (sec.character == "lyrical" || sec.character == "contrapuntal") ? "legato" : "";
            double dur = d;
            std::optional<PNote> nxt;
            for (size_t j = i + 1; j < std::min(notes.size(), i + 6); ++j)
                if (notes[j].role == role && notes[j].beat > b + 1e-6) {
                    nxt = notes[j];
                    break;
                }
            if (art == "legato" && nxt && (role == "melody" || role == "run")) {
                dur = std::max(d, nxt->beat - b + 0.06);   // held into the next note
                used.insert("legato");
            } else if (sec.character == "bold" && d <= 0.5 && role == "melody" && rng.random() < 0.5 * cx) {
                dur = d * 0.4;   // staccato
                used.insert("staccato");
            }
            const int vel = vel_of(v + rng.uniform(-3, 3), touch);
            // acciaccatura: a crushed grace note a step below an accented melody note
            if (role == "melody" && name == "rh" && std::abs(py::mod(b, 2.0)) < 1e-6 && d >= 0.75 &&
                rng.random() < 0.18 * cx) {
                const int g = p - (rng.random() < 0.5 ? 1 : 2);
                out.push_back({b - 0.06, 0.05, g, std::max(LET_OFF + 2, vel - 18)});
                used.insert("acciaccatura");
            }
            out.push_back({b, dur, p, vel});
        }
        // a trill on the cadence's penultimate melody note
        if (name == "rh" && cx >= 0.4) {
            for (const Section& s : piece.sections) {
                if ((s.character == "bold" || s.character == "lyrical") && s.bars >= 4) {
                    const int end = (s.bar + s.bars - 1) * M;
                    std::optional<PN> cand;
                    for (const PN& x : out)
                        if (end - 2 <= x.b && x.b < end && x.d >= 0.9) cand = x;
                    if (cand) {
                        const PN c = *cand;
                        remove_first(out, c);
                        const int stp = key_pcs.count(py::mod(c.p + 2, 12)) ? 2 : 1;
                        double t = c.b;
                        for (int k = 0; t < c.b + c.d - 0.06; t += 0.125, ++k)
                            out.push_back({t, 0.11, k % 2 == 0 ? c.p : c.p + stp, c.v - (k % 2 == 0 ? 0 : 8)});
                        used.insert("trill");
                    }
                }
            }
        }
        tracks.push_back({name, h == 0 ? RH_CH : LH_CH, PIANO_PROGRAM, std::move(out)});
    }
    // the final chord rolled, and (played energetically) swept into with a glissando
    double last_beat = 0.0;
    bool any = false;
    for (const Work& t : tracks)
        for (const PN& n : t.notes)
            if (!any || n.b > last_beat) last_beat = n.b, any = true;
    for (Work& t : tracks) {
        std::vector<PN> finals;
        for (const PN& n : t.notes)
            if (std::abs(n.b - last_beat) < 1e-6) finals.push_back(n);
        std::stable_sort(finals.begin(), finals.end(), [](const PN& x, const PN& y) { return x.p < y.p; });
        for (size_t j = 0; j < finals.size(); ++j) {
            const PN n = finals[j];
            remove_first(t.notes, n);
            t.notes.push_back({n.b + 0.07 * double(j) + (t.name == "lh" ? 0.0 : 0.07 * 3), n.d + 1.0, n.p, n.v});
        }
        if (!finals.empty()) used.insert("rolled chord");
    }
    if (cx >= 0.6 && piece.form == "sonata") {
        Work& rh = tracks[0];
        int top = 84;
        bool have = false;
        for (const PN& n : rh.notes)
            if (std::abs(n.b - last_beat) < 0.5 && (!have || n.p > top)) top = n.p, have = true;
        const double start = last_beat - 1.0;
        std::vector<int> white;
        for (int p = top - 24; p < top; ++p)
            if (is_white(p)) white.push_back(p);
        const double nw = double(white.size());
        for (size_t j = 0; j < white.size(); ++j)
            rh.notes.push_back({start + double(j) * (1.0 / nw), 0.08, white[j], 60 + int(30 * double(j) / nw)});
        used.insert("glissando");
    }
    // interior effects for the after-tonality pieces: a pluck on the bare strings and a knock on the frame
    if ((piece.form == "serial" || piece.form == "atonal") && cx >= 0.5) {
        Work inter{"interior", INTERIOR_CH, 46, {}};
        Work knock{"knock", 9, 0, {}};
        for (const Section& s : piece.sections) {
            const double b = (s.bar + s.bars - 1) * M + 2;
            inter.notes.push_back({b, 0.4, 36 + int(rng.randrange(24)), 44});
            knock.notes.push_back({b + 1, 0.2, 77, 70});
        }
        tracks.push_back(std::move(inter));
        tracks.push_back(std::move(knock));
        used.insert("interior effects");
    }
    // the damper pedal, changed with each harmony (legato pedalling); una corda under p
    struct Ped {
        double b;
        int c, v;
    };
    std::vector<Ped> pedal;
    std::vector<compose::forms::ChordSpan> chords = piece.chords;
    std::sort(chords.begin(), chords.end());
    for (const auto& c : chords) {
        pedal.push_back({c.beat + 0.06, 64, 127});
        pedal.push_back({c.beat + c.span - 0.03, 64, 0});
    }
    for (const Section& s : piece.sections) {
        if (s.dynamic == "pp" || s.dynamic == "p" || s.dynamic == "ppp") {
            pedal.push_back({double(s.bar * M), 67, 127});
            pedal.push_back({(s.bar + s.bars) * M - 0.05, 67, 0});
            used.insert("una corda");
        }
    }
    if (!pedal.empty()) used.insert("pedalling");

    Performance perf;
    for (size_t ti = 0; ti < tracks.size(); ++ti) {
        Work& w = tracks[ti];
        Track t;
        t.name = w.name;
        t.channel = w.channel;
        t.program = w.program;
        t.notes = to_ticks(std::move(w.notes));
        if (ti < 2) {
            for (const Ped& p : pedal) t.cc.push_back({int64_t(py::round0(p.b * TPB)), p.c, p.v});
            t.cc.push_back({0, 7, 110});
            t.cc.push_back({0, 91, 38});
            if (stretch) {
                t.sysex.emplace_back(0, mts_stretch(0));
                t.rpn_tuning = true;
            }
        }
        perf.tracks.push_back(std::move(t));
    }
    if (stretch) used.insert("stretch tuning");
    for (const auto& [b, v] : tmap) perf.tempo.emplace_back(int64_t(b) * TPB, v);
    perf.techniques.assign(used.begin(), used.end());
    perf.seconds = py::round(seconds_of(tmap, piece.bars * M + 1.0), 2);
    perf.rubato = py::round(0.04 * cx, 3);
    return perf;
}

JsonValue Performance::json() const {
    JsonValue::Object o;
    JsonValue::Array trs;
    for (const Track& t : tracks) {
        JsonValue::Object x;
        x["name"] = t.name;
        x["channel"] = t.channel;
        x["program"] = t.program;
        JsonValue::Array ns, cs, sx;
        for (const TickNote& n : t.notes) {
            JsonValue::Array r;
            r.emplace_back(double(n.tick));
            r.emplace_back(double(n.dur));
            r.emplace_back(n.pitch);
            r.emplace_back(n.vel);
            ns.emplace_back(std::move(r));
        }
        for (const CC& c : t.cc) {
            JsonValue::Array r;
            r.emplace_back(double(c.tick));
            r.emplace_back(c.ctrl);
            r.emplace_back(c.val);
            cs.emplace_back(std::move(r));
        }
        static const char* hex = "0123456789abcdef";
        for (const auto& [tick, bytes] : t.sysex) {
            std::string h;
            for (uint8_t b : bytes) h += hex[b >> 4], h += hex[b & 15];
            JsonValue::Array r;
            r.emplace_back(double(tick));
            r.emplace_back(std::move(h));
            sx.emplace_back(std::move(r));
        }
        x["notes"] = std::move(ns);
        x["cc"] = std::move(cs);
        if (!t.sysex.empty()) x["sysex"] = std::move(sx);
        if (t.rpn_tuning) x["rpn_tuning"] = true;
        trs.emplace_back(std::move(x));
    }
    o["tracks"] = std::move(trs);
    JsonValue::Array tm;
    for (const auto& [tick, b] : tempo) {
        JsonValue::Array r;
        r.emplace_back(double(tick));
        r.emplace_back(b);
        tm.emplace_back(std::move(r));
    }
    o["tempo"] = std::move(tm);
    JsonValue::Array tq;
    for (const std::string& s : techniques) tq.emplace_back(s);
    o["techniques"] = std::move(tq);
    o["seconds"] = seconds;
    o["rubato"] = rubato;
    return JsonValue(std::move(o));
}

// ---------------------------------------------------------------------------------------------------- MIDI
Bytes midi_bytes(const Performance& perf) {
    auto chunk = [](const Bytes& body) {
        Bytes c = {'M', 'T', 'r', 'k'};
        const uint32_t n = uint32_t(body.size());
        c.push_back(uint8_t(n >> 24));
        c.push_back(uint8_t(n >> 16));
        c.push_back(uint8_t(n >> 8));
        c.push_back(uint8_t(n));
        append(c, body);
        return c;
    };
    Bytes t0;
    int64_t last = 0;
    for (const auto& [tick, bpm] : perf.tempo) {
        const uint32_t us = uint32_t(int64_t(60000000.0 / std::max(20.0, std::min(400.0, bpm))));
        append(t0, vlq(tick - last));
        append(t0, {0xFF, 0x51, 0x03, uint8_t(us >> 16), uint8_t(us >> 8), uint8_t(us)});
        last = tick;
    }
    append(t0, {0x00, 0xFF, 0x58, 0x04, 0x04, 0x02, 0x18, 0x08, 0x00, 0xFF, 0x2F, 0x00});
    std::vector<Bytes> data = {chunk(t0)};
    for (const Track& tr : perf.tracks) {
        const int ch = tr.channel & 15;
        struct Ev {
            int64_t tick;
            int prio;
            Bytes msg;
        };
        std::vector<Ev> ev;
        for (const auto& [tick, sx] : tr.sysex) ev.push_back({tick, -2, sx});
        if (tr.rpn_tuning)
            for (const Bytes& m : select_tuning(ch, 0)) ev.push_back({0, -1, m});
        for (const CC& c : tr.cc)
            ev.push_back({std::max<int64_t>(0, c.tick), 1,
                          {uint8_t(0xB0 | ch), uint8_t(c.ctrl & 127), uint8_t(std::clamp(c.val, 0, 127))}});
        for (const TickNote& n : tr.notes) {
            const uint8_t p = uint8_t(std::clamp(n.pitch, 0, 127));
            ev.push_back({n.tick, 2, {uint8_t(0x90 | ch), p, uint8_t(std::clamp(n.vel, 1, 127))}});
            ev.push_back({n.tick + n.dur, 0, {uint8_t(0x80 | ch), p, 0}});
        }
        std::stable_sort(ev.begin(), ev.end(), [](const Ev& a, const Ev& b) {
            return a.tick != b.tick ? a.tick < b.tick : a.prio < b.prio;
        });
        std::string name = tr.name.substr(0, 32);
        for (char& c : name)
            if (static_cast<unsigned char>(c) > 127) c = '?';
        Bytes body = {0x00, 0xFF, 0x03};
        append(body, vlq(int64_t(name.size())));
        body.insert(body.end(), name.begin(), name.end());
        if (ch != 9) append(body, {0x00, uint8_t(0xC0 | ch), uint8_t(tr.program & 127)});
        last = 0;
        for (const Ev& e : ev) {
            append(body, vlq(e.tick - last));
            append(body, e.msg);
            last = e.tick;
        }
        append(body, {0x00, 0xFF, 0x2F, 0x00});
        data.push_back(chunk(body));
    }
    if (data.size() > 0xFFFF) throw std::runtime_error("midi: too many tracks");
    Bytes out = {'M', 'T', 'h', 'd', 0, 0, 0, 6, 0, 1, uint8_t(data.size() >> 8), uint8_t(data.size()),
                 uint8_t(TPB >> 8), uint8_t(TPB & 255)};
    for (const Bytes& c : data) append(out, c);
    return out;
}

void write_midi(const std::string& path, const Performance& perf) {
    const Bytes b = midi_bytes(perf);
    std::ofstream f(path, std::ios::binary | std::ios::trunc);
    if (!f) throw std::runtime_error("midi: cannot write " + path);
    f.write(reinterpret_cast<const char*>(b.data()), std::streamsize(b.size()));
    if (!f) throw std::runtime_error("midi: write failed for " + path);
}

}  // namespace pmg::perform::piano
