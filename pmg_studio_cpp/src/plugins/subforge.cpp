// SUBFORGE - FM sub-bass creator with a warbler, distortion and EQ; TRAPLAYER - the kick + 808 layering tool
// (port of pmg_dsp/plugins/subforge.py). Both are one-voice instruments: overlapping notes glide.
#include "pmg/plugins/kit.h"
#include "pmg/plugins/shared.h"

namespace pmg::dsp {
namespace {

using namespace kit;

// octave-shift a pitch line into the sub register (the note name is kept)
Vec sub_register(Vec m, double lo = 28.0, double hi = 52.0) {
    const double ref = median(m);
    int shift = 0;
    while (ref + shift > hi) shift -= 12;
    while (ref + shift < lo) shift += 12;
    for (auto& v : m) v += shift;
    return m;
}

struct NoteEnvs { Vec env; std::vector<size_t> starts; size_t end; };

// per-sample amplitude for a phrase: each (re)triggered note starts attack / decay; the last end starts the release
NoteEnvs note_envs(const Phrase& ph, size_t n, int sr, double attack, double decay, double sustain, double release,
                   bool retrig) {
    const double t0 = ph[0].on;
    NoteEnvs r;
    r.env.assign(n, 0.0);
    for (const auto& e : ph) r.starts.push_back(size_t(std::max(0.0, std::round((e.on - t0) * sr))));
    r.end = size_t(std::max(0.0, std::round((ph.back().off - t0) * sr)));
    std::vector<size_t> seg;
    for (size_t i = 0; i < ph.size(); ++i)
        if (i == 0 || retrig || !ph[i].legato) seg.push_back(r.starts[i]);
    for (size_t j = 0; j < seg.size(); ++j) {
        const size_t s = seg[j];
        const size_t e = j + 1 < seg.size() ? seg[j + 1] : r.end;
        const size_t m = std::max<size_t>(1, e > s ? e - s : 0);
        for (size_t k = 0; k < m && s + k < n; ++k) {
            const double t = double(k) / sr;
            const double a = clip(t / std::max(attack, 1e-4), 0.0, 1.0);
            const double d = sustain + (1.0 - sustain) * std::exp(-std::max(t - attack, 0.0) / std::max(decay, 1e-3) * 4.6);
            r.env[s + k] = a * d;
        }
    }
    if (r.end < n) {
        const double last = r.end > 0 ? r.env[r.end - 1] : 0.0;
        for (size_t k = r.end; k < n; ++k)
            r.env[k] = last * std::exp(-double(k - r.end) / sr / std::max(release, 1e-3) * 4.6);
    }
    return r;
}

void fade_tail(Vec& x, size_t len = 128) {
    const size_t n = x.size(), fade = std::min(n, len);
    for (size_t i = n - fade; i < n; ++i) x[i] *= 1.0 - double(i - (n - fade)) / double(std::max<size_t>(1, fade - 1));
}

class SubForge final : public MonoInstrument {
public:
    SubForge() {
        name = "subforge";
        label = "SubForge";
        style = "FM sub-bass creator with warbler, distortion and EQ";
        description = "FM sub bass: carrier + 2 modulators (ratio, index, pluck, feedback), pitch drop, glide, warbler "
                      "(LFO on pitch / level / tone, free or synced), 5 distortions, 4-band EQ, small-speaker "
                      "harmonics";
        roles = {"bass", "sub"};
        priority = "low";
        params = {
            P_float("ratio", 1.0, 0.5, 8.0, "", "RATIO", false, "modulator 1 frequency, x the note"),
            P_float("index", 0.8, 0, 8, "", "INDEX", false, "FM amount held through the note"),
            P_float("pluck", 1.5, 0, 10, "", "PLUCK", false, "extra FM at the attack"),
            P_float("pluck_time", 0.12, 0.01, 1.5, "s", "P.TIME", true),
            P_float("ratio2", 2.0, 0.5, 12.0, "", "RATIO 2"),
            P_float("index2", 0.0, 0, 6, "", "INDEX 2"),
            P_float("feedback", 0.0, 0, 1, "", "FEEDBK", false, "modulator 1 feeds itself: growl"),
            P_float("drop", 6.0, 0, 36, "st", "DROP", false, "pitch drop at the attack"),
            P_float("drop_time", 0.035, 0.005, 0.4, "s", "D.TIME", true),
            P_float("glide", 0.07, 0, 0.6, "s", "GLIDE"),
            P_bool("retrig", false, "RETRIG", "legato notes start a new attack"),
            P_enum("register", "sub", {"sub", "as_written", "mid"}, "REGISTER"),
            P_enum("warb_target", "off", {"off", "pitch", "level", "tone", "all"}, "WARBLE"),
            P_enum("warb_sync", "1/8", fxlab::SYNC, "SYNC"),
            P_float("warb_rate", 5.0, 0.2, 20, "Hz", "RATE", true),
            P_float("warb_depth", 0.5, 0, 1, "", "DEPTH"),
            P_enum("warb_shape", "sine", {"sine", "triangle", "square", "random"}, "SHAPE"),
            P_enum("dist", "soft", {"off", "soft", "tube", "hard", "fold", "fuzz"}, "DIST"),
            P_float("drive", 0.25, 0, 1, "", "DRIVE"),
            P_float("harm", 0.3, 0, 1, "", "HARM", false, "harmonics so the bass is heard on small speakers"),
            P_float("eq_sub", 0.0, -12, 12, "dB", "SUB 55"),
            P_float("eq_punch", 0.0, -12, 12, "dB", "PUNCH 120"),
            P_float("eq_mid", 0.0, -12, 12, "dB", "MID"),
            P_float("eq_mid_f", 800.0, 200, 3000, "Hz", "MID F", true),
            P_float("eq_top", 0.0, -12, 12, "dB", "TOP 4K"),
            P_float("tone", 2500.0, 150, 12000, "Hz", "LOWPASS", true),
            P_float("attack", 0.004, 0.001, 0.2, "s", "A", true),
            P_float("decay", 1.2, 0.05, 6, "s", "D", true),
            P_float("sustain", 0.7, 0, 1, "", "S"),
            P_float("release", 0.12, 0.02, 2, "s", "R", true),
            P_float("vel_sens", 0.4, 0, 1, "", "VEL"),
            P_float("volume", 0.8, 0, 1, "", "VOLUME"),
        };
        presets = {
            {"Deep FM Sub", {}},
            {"Rubber Bounce", {{"index", 1.6}, {"pluck", 4.0}, {"pluck_time", 0.07}, {"decay", 0.22}, {"sustain", 0.15},
                               {"release", 0.05}, {"drop", 3.0}, {"glide", 0.0}, {"register", "as_written"},
                               {"harm", 0.45}, {"tone", 3200.0}, {"eq_punch", 3.0}}},
            {"Stutter Knock", {{"index", 0.5}, {"pluck", 6.0}, {"pluck_time", 0.03}, {"ratio", 2.0}, {"decay", 0.3},
                               {"sustain", 0.35}, {"drop", 14.0}, {"drop_time", 0.03}, {"dist", "tube"},
                               {"drive", 0.4}, {"eq_punch", 4.0}, {"release", 0.06}, {"glide", 0.03}}},
            {"Warble Sub", {{"warb_target", "pitch"}, {"warb_sync", "free"}, {"warb_rate", 5.5}, {"warb_depth", 0.45},
                            {"index", 0.4}, {"decay", 3.0}, {"sustain", 0.9}, {"glide", 0.12}}},
            {"Wobble Growl", {{"warb_target", "tone"}, {"warb_sync", "1/8"}, {"warb_depth", 0.9}, {"index", 3.0},
                              {"feedback", 0.5}, {"ratio", 1.0}, {"index2", 1.2}, {"ratio2", 3.0}, {"dist", "tube"},
                              {"drive", 0.5}, {"tone", 4500.0}, {"register", "as_written"}, {"sustain", 1.0},
                              {"eq_mid", 3.0}}},
            {"Glide 808-FM", {{"glide", 0.18}, {"drop", 9.0}, {"drop_time", 0.05}, {"decay", 2.5}, {"sustain", 0.5},
                              {"index", 0.3}, {"pluck", 2.0}, {"dist", "soft"}, {"drive", 0.45}, {"harm", 0.5}}},
            {"Reese Triplets", {{"warb_target", "all"}, {"warb_sync", "1/8t"}, {"warb_depth", 0.6}, {"index", 2.0},
                                {"ratio", 1.01}, {"feedback", 0.35}, {"dist", "fold"}, {"drive", 0.3},
                                {"tone", 1800.0}, {"sustain", 1.0}}},
            {"Clean Sine Floor", {{"index", 0.0}, {"pluck", 0.0}, {"dist", "off"}, {"harm", 0.1}, {"drop", 0.0},
                                  {"tone", 600.0}, {"sustain", 1.0}}},
            {"Fuzz Sub", {{"dist", "fuzz"}, {"drive", 0.55}, {"index", 1.0}, {"tone", 1400.0}, {"eq_sub", 3.0},
                          {"eq_top", -6.0}, {"harm", 0.6}}},
        };
    }

