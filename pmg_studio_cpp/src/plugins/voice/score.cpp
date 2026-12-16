// VoxLyra score builders and listening (port of pmg_dsp/voice/sing.py, speak.py and listen.py).
//
//   sing    notes + lyric syllables -> timed phoneme segments, pitch line and dynamics for one monophonic lane.
//           Onset consonants are sung before the beat so the vowel lands on it, codas close at the end of the note,
//           diphthongs glide late, legato notes glide, fresh notes scoop, vibrato fades in.
//   speak   text -> segments + intonation (declination, pitch accents, question rise)
//   listen  recording -> pitch line + loudness, words -> melody, key detection, MIDI writer
#include "pmg/plugins/dspcore.h"
#include "pmg/plugins/shared.h"
#include "pmg/plugins/voice.h"

#include <algorithm>
#include <fstream>
#include <map>
#include <numeric>

namespace pmg::dsp::voice {
namespace {

constexpr double LEGATO_GAP = 0.12;

Vec hann_norm(size_t n) {
    Vec k = hanning(n);
    double s = 0.0;
    for (double v : k) s += v;
    for (auto& v : k) v /= s;
    return k;
}

// np.convolve(np.pad(x, g, 'edge'), k, 'valid') for a symmetric kernel of length 2g+1
Vec conv_edge_valid(const Vec& x, const Vec& k) {
    const long g = long(k.size() / 2), L = long(x.size());
    Vec y(x.size());
    for (long i = 0; i < L; ++i) {
        double acc = 0.0;
        for (long j = 0; j < long(k.size()); ++j) acc += x[size_t(std::max(0L, std::min(L - 1, i + g - j)))] * k[size_t(j)];
        y[size_t(i)] = acc;
    }
    return y;
}

double cdur(const std::string& sym, double scale) {
    const Ph& ph = *find_ph(sym);
    static const std::map<std::string, double> base = {{"stop", 0.075}, {"affr", 0.1},  {"fric", 0.085},
                                                       {"asp", 0.06},   {"nasal", 0.07}, {"liquid", 0.06},
                                                       {"glide", 0.055}};
    auto it = base.find(ph.kind);
    return (it == base.end() ? ph.dur : it->second) * scale;
}

std::vector<std::string> known_only(const std::vector<std::string>& v) {
    std::vector<std::string> o;
    for (const auto& s : v)
        if (find_ph(s)) o.push_back(s);
    return o;
}

inline long fidx(double t) { return long(t / HOP_S); }   // int() truncation, as the original

}  // namespace

// ============================================================================ sing
std::vector<std::vector<LNote>> split_lanes(std::vector<LNote> notes) {
    std::stable_sort(notes.begin(), notes.end(), [](const LNote& a, const LNote& b) {
        return a.t != b.t ? a.t < b.t : a.pitch > b.pitch;
    });
    std::vector<std::vector<LNote>> lanes;
    std::vector<double> ends;
    for (const auto& nt : notes) {
        bool placed = false;
        for (size_t i = 0; i < ends.size(); ++i)
            if (nt.t >= ends[i] - 0.02) {
                lanes[i].push_back(nt);
                ends[i] = nt.t + nt.d;
                placed = true;
                break;
            }
        if (!placed) {
            lanes.push_back({nt});
            ends.push_back(nt.t + nt.d);
        }
    }
    return lanes;
}

Syl scat_syllable(const std::string& name) {
    const ScatDef* d = &SCAT.front().second;
    for (const auto& [k, v] : SCAT)
        if (k == name) d = &v;
    Syl s;
    s.onset = d->onset;
    s.nuc = d->nuc;
    s.coda = d->coda;
    s.stress = 1;
    s.word = name;
    return s;
}

std::pair<std::vector<Group>, size_t> assign_syllables(const std::vector<LNote>& lane, const std::vector<LyricTok>& sylls,
                                                       const std::string& scat, size_t start) {
    std::vector<Group> groups;
    size_t j = start;
    for (const auto& nt : lane) {
        const LyricTok* tok = sylls.empty() ? nullptr : &sylls[j % sylls.size()];
        ++j;
        if (tok && tok->kind == LyricTok::REST) continue;
        if (tok && tok->kind == LyricTok::HOLD) {
            if (!groups.empty()) {
                const LNote& last = groups.back().notes.back();
                if (std::fabs(last.t + last.d - nt.t) < 0.25) {
                    groups.back().notes.push_back(nt);
                    continue;
                }
            }
            tok = nullptr;
        }
        groups.push_back({tok ? tok->syl : scat_syllable(scat), {nt}});
    }
    return {groups, j};
}

Score build_lane(const std::vector<Group>& groups, const Params& p, double dur_total, Rng& rng) {
    const double robot = p.f("robot", 0.0);
    const double cscale = 0.8 + 0.2 * std::min(1.0, p.f("consonants", 1.0));
    const double attack = p.f("attack", 0.03), release = p.f("release", 0.25);
    const long Fn = long(frames_for(dur_total));
    std::vector<Seg> segs;
    Vec amp(size_t(Fn), 0.0), midi(size_t(Fn), NAN), vib_env(size_t(Fn), 0.0), scoop_env(size_t(Fn), 0.0);
    const size_t G = groups.size();
    std::vector<double> starts(G), ends(G);
    std::vector<bool> legato_prev(G);
    for (size_t i = 0; i < G; ++i) {
        starts[i] = groups[i].notes.front().t;
        ends[i] = groups[i].notes.back().t + groups[i].notes.back().d;
    }
    for (size_t i = 0; i < G; ++i) legato_prev[i] = i > 0 && starts[i] - ends[i - 1] < LEGATO_GAP;
    // pass 1: onset windows (steal time from the previous note, never more than ~45 % of it)
    struct OnWin { std::vector<std::string> on; double t; };
    std::vector<OnWin> on_win;
    for (size_t i = 0; i < G; ++i) {
        auto on = known_only(groups[i].syl.onset);
        double want = 0.0;
        for (auto& c : on) want += cdur(c, cscale);
        if (on.empty()) { on_win.push_back({on, 0.0}); continue; }
        double avail;
        if (legato_prev[i]) {
            const double prev_len = ends[i - 1] - groups[i - 1].notes.back().t;
            avail = std::min(want, std::max(0.03, 0.45 * prev_len));
        } else {
            const double gap = starts[i] - (i > 0 ? ends[i - 1] : 0.0);
            avail = gap < want ? std::min(want, std::max(0.03, gap - 0.01)) : want;
        }
        avail = std::min(avail, starts[i]);
        on_win.push_back({on, avail});
    }
    auto fill_max = [&](Vec& v, long a, long b, double val) {
        for (long q = std::max(0L, a); q < std::min(Fn, b); ++q) v[size_t(q)] = std::max(v[size_t(q)], val);
    };
    // pass 2: segments
    for (size_t i = 0; i < G; ++i) {
        const Syl& syl = groups[i].syl;
        const auto& on = on_win[i].on;
        const double on_t = on_win[i].t, s0 = starts[i], e0 = ends[i];
        const bool nxt_legato = i + 1 < G && legato_prev[i + 1];
        double stop_at = nxt_legato ? starts[i + 1] - on_win[i + 1].t : e0;
        stop_at = std::max(s0 + 0.05, nxt_legato ? std::min(e0, stop_at) : e0);
        const auto co = known_only(syl.coda);
        double co_want = 0.0;
        for (auto& c : co) co_want += cdur(c, cscale);
        const double co_t = std::min(co_want, 0.4 * (stop_at - s0));
        double t = s0 - on_t;   // onset
        double on_sum = 0.0;
        for (auto& c : on) on_sum += cdur(c, cscale);
        for (auto& c : on) {
            const double d = cdur(c, cscale) * (on_t / std::max(1e-6, on_sum));
            segs.push_back({c, t, t + d, 1.0, 0});
            t += d;
        }
        // nucleus (+ release tail on open phrase-final syllables)
        const double v_end = stop_at - co_t;
        const double tail = (co.empty() && !nxt_legato) ? release : 0.0;
        const std::string nuc = find_ph(syl.nuc) ? syl.nuc : "AA";
        auto dp = DIPH.find(nuc);
        if (dp != DIPH.end()) {
            const double gl = std::min(0.15, 0.3 * (v_end - s0));
            segs.push_back({dp->second.first, s0, v_end - gl, 1.0, 1});
            segs.push_back({dp->second.second, v_end - gl, v_end + tail, 0.95, 1});
        } else if (nuc == "ER") {
            const double r = std::min(0.12, 0.3 * (v_end - s0));
            segs.push_back({"ER", s0, v_end - r, 1.0, 1});
            segs.push_back({"R", v_end - r, v_end + tail, 0.9, 1});
        } else {
            segs.push_back({nuc, s0, v_end + tail, 1.0, 1});
        }
        t = v_end;   // coda
        for (auto& c : co) {
            const double d = cdur(c, cscale) * (co_t / std::max(1e-6, co_want));
            segs.push_back({c, t, t + d, 0.9, 0});
            t += d;
        }
        // dynamics + pitch targets
        const long a0 = std::max(0L, fidx(s0 - on_t));
        const long a1 = std::min(Fn, fidx(std::max(e0, t) + tail) + 1);
        for (size_t q = 0; q < groups[i].notes.size(); ++q) {
            const LNote& nt = groups[i].notes[q];
            const long n0 = std::max(0L, fidx(nt.t)), n1 = std::min(Fn, fidx(nt.t + nt.d) + 1);
            for (long f = n0; f < n1; ++f) {
                const double k = double(f - n0) * HOP_S;
                amp[size_t(f)] = std::max(amp[size_t(f)], nt.vel);
                midi[size_t(f)] = nt.pitch;
                vib_env[size_t(f)] = clip((k - p.f("vib_delay", 0.3)) / 0.3, 0.0, 1.0);
                if (!legato_prev[i] || q != 0)
                    scoop_env[size_t(f)] = std::max(scoop_env[size_t(f)], !legato_prev[i] ? std::exp(-k / 0.07) : 0.0);
            }
        }
        const double first_vel = groups[i].notes.front().vel, last_vel = groups[i].notes.back().vel;
        fill_max(amp, a0, std::max(a0, fidx(s0)), first_vel);
        const long e_i = std::min(Fn, fidx(std::max(e0, t)) + 1);
        fill_max(amp, std::min(e_i, Fn), a1, last_vel);
        if (tail > 0 && a1 > e_i)
            for (long f = e_i; f < a1; ++f) amp[size_t(f)] *= std::exp(-4.6 * double(f - e_i) * HOP_S / std::max(0.02, tail));
        if (!legato_prev[i]) {
            const long L = std::min(Fn, a0 + long(attack / HOP_S) + 1) - a0;
            for (long k = 0; k < L; ++k) amp[size_t(a0 + k)] *= clip(double(k + 1) * HOP_S / std::max(attack, 0.005), 0.0, 1.0);
        }
    }
    // pitch line: hold through gaps, glide between legato notes
    Vec m = midi;
    long first = -1;
    for (long f = 0; f < Fn; ++f)
        if (!std::isnan(midi[size_t(f)])) { first = f; break; }
    if (first < 0) {
        std::fill(m.begin(), m.end(), 57.0);
    } else {
        for (long f = 0; f < first; ++f) m[size_t(f)] = midi[size_t(first)];
        for (long f = first + 1; f < Fn; ++f)
            if (std::isnan(m[size_t(f)])) m[size_t(f)] = m[size_t(f - 1)];
    }
    const double glide = p.f("glide", 0.08) * (1.0 - robot);
    const long gl = long(glide / HOP_S);
    if (gl >= 2) m = conv_edge_valid(m, hann_norm(size_t(2 * gl + 1)));
    Vec semi = m;
    const double human = 1.0 - robot;
    const double scoop = p.f("scoop", 0.5);
    for (long f = 0; f < Fn; ++f) semi[size_t(f)] -= scoop * scoop_env[size_t(f)] * human;
    const double depth = p.f("vibrato", 30.0) / 100.0 * human;
    if (depth > 0) {
        const double rate0 = p.f("vib_rate", 5.5);
        const double ph1 = rng.random() * 6.28, ph0 = rng.random() * 6.28;
        double acc = 0.0;
        for (long f = 0; f < Fn; ++f) {
            acc += rate0 * (1.0 + 0.04 * std::sin(TWO_PI * 0.23 * double(f) * HOP_S + ph1));
            semi[size_t(f)] += depth * vib_env[size_t(f)] * std::sin(TWO_PI * acc * HOP_S + ph0);
        }
    }
    const double jit = p.f("jitter", 0.3) * human;
    if (jit > 0) {
        Vec r(static_cast<size_t>(Fn));
        for (auto& v : r) v = rng.normal();
        r = convolve_same(r, hann_norm(31));
        double mu = 0.0, sd = 0.0;
        for (double v : r) mu += v;
        mu /= double(Fn);
        for (double v : r) sd += (v - mu) * (v - mu);
        sd = std::sqrt(sd / double(Fn));
        for (long f = 0; f < Fn; ++f) semi[size_t(f)] += jit * 0.35 * r[size_t(f)] / (sd + 1e-9) * 0.25;
    }
    Score sc;
    sc.segs = std::move(segs);
    sc.f0.resize(size_t(Fn));
    for (long f = 0; f < Fn; ++f) sc.f0[size_t(f)] = 440.0 * std::pow(2.0, (semi[size_t(f)] - 69.0) / 12.0);
    sc.amp = amp;
    for (auto& v : sc.amp) v = clip(v, 0.0, 1.5);
    sc.dur = dur_total;
    return sc;
}

// ============================================================================ speak
namespace {

double pause_of(const std::string& punct) {
    static const std::map<std::string, double> P = {{",", 0.20}, {";", 0.28}, {":", 0.28}, {".", 0.42},
                                                    {"!", 0.42}, {"?", 0.42}, {"\n", 0.45}};
    auto it = P.find(punct);
    return it == P.end() ? 0.3 : it->second;
}

struct WordSegs { std::vector<Seg> segs; double t_end; std::optional<std::pair<double, double>> accent; };

WordSegs word_segs(const std::vector<Phone>& phones, double t, double speed, bool func, bool final_) {
    WordSegs r;
    long last_v = -1;
    for (size_t i = 0; i < phones.size(); ++i)
        if (is_vowel(phones[i].first)) last_v = long(i);
    for (size_t i = 0; i < phones.size(); ++i) {
        const auto& [sym, st] = phones[i];
        const Ph* ph = find_ph(sym);
        if (!ph) continue;
        double d = ph->dur;
        const bool vow = is_vowel(sym);
        if (vow) {
            d *= st == 1 ? 1.15 : st == 2 ? 1.0 : 0.62;
            if (func) d *= 0.75;
            if (final_ && long(i) == last_v) d *= 1.5;
        } else {
            const bool prev_c = i > 0 && !is_vowel(phones[i - 1].first);
            const bool next_c = i + 1 < phones.size() && !is_vowel(phones[i + 1].first);
            if (prev_c || next_c) d *= 0.8;
            if (final_ && long(i) > last_v) d *= 1.25;
        }
        d /= speed;
        double gain = (!vow || st == 1 || st == 2) ? 1.0 : 0.82;
        if (func) gain *= 0.88;
        auto dp = DIPH.find(sym);
        if (dp != DIPH.end()) {
            r.segs.push_back({dp->second.first, t, t + d * 0.6, gain, st});
            r.segs.push_back({dp->second.second, t + d * 0.6, t + d, gain * 0.95, st});
        } else {
            r.segs.push_back({sym, t, t + d, gain, st});
        }
        if (vow && st == 1 && !func && !r.accent) r.accent = std::make_pair(t, t + d);
        t += d;
    }
    r.t_end = t;
    return r;
}

}  // namespace

Score build_speech(const std::string& text, const Params& p, double base_hz, Rng& rng, double lead, double tail) {
    const double speed = std::max(0.1, p.f("speed", 1.0)), inton = p.f("intonation", 1.0);
    const double robot = p.f("robot", 0.0);
    const auto items = phrase_words(text);
    struct Phrase { std::vector<std::pair<std::string, std::vector<Phone>>> words; std::string punct; };
    std::vector<Phrase> phrases;
    Phrase cur;
    for (const auto& it : items) {
        if (it.punct) {
            if (!cur.words.empty()) {
                cur.punct = it.word;
                phrases.push_back(cur);
                cur = Phrase();
            } else if (!phrases.empty()) {
                phrases.back().punct = it.word;
            }
        } else if (!it.phones.empty()) {
            cur.words.push_back({it.word, it.phones});
        }
    }
    if (!cur.words.empty()) {
        cur.punct = ".";
        phrases.push_back(cur);
    }
    double t = lead;
    std::vector<Seg> segs;
    struct Plan { double p0, p1; std::vector<std::pair<double, double>> accents; std::string punct; };
    std::vector<Plan> plan;
    for (const auto& ph : phrases) {
        const double p0 = t;
        std::vector<std::pair<double, double>> accents;
        for (size_t j = 0; j < ph.words.size(); ++j) {
            const bool func = is_function_word(ph.words[j].first) && ph.words.size() > 1;
            auto ws = word_segs(ph.words[j].second, t, speed, func, j == ph.words.size() - 1);
            segs.insert(segs.end(), ws.segs.begin(), ws.segs.end());
            t = ws.t_end;
            if (ws.accent) accents.push_back(*ws.accent);
        }
        if (accents.empty())
            for (const auto& s : segs)
                if (s.t0 >= p0 && is_vowel(s.sym)) { accents.push_back({s.t0, s.t1}); break; }
        plan.push_back({p0, t, accents, ph.punct});
        t += pause_of(ph.punct) / speed;
    }
    const double dur = t + tail;
    const size_t Fn = frames_for(dur);
    Vec semi(Fn, 0.0), amp(Fn, 1.0);
    for (const auto& pl : plan) {
        const double span = std::max(0.2, pl.p1 - pl.p0);
        const double rng_x = pl.punct == "!" ? 1.45 : 1.0;
        const double pend = pl.p1 + pause_of(pl.punct) / speed;
        std::vector<char> m(Fn);
        for (size_t f = 0; f < Fn; ++f) {
            const double ft = double(f) * HOP_S;
            m[f] = ft >= pl.p0 - 0.1 && ft <= pend;
            if (m[f]) semi[f] = inton * (1.6 - 3.2 * clip((ft - pl.p0) / span, 0.0, 1.0));   // declination
        }
        for (size_t i = 0; i < pl.accents.size(); ++i) {
            const auto [a, b] = pl.accents[i];
            const double h = (i == 0 ? 4.0 : 2.6) * inton * rng_x *
                             ((i == pl.accents.size() - 1 && pl.punct != "?") ? 0.85 : 1.0);
            const double c = 0.5 * (a + b), w = std::max(0.08, 0.5 * (b - a) + 0.07);
            for (size_t f = 0; f < Fn; ++f)
                if (m[f]) {
                    const double z = (double(f) * HOP_S - c) / w;
                    semi[f] += h * std::exp(-0.5 * z * z);
                }
        }
        for (size_t f = 0; f < Fn; ++f) {
            const double ft = double(f) * HOP_S;
            if (ft > pl.p1 - 0.35 && ft <= pl.p1 + 0.15) {
                const double x = clip((ft - (pl.p1 - 0.35)) / 0.35, 0.0, 1.0);
                if (pl.punct == "?") semi[f] += inton * 6.0 * std::pow(x, 1.5);
                else if (pl.punct == "." || pl.punct == "!" || pl.punct == "\n") semi[f] -= inton * 2.5 * x;
            }
            if (ft > pl.p1 - 0.25 && ft <= pl.p1) amp[f] *= 1.0 - 0.3 * clip((ft - (pl.p1 - 0.25)) / 0.25, 0.0, 1.0);
        }
    }
    Vec jit(Fn);
    for (auto& v : jit) v = rng.normal();
    jit = convolve_same(jit, hann_norm(25));
    const double jg = 0.9 * (0.4 + 0.6 * p.f("jitter", 0.3)) * (1.0 - robot);
    for (size_t f = 0; f < Fn; ++f) {
        semi[f] += jit[f] * jg;
        if (robot > 0) semi[f] *= 1.0 - robot;
    }
    Score sc;
    sc.segs = std::move(segs);
    sc.f0.resize(Fn);
    for (size_t f = 0; f < Fn; ++f) sc.f0[f] = base_hz * std::pow(2.0, semi[f] / 12.0);
    sc.amp = amp;
    sc.dur = dur;
    for (const auto& pl : plan) {
        sc.phrases.push_back({std::round(pl.p0 * 1000) / 1000, std::round(pl.p1 * 1000) / 1000});
        sc.phrase_marks += pl.punct.empty() ? "." : pl.punct.substr(0, 1);
    }
    return sc;
}

Score speech_from_words(const std::vector<TimedWord>& words, const Vec* f0_track, const Vec* energy, const Params& p,
                        double base_hz, double dur, double keep_pitch, Rng& rng) {
    (void)p;
    (void)rng;
    std::vector<Seg> segs;
    double end = 0.0;
    for (const auto& w : words) {
        std::string tx = lower(w.text);
        const size_t a = tx.find_first_not_of(" .,!?;:\"'"), b = tx.find_last_not_of(" .,!?;:\"'");
        tx = a == std::string::npos ? "" : tx.substr(a, b - a + 1);
        const auto ph = hyphen_phones(tx);
        if (ph.empty() || w.t1 <= w.t0) continue;
        const auto ws = word_segs(ph, 0.0, 1.0, false, false);
        if (ws.segs.empty()) continue;
        const double k = (w.t1 - w.t0) / std::max(1e-3, ws.t_end);
        for (const auto& s : ws.segs) segs.push_back({s.sym, w.t0 + s.t0 * k, w.t0 + s.t1 * k, s.gain, s.stress});
        end = std::max(end, w.t1);
    }
    dur = std::max(dur, end + 0.3);
    const size_t Fn = frames_for(dur);
    Vec f0(Fn, base_hz), amp(Fn, 1.0);
    bool have_pitch = false;
    if (f0_track)
        for (double v : *f0_track) have_pitch = have_pitch || v > 0;
    if (have_pitch) {
        Vec st, sv;
        for (size_t i = 0; i < f0_track->size(); ++i)
            if ((*f0_track)[i] > 0) {
                st.push_back(double(i) * HOP_S);
                sv.push_back(12.0 * std::log2((*f0_track)[i] / 440.0));
            }
        Vec ft(Fn);
        for (size_t f = 0; f < Fn; ++f) ft[f] = double(f) * HOP_S;
        Vec semi = interp(ft, st, sv, sv.front(), sv.back());
        semi = conv_edge_valid(semi, hann_norm(7));
        const double med = median(sv), target = 12.0 * std::log2(base_hz / 440.0);
        for (size_t f = 0; f < Fn; ++f) f0[f] = 440.0 * std::pow(2.0, (semi[f] - (med - target) * (1.0 - keep_pitch)) / 12.0);
    }
    if (energy && !energy->empty()) {
        double mx = 0.0;
        for (double v : *energy) mx = std::max(mx, v);
        Vec et(energy->size()), ev(energy->size()), ft(Fn);
        for (size_t i = 0; i < energy->size(); ++i) {
            et[i] = double(i) * HOP_S;
            ev[i] = (*energy)[i] / (mx + 1e-12);
        }
        for (size_t f = 0; f < Fn; ++f) ft[f] = double(f) * HOP_S;
        const Vec e = interp(ft, et, ev, ev.front(), ev.back());
        for (size_t f = 0; f < Fn; ++f) amp[f] = clip(std::pow(std::max(0.0, e[f]), 0.35) * 1.15, 0.25, 1.0);
    }
    Score sc;
    sc.segs = std::move(segs);
    sc.f0 = f0;
    sc.amp = amp;
    sc.dur = dur;
    return sc;
}

// ============================================================================ listen
namespace {
const double MAJ[12] = {6.35, 2.23, 3.48, 2.33, 4.38, 4.09, 2.52, 5.19, 2.39, 3.66, 2.29, 2.88};   // Krumhansl-Kessler
const double MIN[12] = {6.33, 2.68, 3.52, 5.38, 2.60, 3.53, 2.54, 4.75, 3.98, 2.69, 3.34, 3.17};

double to_midi(double hz) { return 69.0 + 12.0 * std::log2(std::max(hz, 1e-6) / 440.0); }

std::optional<std::pair<int, bool>> parse_key_opt(const std::string& key) {
    const std::string k = trim(key);
    if (k.empty() || lower(k) == "auto") return std::nullopt;
    const bool minor = k.size() > 1 && k.back() == 'm';
    const std::string root = minor ? k.substr(0, k.size() - 1) : k;
    for (size_t i = 0; i < NOTE_NAMES.size(); ++i)
        if (NOTE_NAMES[i] == root) return std::make_pair(int(i), minor);
    throw PluginError("key must be auto or like C, F#, Am; got " + key.substr(0, 16));
}

Vec snap_key(const Vec& midi, int tonic, bool minor, const std::string& scale) {
    return snap_targets(midi, scale_set(tonic, scale.empty() ? (minor ? "minor" : "major") : scale));
}

double span_pitch(const Analysis& ana, double t0, double t1) {
    const long n = long(ana.hz.size());
    const long a = long(t0 / HOP_S), b = long(t1 / HOP_S) + 1;
    const long a2 = a + (b - a) / 6, b2 = b - (b - a) / 6;
    Vec seg;
    for (long i = std::max(0L, a2); i < std::min(n, std::max(a2 + 1, b2)); ++i)
        if (ana.hz[size_t(i)] > 0) seg.push_back(to_midi(ana.hz[size_t(i)]));
    if (seg.size() < 3) {
        seg.clear();
        for (long i = std::max(0L, a); i < std::min(n, b); ++i)
            if (ana.hz[size_t(i)] > 0) seg.push_back(to_midi(ana.hz[size_t(i)]));
    }
    return seg.empty() ? NAN : median(seg);
}

int vel_of(const Analysis& ana, double t0, double t1, double peak) {
    const long n = long(ana.energy.size());
    const long a = std::max(0L, long(t0 / HOP_S)), b = std::min(n, long(t1 / HOP_S) + 1);
    double mx = -1.0;
    for (long i = a; i < b; ++i) mx = std::max(mx, ana.energy[size_t(i)]);
    const double lv = (b > a && peak > 0) ? mx / peak : 0.5;
    return int(clip(60.0 + 60.0 * std::pow(std::max(0.0, lv), 0.6), 40.0, 127.0));
}

struct Item { double t0, t1, m; int vel; };

std::vector<MelodyNote> quantize(const std::vector<Item>& items, double bpm, double grid, bool q) {
    const double bps = bpm / 60.0;
    std::vector<MelodyNote> notes;
    double last_end = -1e9;
    auto r4 = [](double v) { return std::round(v * 1e4) / 1e4; };
    for (const auto& it : items) {
        double b0 = it.t0 * bps, b1 = it.t1 * bps;
        if (q && grid > 0) {
            b0 = std::nearbyint(b0 / grid) * grid;
            b1 = std::max(b0 + grid, std::nearbyint(b1 / grid) * grid);
            if (b0 < last_end - 1e-6) {
                b0 = last_end;
                b1 = std::max(b1, b0 + grid);
            }
        } else {
            b0 = std::max(b0, last_end);
            b1 = std::max(b1, b0 + 0.05);
        }
        notes.push_back({r4(b0), r4(b1 - b0), int(it.m), it.vel});
        last_end = b1;
    }
    return notes;
}

double peak_of(const Vec& e) {
    double mx = 0.0;
    for (double v : e) mx = std::max(mx, v);
    return mx > 0 ? mx : 1.0;
}
}  // namespace

std::string Melody::key() const { return NOTE_NAMES[size_t(((tonic % 12) + 12) % 12)] + (minor ? "m" : ""); }

Analysis analyze(const Vec& m, int sr, double fmin, double fmax) {
    const PitchTrack tr = detect_pitch(m, sr, fmin, fmax, 256);
    Analysis a;
    a.dur = double(m.size()) / sr;
    const size_t Fn = size_t(std::ceil(a.dur / HOP_S)) + 1;
    std::vector<double> t_src(tr.centers.size());
    for (size_t i = 0; i < t_src.size(); ++i) t_src[i] = double(tr.centers[i]) / sr;
    std::vector<char> v(Fn, 0);
    a.hz.assign(Fn, 0.0);
    for (size_t f = 0; f < Fn && !t_src.empty(); ++f) {
        const double ft = double(f) * HOP_S;
        size_t fi = size_t(std::lower_bound(t_src.begin(), t_src.end(), ft) - t_src.begin());
        fi = std::min(fi, t_src.size() - 1);
        v[f] = tr.voiced[fi];
        a.hz[f] = v[f] ? tr.f0[fi] : 0.0;
    }
    const Vec env = env_follow(m, sr, 20.0);   // loudness (rms per 5 ms, 20 ms window)
    a.energy.resize(Fn);
    for (size_t f = 0; f < Fn; ++f)
        a.energy[f] = env.empty() ? 0.0 : env[std::min(env.size() - 1, size_t(double(f) * HOP_S * sr))];
    if (Fn > 5) {   // remove isolated voiced blips
        Vec vf(Fn);
        for (size_t f = 0; f < Fn; ++f) vf[f] = v[f] ? 1.0 : 0.0;
        const Vec k = convolve_same(vf, Vec(5, 0.2));
        for (size_t f = 0; f < Fn; ++f)
            if (!(v[f] && k[f] > 0.5)) a.hz[f] = 0.0;
    }
    return a;
}

KeyGuess detect_key(const std::vector<double>& midis, const std::vector<double>& weights) {
    double pc[12] = {0};
    double tot = 0.0;
    for (size_t i = 0; i < midis.size() && i < weights.size(); ++i)
        if (std::isfinite(midis[i])) {
            const int k = ((int(std::nearbyint(midis[i])) % 12) + 12) % 12;
            pc[k] += weights[i];
            tot += weights[i];
        }
    KeyGuess best;
    if (tot <= 0) return best;
    auto corr = [&](const double* prof, int t) {
        double mx = 0, my = 0;
        for (int i = 0; i < 12; ++i) { mx += prof[((i - t) % 12 + 12) % 12]; my += pc[i]; }
        mx /= 12; my /= 12;
        double sxy = 0, sxx = 0, syy = 0;
        for (int i = 0; i < 12; ++i) {
            const double x = prof[((i - t) % 12 + 12) % 12] - mx, y = pc[i] - my;
            sxy += x * y; sxx += x * x; syy += y * y;
        }
        return sxy / (std::sqrt(sxx * syy) + 1e-300);
    };
    bool first = true;
    for (int t = 0; t < 12; ++t)
        for (int mi = 0; mi < 2; ++mi) {
            const double r = corr(mi ? MIN : MAJ, t);
            if (first || r > best.score) {
                best = {t, mi == 1, r};
                first = false;
            }
        }
    return best;
}

Melody melody_from_words(const std::vector<TimedWord>& words, const Analysis& ana, double bpm, const std::string& key,
                         const std::string& scale, double grid_beats, bool quant, int transpose) {
    Melody out;
    std::vector<Item> items;
    std::vector<Syl> isyl;
    std::vector<std::string> toks;
    const double peak = peak_of(ana.energy);
    const long En = long(ana.energy.size());
    for (const auto& w : words) {
        std::vector<Syl> syl;
        for (const auto& t : text_syllables(w.text))
            if (t.kind == LyricTok::SYL) syl.push_back(t.syl);
        double t0 = w.t0, t1 = w.t1;
        if (syl.empty() || t1 <= t0) continue;
        const long a = long(t0 / HOP_S), b = long(t1 / HOP_S) + 1;   // trim the span to where there is sound
        long lo = -1, hi = -1;
        for (long i = std::max(0L, a); i < std::min(En, b); ++i)
            if (ana.energy[size_t(i)] > 0.08 * peak) {
                if (lo < 0) lo = i - a;
                hi = i - a;
            }
        if (lo >= 0) {
            t0 = double(a + lo) * HOP_S;
            t1 = std::max(double(a + hi + 1) * HOP_S, t0 + 0.06);
        }
        Vec wts;
        for (const auto& s : syl) {
            double cons = 0.0;
            for (const auto& c : s.onset)
                if (find_ph(c)) cons += find_ph(c)->dur;
            for (const auto& c : s.coda)
                if (find_ph(c)) cons += find_ph(c)->dur;
            const Ph* nuc = find_ph(s.nuc);
            wts.push_back((nuc ? nuc->dur : 0.1) * (s.stress == 1 ? 1.35 : 1.0) + 0.4 * cons);
        }
        const double ws = std::accumulate(wts.begin(), wts.end(), 0.0);
        double cum = 0.0;
        for (size_t i = 0; i < syl.size(); ++i) {
            const double s0 = t0 + (t1 - t0) * cum / ws;
            cum += wts[i];
            const double s1 = t0 + (t1 - t0) * cum / ws;
            items.push_back({s0, s1, span_pitch(ana, s0, s1), vel_of(ana, s0, s1, peak)});
            isyl.push_back(syl[i]);
        }
        toks.push_back(w.text);
    }
    if (items.empty()) return out;
    std::vector<double> m(items.size());
    for (size_t i = 0; i < items.size(); ++i) m[i] = items[i].m;
    long first = -1;
    for (size_t i = 0; i < m.size(); ++i)
        if (std::isfinite(m[i])) { first = long(i); break; }
    if (first < 0) std::fill(m.begin(), m.end(), 57.0);
    else {
        for (long i = 0; i < first; ++i) m[size_t(i)] = m[size_t(first)];
        for (size_t i = size_t(first) + 1; i < m.size(); ++i)
            if (!std::isfinite(m[i])) m[i] = m[i - 1];
    }
    auto k = parse_key_opt(key);
    if (!k) {
        std::vector<double> w;
        for (const auto& it : items) w.push_back(it.t1 - it.t0);
        const KeyGuess g = detect_key(m, w);
        k = std::make_pair(g.tonic, g.minor);
    }
    const Vec sn = snap_key(Vec(m.begin(), m.end()), k->first, k->second, scale);
    for (size_t i = 0; i < items.size(); ++i) items[i].m = sn[i] + transpose;
    out.notes = quantize(items, bpm, grid_beats, quant);
    for (const auto& t : toks) out.lyrics += (out.lyrics.empty() ? "" : " ") + t;
    out.tonic = k->first;
    out.minor = k->second;
    out.syllables = int(items.size());
    for (const auto& s : isyl) out.per_note.push_back(s.i == 0 ? s.word : "-");
    return out;
}

Melody melody_from_pitch(const Analysis& ana, double bpm, const std::string& key, const std::string& scale,
                         double grid_beats, bool quant, int transpose, int want) {
    const double min_note = 0.09;
    const size_t n = ana.hz.size();
    Vec mid(n, NAN), sm(n, NAN);
    for (size_t i = 0; i < n; ++i)
        if (ana.hz[i] > 0) mid[i] = to_midi(ana.hz[i]);
    for (size_t i = 0; i < n; ++i) {   // median smooth inside voiced runs
        if (!(ana.hz[i] > 0)) continue;
        Vec w;
        for (size_t j = i >= 4 ? i - 4 : 0; j < std::min(n, i + 5); ++j)
            if (std::isfinite(mid[j])) w.push_back(mid[j]);
        sm[i] = median(w);
    }
    auto k = parse_key_opt(key);
    if (!k) {
        std::vector<double> vals;
        for (double v : sm)
            if (std::isfinite(v)) vals.push_back(v);
        const KeyGuess g = detect_key(vals, std::vector<double>(vals.size(), 1.0));
        k = std::make_pair(g.tonic, g.minor);
    }
    Vec filled(n);
    for (size_t i = 0; i < n; ++i) filled[i] = std::isfinite(sm[i]) ? sm[i] : 60.0;
    const Vec sn = snap_key(filled, k->first, k->second, scale);
    Vec q(n);
    for (size_t i = 0; i < n; ++i) q[i] = std::isfinite(sm[i]) ? sn[i] : NAN;
    auto runs = [](const Vec& v) {
        std::vector<std::tuple<double, size_t, size_t>> out;
        size_t i = 0;
        while (i < v.size()) {
            size_t j = i;
            while (j + 1 < v.size() && ((std::isnan(v[i]) && std::isnan(v[j + 1])) || v[j + 1] == v[i])) ++j;
            out.emplace_back(v[i], i, j + 1);
            i = j + 1;
        }
        return out;
    };
    const auto r0 = runs(q);
    for (size_t r = 1; r < r0.size(); ++r) {   // absorb blips shorter than 60 ms into the previous pitch
        const auto [v0, a0, b0] = r0[r];
        if (std::isfinite(v0) && b0 - a0 < 12 && std::isfinite(std::get<0>(r0[r - 1])))
            for (size_t i = a0; i < b0; ++i) q[i] = std::get<0>(r0[r - 1]);
    }
    std::vector<Item> items;
    const double peak = peak_of(ana.energy);
    for (const auto& [val, a0, b0] : runs(q)) {
        const double t0 = double(a0) * HOP_S, t1 = double(b0) * HOP_S;
        if (std::isfinite(val) && t1 - t0 >= min_note) items.push_back({t0, t1, val + transpose, vel_of(ana, t0, t1, peak)});
    }
    std::vector<Item> merged;   // merge same-pitch neighbours across tiny gaps
    for (const auto& it : items) {
        if (!merged.empty() && it.m == merged.back().m && it.t0 - merged.back().t1 < 0.06) merged.back().t1 = it.t1;
        else merged.push_back(it);
    }
    while (want > 0 && int(merged.size()) < want && !merged.empty()) {   // split the longest note until `want`
        size_t L = 0;
        for (size_t i = 1; i < merged.size(); ++i)
            if (merged[i].t1 - merged[i].t0 > merged[L].t1 - merged[L].t0) L = i;
        const Item a = merged[L];
        if (a.t1 - a.t0 < 2 * min_note) break;
        const double mid_t = 0.5 * (a.t0 + a.t1);
        Item b = a;
        merged[L].t1 = mid_t;
        b.t0 = mid_t;
        merged.insert(merged.begin() + long(L) + 1, b);
    }
    Melody out;
    out.notes = quantize(merged, bpm, grid_beats, quant);
    out.tonic = k->first;
    out.minor = k->second;
    return out;
}

namespace {
std::string vlq(long n) {
    n = std::max(0L, n);
    std::string out(1, char(n & 0x7F));
    n >>= 7;
    while (n) {
        out.insert(out.begin(), char((n & 0x7F) | 0x80));
        n >>= 7;
    }
    return out;
}
std::string latin1(const std::string& s, size_t maxlen) {   // printable ASCII; anything else becomes '?'
    std::string o;
    for (unsigned char c : s) {
        if (o.size() >= maxlen) break;
        o += (c >= 0x20 && c < 0x7F) ? char(c) : '?';
    }
    return o;
}
}  // namespace

void write_midi(const std::string& path, const std::vector<MelodyNote>& notes, double bpm,
                const std::vector<std::string>& lyrics, const std::string& name, int ppq) {
    struct Ev { long t; int ord; std::string data; };
    std::vector<Ev> ev;
    for (size_t i = 0; i < notes.size(); ++i) {
        const auto& nt = notes[i];
        const long t0 = long(std::nearbyint(nt.t * ppq)), t1 = long(std::nearbyint((nt.t + nt.d) * ppq));
        if (i < lyrics.size() && !lyrics[i].empty()) {
            const std::string txt = latin1(lyrics[i], 60);
            ev.push_back({t0, 0, std::string("\xff\x05", 2) + vlq(long(txt.size())) + txt});
        }
        ev.push_back({t0, 1, std::string{char(0x90), char(nt.pitch & 0x7F), char(std::max(1, nt.vel) & 0x7F)}});
        ev.push_back({std::max(t1, t0 + 1), -1, std::string{char(0x80), char(nt.pitch & 0x7F), char(0)}});
    }
    std::stable_sort(ev.begin(), ev.end(), [](const Ev& a, const Ev& b) { return a.t != b.t ? a.t < b.t : a.ord < b.ord; });
    const long tempo = long(60000000.0 / clip(bpm, 20.0, 300.0));
    const std::string nm = latin1(name, 60);
    std::string body = std::string("\x00\xff\x03", 3) + vlq(long(nm.size())) + nm + std::string("\x00\xff\x51\x03", 4);
    body += char((tempo >> 16) & 0xFF);
    body += char((tempo >> 8) & 0xFF);
    body += char(tempo & 0xFF);
    long last = 0;
    for (const auto& e : ev) {
        body += vlq(e.t - last) + e.data;
        last = e.t;
    }
    body += std::string("\x00\xff\x2f\x00", 4);
    auto be32 = [](uint32_t v) { return std::string{char(v >> 24), char(v >> 16), char(v >> 8), char(v)}; };
    auto be16 = [](uint16_t v) { return std::string{char(v >> 8), char(v)}; };
    std::ofstream f(path, std::ios::binary | std::ios::trunc);
    if (!f) throw PluginError("cannot write " + path);
    f << "MThd" << be32(6) << be16(0) << be16(1) << be16(uint16_t(ppq)) << "MTrk" << be32(uint32_t(body.size())) << body;
}

}  // namespace pmg::dsp::voice
