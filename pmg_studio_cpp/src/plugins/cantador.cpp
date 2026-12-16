// CANTADOR - a singing, sustaining lead guitar (Latin-rock lead: neck pickup through a cranked amp, long sustain,
// bends, slides, delayed vibrato) (port of pmg_dsp/plugins/cantador.py). One voice: a phrase is one continuous
// string whose pitch line carries the slides and bends; the clean string goes through fxlab's amplifier.
#include "pmg/plugins/kit.h"
#include "pmg/plugins/shared.h"

namespace pmg::dsp {
namespace {

using namespace kit;

class Cantador final : public MonoInstrument {
public:
    Cantador() {
        name = "cantador";
        label = "Cantador";
        style = "singing sustain lead guitar (Latin-rock lead style) with amp";
        description = "lead electric guitar that sings: pickup, pick, auto bends / slides / scoops, delayed vibrato, "
                      "sustainer and feedback bloom, built-in valve amp (gain, tone stack, cabinet), delay, reverb";
        roles = {"lead"};
        priority = "high";
        params = {
            P_enum("pickup", "neck", {"neck", "middle", "bridge"}, "PICKUP"),
            P_float("tone", 0.45, 0, 1, "", "TONE", false, "the guitar's tone knob"),
            P_float("pick", 0.5, 0, 1, "", "PICK", false, "pick attack"),
            P_float("expression", 0.6, 0, 1, "", "EXPRESS", false, "how often notes are bent or scooped into"),
            P_float("slide", 0.09, 0.01, 0.4, "s", "SLIDE", true),
            P_float("vib_depth", 0.4, 0, 1, "", "VIBRATO"),
            P_float("vib_rate", 5.4, 3, 8, "Hz", "V.RATE"),
            P_float("vib_delay", 0.22, 0.02, 1.0, "s", "V.DELAY", true),
            P_float("sustain", 0.6, 0, 1, "", "SUSTAIN"),
            P_float("bloom", 0.3, 0, 1, "", "BLOOM", false, "the octave feeding back on long notes"),
            P_enum("amp", "lead", {"clean", "crunch", "lead", "high"}, "AMP"),
            P_float("gain", 0.62, 0, 1, "", "GAIN"),
            P_float("bass", 0.5, 0, 1, "", "BASS"),
            P_float("mid", 0.7, 0, 1, "", "MID"),
            P_float("treble", 0.42, 0, 1, "", "TREBLE"),
            P_float("presence", 0.35, 0, 1, "", "PRES"),
            P_enum("cab", "1x12", {"1x12", "2x12", "4x12", "small"}, "CAB"),
            P_float("delay", 0.18, 0, 1, "", "DELAY"),
            P_enum("delay_time", "1/4", {"1/8", "1/8d", "1/4", "1/4d", "1/2"}, "D.TIME"),
            P_float("reverb", 0.2, 0, 1, "", "REVERB"),
            P_int("octave", 0, -1, 1, "OCT"),
            P_float("volume", 0.8, 0, 1, "", "VOLUME"),
        };
        presets = {
            {"Smooth Sustain", {}},
            {"Woman Tone", {{"tone", 0.15}, {"gain", 0.7}, {"treble", 0.3}, {"mid", 0.75}, {"presence", 0.15},
                            {"bloom", 0.2}}},
            {"Latin Fire", {{"gain", 0.78}, {"expression", 0.85}, {"vib_depth", 0.55}, {"mid", 0.8}, {"treble", 0.5},
                            {"bloom", 0.5}, {"delay", 0.25}, {"pick", 0.65}}},
            {"Blues Cry", {{"amp", "crunch"}, {"gain", 0.7}, {"pickup", "middle"}, {"expression", 0.8},
                           {"sustain", 0.4}, {"vib_rate", 6.0}, {"bloom", 0.1}, {"reverb", 0.25}}},
            {"Clean Jazz Box", {{"amp", "clean"}, {"gain", 0.3}, {"tone", 0.3}, {"sustain", 0.1}, {"bloom", 0.0},
                                {"expression", 0.25}, {"vib_depth", 0.2}, {"cab", "1x12"}, {"delay", 0.0},
                                {"reverb", 0.15}, {"pick", 0.35}}},
            {"Stadium Lead", {{"amp", "high"}, {"gain", 0.7}, {"pickup", "bridge"}, {"cab", "4x12"}, {"delay", 0.35},
                              {"delay_time", "1/4d"}, {"reverb", 0.3}, {"bloom", 0.45}, {"treble", 0.55},
                              {"presence", 0.5}}},
            {"Feedback Bloom", {{"sustain", 1.0}, {"bloom", 0.9}, {"gain", 0.8}, {"vib_depth", 0.5},
                                {"vib_delay", 0.35}}},
            {"Surf Twang", {{"amp", "clean"}, {"pickup", "bridge"}, {"tone", 0.85}, {"gain", 0.4}, {"sustain", 0.05},
                            {"bloom", 0.0}, {"expression", 0.2}, {"treble", 0.7}, {"reverb", 0.45}, {"delay", 0.1},
                            {"pick", 0.8}}},
        };
    }