    double release_s(const Params& p) const override { return p.f("release") + 0.05; }
    double glide_s(const Params& p) const override { return p.f("glide"); }

    Stereo phrase(const Phrase& ph, const Params& p, RenderCtx& ctx) const override {
        const int sr = ctx.sr;
        const double t0 = ph[0].on;
        const size_t n = size_t((ph.back().off - t0 + p.f("release") + 0.05) * sr);
        Vec midi = pitch_line(ph, sr, p.f("glide"), n);
        if (p.s("register") == "sub") midi = sub_register(midi);
        else if (p.s("register") == "mid") midi = sub_register(midi, 40.0, 64.0);
        const NoteEnvs ne = note_envs(ph, n, sr, p.f("attack"), p.f("decay"), p.f("sustain"), p.f("release"),
                                      p.b("retrig"));
        Vec since(n, 0.0), vel(n, 0.0);
        for (size_t i = 0; i < ne.starts.size(); ++i) {
            const size_t s = ne.starts[i];
            const size_t b = i + 1 < ne.starts.size() ? ne.starts[i + 1] : n;
            const double vg = vel_gain(ph[i].vel, p.f("vel_sens"));
            for (size_t k = s; k < b && k < n; ++k) vel[k] = vg;
            if (i == 0 || p.b("retrig") || !ph[i].legato)
                for (size_t k = s; k < n; ++k) since[k] = double(k - s) / sr;
        }
        const std::string& wt = p.s("warb_target");
        const double wd = p.f("warb_depth");
        Vec lfo;
        if (wt != "off" && wd > 0) {
            const double hz = fxlab::lfo_rate(p.s("warb_sync"), p.f("warb_rate"), ctx.bpm);
            Vec ph_(n);
            for (size_t k = 0; k < n; ++k) ph_[k] = hz * (double(k) / sr + t0 + ctx.t0);
            lfo = fxlab::lfo_wave(p.s("warb_shape"), ph_, 0.4, ctx.seed.value_or(0));
            for (auto& v : lfo) v = v * 2.0 - 1.0;
        }
        const bool w_pitch = !lfo.empty() && (wt == "pitch" || wt == "all");
        const bool w_tone = !lfo.empty() && (wt == "tone" || wt == "all");
        const bool w_level = !lfo.empty() && (wt == "level" || wt == "all");
        Vec phase(n), idx(n);
        double acc = 0.0;
        for (size_t k = 0; k < n; ++k) {
            double cents = p.f("drop") * 100.0 * std::exp(-since[k] / p.f("drop_time"));
            if (w_pitch) cents += lfo[k] * 45.0 * wd;
            acc += midi_hz(midi[k] + cents / 100.0);
            phase[k] = TWO_PI * acc / sr;
            double ix = p.f("index") + p.f("pluck") * std::exp(-since[k] / p.f("pluck_time"));
            if (w_tone) ix = ix * (1.0 + lfo[k] * 0.9 * wd) + (lfo[k] + 1.0) * 1.5 * wd;
            idx[k] = ix;
        }
        const double ratio = p.f("ratio"), fb = p.f("feedback"), i2 = p.f("index2"), r2 = p.f("ratio2");
        const double harm = p.f("harm"), ptime = p.f("pluck_time");
        Vec x(n);
        for (size_t k = 0; k < n; ++k) {
            double m1 = std::sin(phase[k] * ratio);
            if (fb > 0)   // self-FM as a fixed-point iteration
                for (int it = 0; it < 4; ++it) m1 = std::sin(phase[k] * ratio + fb * 1.2 * m1);
            double mod = idx[k] * m1;
            if (i2 > 0) mod += i2 * std::sin(phase[k] * r2) * std::exp(-since[k] / (ptime * 3.0 + 0.05));
            double v = std::sin(phase[k] + mod);
            if (harm > 0) v += harm * (0.35 * std::sin(2.0 * phase[k]) + 0.2 * std::sin(3.0 * phase[k]));
            double amp = ne.env[k] * vel[k];
            if (w_level) amp *= 1.0 - 0.5 * wd * (1.0 + lfo[k]);
            x[k] = v * amp * 0.5;
        }
        fade_tail(x);
        return Stereo(x, x);
    }