    double release_s(const Params&) const override { return 0.25; }

    Stereo phrase(const Phrase& ph_in, const Params& p, RenderCtx& ctx) const override {
        const int sr = ctx.sr;
        const int64_t sd = ctx.seed.value_or(0);
        Rng rng(static_cast<uint64_t>((sd * 9176 + int64_t(ph_in[0].on * 1000) + ph_in[0].pitch) & 0x7FFFFFFF));
        const double t0 = ph_in[0].on;
        const size_t n = size_t((ph_in.back().off - t0 + 0.25) * sr);
        Phrase ph = ph_in;
        for (auto& e : ph) e.pitch += 12 * p.i("octave");
        std::vector<size_t> starts;
        const Vec midi = pitch_line(ph, sr, p.f("slide"), n, &starts);
        Vec cents(n, 0.0), since(n, 0.0), level(n, 0.0);
        for (size_t i = 0; i < ph.size(); ++i) {
            const auto& e = ph[i];
            const size_t s = starts[i];
            const size_t b = i + 1 < ph.size() ? starts[i + 1] : n;
            const double dur = e.off - e.on;
            const bool picked = i == 0 || !e.legato;
            const double v = std::max(1, std::min(127, e.vel)) / 127.0;
            if (picked) {
                for (size_t k = s; k < n; ++k) { since[k] = double(k - s) / sr; level[k] = 0.35 + 0.65 * v; }
                // a scoop: the accented, held note is bent up into from a fret or two below
                if (dur > 0.35 && v > 0.6 && rng.random() < p.f("expression") * 0.6) {
                    const size_t m = std::min(b - s, size_t((0.07 + 0.08 * rng.random()) * sr));
                    const double depth = rng.random() < 0.6 ? 100.0 : 200.0;
                    for (size_t k = 0; k < m; ++k)
                        cents[s + k] -= depth * std::pow(1.0 - double(k) / double(std::max<size_t>(1, m)), 1.6);
                }
            } else if (s < n) {   // a hammer-on / slide: softer, no pick
                const double lv = std::max(level[s], 0.3 + 0.5 * v);
                for (size_t k = s; k < n; ++k) level[k] = lv;
            }
            if (dur > p.f("vib_delay") + 0.12 && p.f("vib_depth") > 0) {   // vibrato grows in on held notes
                const size_t a = s + size_t(p.f("vib_delay") * sr);
                if (b > a + 16) {
                    const double rate = p.f("vib_rate") * (1.0 + 0.06 * rng.normal());
                    for (size_t k = a; k < b; ++k) {
                        const double tv = double(k - a) / sr;
                        cents[k] += std::sin(TWO_PI * rate * tv) * 38.0 * p.f("vib_depth") * clip(tv / 0.25, 0.0, 1.0);
                    }
                }
            }
        }
        Vec f(n), phase(n);
        double acc = 0.0;
        for (size_t k = 0; k < n; ++k) {
            f[k] = midi_hz(midi[k] + cents[k] / 100.0);
            acc += f[k];
            phase[k] = TWO_PI * acc / sr;
        }
        const double f_med = median(f);
        const int K = int(std::max(3.0, std::min(24.0, 6500.0 / f_med)));
        const std::string& pk = p.s("pickup");
        const double pu = pk == "neck" ? 0.26 : pk == "middle" ? 0.17 : 0.09;
        const double beta = 0.13 + 0.1 * (1.0 - p.f("pick"));
        const double tau0 = (2.2 + 4.5 * p.f("sustain")) * std::pow(220.0 / std::max(110.0, f_med), 0.4);
        const double hold = 0.12 + 0.5 * p.f("sustain");
        Vec x(n, 0.0);
        for (int k = 1; k <= K; ++k) {
            const double a = std::fabs(std::sin(PI * k * beta)) * std::fabs(std::sin(PI * k * pu)) / k;
            if (a < 1e-3) continue;
            const double tau = tau0 / (1.0 + 0.35 * (k - 1));
            const double fl = hold / (1.0 + 0.25 * std::pow(k - 1, 1.5));
            for (size_t i = 0; i < n; ++i) {
                double env = std::max(std::exp(-since[i] / tau), fl);
                if (k == 2 && p.f("bloom") > 0) env += p.f("bloom") * 1.4 * clip((since[i] - 0.5) / 1.2, 0.0, 1.0);
                x[i] += std::sin(k * phase[i]) * env * a;
            }
        }
        mul(x, level);
        if (p.f("pick") > 0)   // the pick: a short bright scrape at every picked note
            for (size_t i = 0; i < ph.size(); ++i) {
                if (i && ph[i].legato) continue;
                const size_t s = starts[i];
                if (s >= n) continue;
                const size_t m = std::min(n - s, size_t(0.01 * sr));
                if (m <= 8) continue;
                const Vec nz = smooth(rng.uniform_vec(m, -1, 1), 2);
                for (size_t k = 0; k < m; ++k)
                    x[s + k] += nz[k] * std::exp(-double(k) / (0.002 * sr)) * p.f("pick") * 0.7 * level[s];
            }
        const double end = std::round((ph.back().off - t0) * sr);
        const size_t fade = std::min<size_t>(n, 128);
        for (size_t i = 0; i < n; ++i) {
            const double t = double(i) / sr;
            if (double(i) >= end) x[i] *= std::exp(-(t - end / sr) / 0.04);
            x[i] *= clip(t / 0.002, 0.0, 1.0) * 0.3;
            if (i >= n - fade) x[i] *= 1.0 - double(i - (n - fade)) / double(std::max<size_t>(1, fade - 1));
        }
        return Stereo(x, x);
    }

    Stereo post(Stereo x, const Params& p, RenderCtx& ctx) const override {
        const int sr = ctx.sr;
        x = eq(x, {{"lp", 1200.0 + 5500.0 * p.f("tone"), 2}, {"peak", 3200.0, -2.0 + 6.0 * p.f("tone"), 1.2}}, sr);
        fxlab::AmpOpts a;
        a.model = p.s("amp"); a.gain = p.f("gain"); a.bass = p.f("bass"); a.mid = p.f("mid");
        a.treble = p.f("treble"); a.presence = p.f("presence"); a.master = 0.6; a.sag = 0.3;
        a.cab = p.s("cab"); a.mic = 0.45; a.sr = sr;
        x = fxlab::amplifier(x, a);
        if (p.f("delay") > 0)
            x = delay(x, DIVISIONS.at(p.s("delay_time")) * ctx.spb(), 0.35, p.f("delay") * 0.5, true, sr, 0.5);
        x = reverb(x, 0.55, p.f("reverb") * 0.5, 0.45, sr);
        return limit(scaled(std::move(x), p.f("volume") * 1.1));
    }
};

}  // namespace

PMG_PLUGIN_FACTORY(Cantador, make_cantador)

}  // namespace pmg::dsp