    Stereo post(Stereo x, const Params& p, RenderCtx& ctx) const override {
        const double drive = p.f("drive");
        if (p.s("dist") != "off" && drive > 0)
            x = scaled(distort(scaled(std::move(x), 1.0 + 2.0 * drive), p.s("dist"), drive, 2), 0.5 / (0.5 + drive));
        x = eq(x, {{"hp", 24.0, 2}, {"loshelf", 55.0, p.f("eq_sub")}, {"peak", 120.0, p.f("eq_punch"), 1.1},
                   {"peak", p.f("eq_mid_f"), p.f("eq_mid"), 0.9}, {"hishelf", 4000.0, p.f("eq_top")},
                   {"lp", p.f("tone"), 2}}, ctx.sr);
        return limit(scaled(std::move(x), p.f("volume") * 1.2));
    }
};

class TrapLayer final : public MonoInstrument {
public:
    TrapLayer() {
        name = "traplayer";
        label = "TrapLayer";
        style = "kick + 808 layering tool for trap / hip hop hybrid kick-bass hits";
        description = "layered hybrid kick/bass: click, kick punch that sweeps into a tuned 808 sub (phase-locked), "
                      "optional kick body on top with the sub ducked, tail length, glide, grit for small speakers, "
                      "clipper glue";
        roles = {"bass", "sub"};
        priority = "low";
        params = {
            P_float("click", 0.4, 0, 1, "", "CLICK"),
            P_float("click_tone", 3500.0, 800, 9000, "Hz", "C.TONE", true),
            P_float("punch", 0.7, 0, 1, "", "PUNCH", false, "how far above the note the sweep starts"),
            P_float("punch_time", 0.045, 0.01, 0.25, "s", "P.TIME", true),
            P_float("kick", 0.5, 0, 1, "", "KICK", false, "a separate kick body layered on the hit"),
            P_float("kick_tune", 52.0, 35, 90, "Hz", "K.TUNE"),
            P_float("kick_decay", 0.14, 0.04, 0.6, "s", "K.DECAY", true),
            P_enum("kick_mode", "fixed", {"fixed", "note"}, "K.PITCH",
                   "fixed: the kick keeps its own pitch; note: it is tuned to each note"),
            P_float("duck", 0.5, 0, 1, "", "DUCK", false, "the sub dips under the kick body"),
            P_float("tail", 1.6, 0.1, 6, "s", "TAIL", true),
            P_float("sustain", 0.6, 0, 1, "", "HOLD", false, "how much of the sub holds while the note is down"),
            P_float("glide", 0.09, 0, 0.5, "s", "GLIDE"),
            P_enum("octave", "sub", {"sub", "as_written"}, "OCTAVE"),
            P_float("grit", 0.4, 0, 1, "", "GRIT", false, "saturation: harmonics a phone speaker can play"),
            P_float("knock", 0.3, 0, 1, "", "KNOCK", false, "a driven mid layer (150-800 Hz)"),
            P_float("clip", 0.5, 0, 1, "", "CLIP", false, "the clipper that glues the layers"),
            P_float("tone", 5000.0, 300, 12000, "Hz", "TONE", true),
            P_float("release", 0.08, 0.02, 1.5, "s", "RELEASE", true),
            P_float("vel_sens", 0.4, 0, 1, "", "VEL"),
            P_float("volume", 0.85, 0, 1, "", "VOLUME"),
        };
        presets = {
            {"Hybrid Knock", {}},
            {"Long Trap 808", {{"tail", 3.5}, {"sustain", 0.8}, {"kick", 0.3}, {"punch", 0.55}, {"grit", 0.5},
                               {"glide", 0.12}}},
            {"Punchy Short", {{"tail", 0.45}, {"sustain", 0.2}, {"kick", 0.8}, {"punch", 0.9}, {"click", 0.6},
                              {"duck", 0.6}, {"release", 0.04}}},
            {"Distorted Slap", {{"grit", 0.9}, {"knock", 0.7}, {"clip", 0.85}, {"kick", 0.6}, {"tone", 3000.0},
                                {"tail", 1.2}}},
            {"Clean Glide", {{"grit", 0.12}, {"knock", 0.0}, {"clip", 0.2}, {"kick", 0.25}, {"glide", 0.2},
                             {"tail", 2.4}, {"click", 0.2}}},
            {"Drill Slide", {{"glide", 0.28}, {"tail", 1.4}, {"punch", 0.5}, {"kick", 0.45}, {"grit", 0.45},
                             {"sustain", 0.85}}},
            {"Boom Bap Thud", {{"kick", 0.9}, {"kick_tune", 62.0}, {"kick_decay", 0.2}, {"tail", 0.35},
                               {"sustain", 0.1}, {"punch", 0.6}, {"click", 0.5}, {"grit", 0.3},
                               {"octave", "as_written"}, {"tone", 3500.0}}},
            {"Phone-Safe Knock", {{"grit", 0.7}, {"knock", 0.6}, {"tone", 7000.0}, {"kick", 0.6}, {"tail", 1.0},
                                  {"clip", 0.6}}},
        };
    }

    double release_s(const Params& p) const override { return p.f("release") + 0.05; }
    double glide_s(const Params& p) const override { return p.f("glide"); }

    Stereo phrase(const Phrase& ph, const Params& p, RenderCtx& ctx) const override {
        const int sr = ctx.sr;
        Rng& rng = ctx.rng;
        const double t0 = ph[0].on;
        const size_t n = size_t((ph.back().off - t0 + p.f("release") + 0.05) * sr);
        std::vector<size_t> starts;
        Vec midi = pitch_line(ph, sr, p.f("glide"), n, &starts);
        if (p.s("octave") == "sub") midi = sub_register(midi, 28.0, 46.0);
        std::vector<size_t> hits;   // legato notes glide, they do not re-hit
        for (size_t i = 0; i < ph.size(); ++i)
            if (i == 0 || !ph[i].legato) hits.push_back(i);
        Vec since(n, 10.0), gain(n, 1.0);
        for (size_t i : hits) {
            const size_t s = starts[i];
            const double vg = vel_gain(ph[i].vel, p.f("vel_sens"));
            for (size_t k = s; k < n; ++k) { since[k] = double(k - s) / sr; gain[k] = vg; }
        }
        const double end = std::round((ph.back().off - t0) * sr);
        const double punch = p.f("punch"), pt = p.f("punch_time"), sus = p.f("sustain"), tl = p.f("tail");
        const double kd = p.f("kick_decay"), dk = p.f("duck") * p.f("kick"), rl = p.f("release");
        Vec out(n), rel(n);
        double acc = 0.0;
        for (size_t k = 0; k < n; ++k) {
            const double sweep = midi_hz(midi[k]) * (1.0 + (2.0 + 9.0 * punch) * std::exp(-since[k] / pt * 4.6));
            acc += sweep;
            const double phase = TWO_PI * acc / sr;
            double tail = sus + (1.0 - sus) * std::exp(-since[k] / tl * 4.6);
            tail *= std::exp(-since[k] / (tl * 3.0));   // even a held sub fades in the end
            const double t = double(k) / sr;
            rel[k] = double(k) < end ? 1.0 : std::exp(-(t - end / sr) / rl * 4.6);
            const double duck = 1.0 - dk * std::exp(-since[k] / kd * 4.6);
            out[k] = std::sin(phase) * tail * duck * clip(since[k] / 0.002, 0.0, 1.0);
        }
        if (p.f("kick") > 0)   // the kick body: its own short thump
            for (size_t i : hits) {
                const size_t s = starts[i];
                if (s >= n) continue;
                const size_t m = std::min(n - s, size_t(kd * 1.6 * sr));
                if (m <= 8) continue;
                const double fk = p.s("kick_mode") == "fixed" ? p.f("kick_tune")
                                                              : midi_hz(sub_register(Vec{double(ph[i].pitch)}, 33, 45)[0]);
                double a2 = 0.0;
                for (size_t j = 0; j < m; ++j) {
                    const double tk = double(j) / sr;
                    a2 += fk * (1.0 + 2.6 * std::exp(-tk / 0.018));
                    out[s + j] += std::sin(TWO_PI * a2 / sr) * std::exp(-tk / kd * 4.6) * p.f("kick") * 0.9 * gain[s];
                }
            }
        if (p.f("click") > 0)
            for (size_t i : hits) {
                const size_t s = starts[i];
                if (s >= n) continue;
                const size_t m = std::min(n - s, size_t(0.012 * sr));
                if (m <= 8) continue;
                const Vec nz = rng.uniform_vec(m, -1, 1);
                for (size_t j = 0; j < m; ++j) {
                    const double tk = double(j) / sr;
                    out[s + j] += (std::sin(TWO_PI * p.f("click_tone") * tk) * 0.6 + nz[j] * 0.5) *
                                  std::exp(-tk / 0.0025) * p.f("click") * 0.5 * gain[s];
                }
            }
        for (size_t k = 0; k < n; ++k) out[k] *= gain[k] * rel[k] * 0.6;
        fade_tail(out);
        return Stereo(out, out);
    }

    Stereo post(Stereo x, const Params& p, RenderCtx& ctx) const override {
        const int sr = ctx.sr;
        const double grit = p.f("grit"), knock = p.f("knock"), cl = p.f("clip");
        if (grit > 0)
            x = scaled(shaper(scaled(std::move(x), 1.0 + 4.0 * grit), [](double v) { return tube_norm(v, 0.04, 0.2); }, 2),
                       1.0 / (1.0 + 1.2 * grit));
        if (knock > 0) {
            const Stereo mid = eq(x, {{"hp", 150.0, 2}, {"lp", 800.0, 2}}, sr);
            axpy(x, shaper(scaled(mid, 4.0 + 20.0 * knock), [](double v) { return std::tanh(v); }, 2), 0.22 * knock);
        }
        x = eq(x, {{"hp", 22.0, 2}, {"lp", p.f("tone"), 2}}, sr);
        if (cl > 0) {
            const double c = 1.0 - 0.6 * cl;
            x = scaled(shaper(x, [c](double v) {
                const double h = clip(v, -c, c);
                return h + 0.15 * std::tanh((v - h) * 3.0);
            }, 2), 0.8 / c);
        }
        return limit(scaled(std::move(x), p.f("volume")));
    }
};

}  // namespace

PMG_PLUGIN_FACTORY(SubForge, make_subforge)
PMG_PLUGIN_FACTORY(TrapLayer, make_traplayer)

}  // namespace pmg::dsp
