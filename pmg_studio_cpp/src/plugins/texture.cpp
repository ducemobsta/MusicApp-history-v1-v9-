// BRUSHKIT (a wire-brush snare kit made from noise) and NIGHTROOM (an ambience bed: city hum, distant cars, air,
// rain) -- what a SoundFont without a brush kit or an ambience recording lacks (port of pmg_dsp/plugins/texture.py).
//
// BrushKit keys: 40 swirl, 39 slap, 38 / 37 tap (any other key taps). NightRoom: a long note is a stretch of the
// room, re-struck every four bars by the composer so two takes overlap and it never loops.
#include "pmg/plugins/kit.h"

#include <random>

namespace pmg::dsp {
namespace {

using namespace kit;

double stdev(const Vec& x) {
    if (x.empty()) return 0.0;
    const double m = mean(x);
    double s = 0.0;
    for (double v : x) s += (v - m) * (v - m);
    return std::sqrt(s / double(x.size()));
}

// A band-pass of the noise (a high-pass then a low-pass around the centre).
Vec bp(const Vec& x, double centre, double q, int sr) {
    const double k = 1.0 + 1.0 / std::max(0.3, q);
    const Vec y = static_filter(x, std::max(40.0, centre / k), 0.0, "hp12", sr);
    return static_filter(y, std::min(0.45 * sr, centre * k), 0.0, "lp12", sr);
}
Vec bp(const Vec& x, const Vec& centre, double q, int sr) {
    const double k = 1.0 + 1.0 / std::max(0.3, q);
    const Vec lo = map(centre, [k](double c) { return std::max(40.0, c / k); });
    const Vec hi = map(centre, [k, sr](double c) { return std::min(0.45 * sr, c * k); });
    return tv_filter(tv_filter(x, lo, 0.0, "hp12", sr), hi, 0.0, "lp12", sr);
}

class BrushKit final : public Instrument {
public:
    BrushKit() {
        name = "brushkit";
        label = "BrushKit";
        style = "wire-brush snare kit (jazz / ballad brushes: swirl, slap, tap)";
        description = "a brush kit made from noise: a circling swirl, the flat slap with snare body and wires, the "
                      "bright tap; for a SoundFont with no brush kit";
        roles = {"drums"};
        drums = true;
        pitched = false;
        params = {
            P_float("swirl", 0.55, 0, 1, "", "SWIRL"),
            P_float("slap", 0.8, 0, 1, "", "SLAP"),
            P_float("tap", 0.6, 0, 1, "", "TAP"),
            P_float("tone", 3800.0, 1200, 9000, "Hz", "TONE", true),
            P_float("body", 0.35, 0, 1, "", "BODY"),
            P_float("wires", 0.5, 0, 1, "", "WIRES"),
            P_float("decay", 1.0, 0.4, 2.5, "", "DECAY", true),
            P_float("room", 0.18, 0, 1, "", "ROOM"),
            P_float("width", 0.4, 0, 1, "", "WIDTH"),
            P_float("vel_sens", 0.7, 0, 1, "", "VEL"),
            P_float("volume", 0.85, 0, 1, "", "VOLUME"),
        };
        presets = {
            {"Jazz Brushes", {}},
            {"Soft Brushes", {{"tone", 2600.0}, {"slap", 0.6}, {"body", 0.25}, {"wires", 0.35}, {"swirl", 0.65},
                              {"room", 0.25}}},
            {"Bright Brushes", {{"tone", 5600.0}, {"slap", 0.9}, {"tap", 0.75}, {"wires", 0.6}, {"room", 0.12}}},
            {"Ballad Swirl", {{"swirl", 0.85}, {"slap", 0.55}, {"tone", 3000.0}, {"decay", 1.4}, {"room", 0.3},
                              {"width", 0.6}}},
        };
    }

    double release_s(const Params&) const override { return 0.05; }

    Stereo voice(int pitch, double dur, int vel, const Params& p, RenderCtx& ctx) const override {
        const int sr = ctx.sr;
        Rng& rng = ctx.rng;
        const std::string kind = pitch == 40 ? "swirl" : pitch == 39 ? "slap" : "tap";
        const double g = vel_gain(vel, p.f("vel_sens")) * p.f("volume");
        const double tone = p.f("tone");
        Vec x;
        Stereo out;
        if (kind == "swirl") {
            const size_t n = size_t(std::max(0.3, dur) * sr);
            const double span = double(n) / sr;
            const double ph = rng.uniform(0, TWO_PI);
            const Vec t = tvec(n, sr);
            const Vec circle = map(t, [&](double tt) { return std::sin(TWO_PI * tt / span + ph); });
            x = bp(rng.normal_vec(n), map(circle, [tone](double c) { return tone * (0.75 + 0.25 * c); }), 1.2, sr);
            const Vec grain = smooth(rng.normal_vec(n), size_t(0.02 * sr));
            for (size_t i = 0; i < n; ++i) {
                const double env = std::pow(std::sin(PI * clip(t[i] / span, 0.0, 1.0)), 1.5);
                x[i] *= env * (1.0 + 0.25 * grain[i]) * p.f("swirl") * 0.22;
            }
            const Vec pos = scaled(circle, 0.35 * p.f("width"));
            const size_t fade = std::min(x.size(), size_t(0.004 * sr));
            const Vec fl = linspace(1, 0, fade);
            for (size_t i = 0; i < fade; ++i) x[x.size() - fade + i] *= fl[i];
            return pan(scaled(x, g), pos);
        }
        const bool slap = kind == "slap";
        const double dec = (slap ? 0.11 : 0.045) * p.f("decay");
        const size_t n = size_t((dec * 6 + 0.02) * sr);
        const Vec t = tvec(n, sr);
        const Vec att = map(t, [slap](double tt) { return clip(tt / (slap ? 0.004 : 0.0015), 0.0, 1.0); });
        x = bp(rng.normal_vec(n), tone * (slap ? 0.8 : 1.15), slap ? 1.4 : 1.8, sr);
        const double lvl = (slap ? p.f("slap") : p.f("tap")) * (slap ? 0.9 : 0.7);
        for (size_t i = 0; i < n; ++i) x[i] *= std::exp(-t[i] / dec) * att[i] * lvl;
        if (slap && p.f("body") > 0) {
            double acc = 0.0;
            for (size_t i = 0; i < n; ++i) {
                acc += 185.0 * (1 + 0.15 * std::exp(-t[i] / 0.01));
                x[i] += std::sin(TWO_PI * acc / sr) * std::exp(-t[i] / 0.05) * att[i] * p.f("body") * 0.35;
            }
        }
        if (p.f("wires") > 0) {
            const Vec wires = static_filter(rng.normal_vec(n), 2500.0, 0.0, "hp12", sr);
            const double k = p.f("wires") * (slap ? 0.18 : 0.08);
            for (size_t i = 0; i < n; ++i) x[i] += wires[i] * std::exp(-t[i] / (dec * 2.2)) * att[i] * k;
        }
        const double pos = rng.uniform(-1, 1) * 0.25 * p.f("width");
        const size_t fade = std::min(x.size(), size_t(0.004 * sr));
        const Vec fl = linspace(1, 0, fade);
        for (size_t i = 0; i < fade; ++i) x[x.size() - fade + i] *= fl[i];
        return pan(scaled(x, g), pos);
    }

    Stereo post(Stereo x, const Params& p, RenderCtx& ctx) const override {
        return p.f("room") > 0 ? reverb(x, 0.25, 0.5 * p.f("room"), 0.6, ctx.sr) : x;
    }
};

class NightRoom final : public Instrument {
public:
    NightRoom() {
        name = "nightroom";
        label = "NightRoom";
        style = "ambience bed (city night, distant traffic, rain on glass)";
        description = "the room a song sits in, made from noise: a low city hum, distant cars passing, air, or rain; "
                      "for a SoundFont with no ambience recording";
        roles = {"pad"};
        pitched = false;
        params = {
            P_float("hum", 0.7, 0, 1, "", "HUM"),
            P_float("cars", 0.6, 0, 1, "", "CARS"),
            P_float("rate", 5.0, 0, 20, "/min", "RATE"),
            P_float("air", 0.25, 0, 1, "", "AIR"),
            P_float("rain", 0.0, 0, 1, "", "RAIN"),
            P_float("tone", 700.0, 150, 4000, "Hz", "TONE", true),
            P_float("swell", 0.35, 0, 1, "", "SWELL"),
            P_float("width", 0.7, 0, 1, "", "WIDTH"),
            P_float("attack", 2.5, 0.05, 8, "s", "ATTACK", true),
            P_float("release", 3.0, 0.05, 8, "s", "RELEASE", true),
            P_float("volume", 0.8, 0, 1, "", "VOLUME"),
        };
        presets = {
            {"City Night", {}},
            {"Distant Traffic", {{"cars", 0.85}, {"rate", 8.0}, {"hum", 0.55}, {"air", 0.15}, {"tone", 550.0}}},
            {"Rain on Glass", {{"rain", 0.8}, {"cars", 0.2}, {"rate", 2.0}, {"hum", 0.45}, {"air", 0.1},
                               {"tone", 900.0}}},
            {"Empty Room", {{"hum", 0.5}, {"cars", 0.0}, {"air", 0.45}, {"tone", 400.0}, {"swell", 0.15}}},
        };
    }

    double release_s(const Params& p) const override { return p.f("release"); }

    static Vec filt(const Vec& x, double fc, const char* mode, int sr) {
        return x.size() <= STATIC_MAX ? static_filter(x, fc, 0.0, mode, sr) : tv_filter(x, fc, 0.0, mode, sr);
    }

    // One channel of the room: the hum, the air and the rain (the cars are added in stereo).
    Vec bed(Rng& rng, size_t n, const Params& p, int sr, double tone) const {
        Vec brown = cumsum(rng.normal_vec(n));
        const Vec sm = smooth(brown, size_t(0.5 * sr));   // leaky: no drift, still dark
        for (size_t i = 0; i < n; ++i) brown[i] -= sm[i];
        const double sb = stdev(brown) + 1e-9;
        for (auto& v : brown) v /= sb;
        Vec x = filt(brown, tone, "lp12", sr);
        x = scaled(x, p.f("hum") * 0.5 / (stdev(x) + 1e-9));
        if (p.f("air") > 0) {
            const Vec air = filt(rng.normal_vec(n), 5000.0, "hp12", sr);
            axpy(x, air, p.f("air") * 0.06 / (stdev(air) + 1e-9));
        }
        if (p.f("rain") > 0) {
            const Vec hiss = filt(rng.normal_vec(n), 1800.0, "hp12", sr);
            Vec drops(n);
            for (size_t i = 0; i < n; ++i) {
                const bool d = rng.random() < 900.0 / sr;
                const double a = rng.uniform(0.3, 1.0);
                drops[i] = d ? a : 0.0;
            }
            const size_t kn = size_t(0.006 * sr);
            const Vec k = gen(kn, [sr](size_t i) { return std::exp(-double(i) / (0.0012 * sr)); });
            drops = convolve_same(drops, k);
            const Vec nz = rng.normal_vec(n);
            const double hs = 0.18 / (stdev(hiss) + 1e-9), rn = p.f("rain");
            for (size_t i = 0; i < n; ++i) x[i] += (hiss[i] * hs + drops[i] * nz[i] * 0.5) * rn;
        }
        return x;
    }

    Stereo voice(int pitch, double dur, int vel, const Params& p, RenderCtx& ctx) const override {
        const int sr = ctx.sr;
        Rng& rng = ctx.rng;
        const size_t n_on = size_t(std::max(0.5, dur) * sr);
        const size_t n = n_on + size_t(p.f("release") * sr);
        const Vec t = tvec(n, sr);
        const double tone = p.f("tone") * std::pow(2.0, (pitch - 57) / 24.0);
        const double corr = 1.0 - 0.6 * p.f("width");   // how much the two sides share
        const Vec common = bed(rng, n, p, sr, tone);
        const Vec bl = bed(rng, n, p, sr, tone), br = bed(rng, n, p, sr, tone);
        Stereo x(n);
        for (size_t i = 0; i < n; ++i) {
            x.l[i] = corr * common[i] + (1 - corr) * bl[i];
            x.r[i] = corr * common[i] + (1 - corr) * br[i];
        }
        if (p.f("cars") > 0 && p.f("rate") > 0) {   // distant cars: a swell, the tyres' pitch, a pan
            std::poisson_distribution<int> pois(std::max(1e-9, p.f("rate") * double(n) / sr / 60.0));
            const int k = pois(rng.engine());
            for (int c = 0; c < std::min(k, 40); ++c) {
                const double length = rng.uniform(3.0, 7.0);
                const size_t m = size_t(length * sr);
                const long s0 = long(rng.uniform(-0.3, 1.0) * double(std::max<long>(1, long(n) - long(m / 2))));
                Vec tt(m), bump(m), cut(m);
                for (size_t i = 0; i < m; ++i) {
                    tt[i] = double(i) / double(m);
                    bump[i] = std::exp(-std::pow((tt[i] - 0.5) / 0.18, 2));
                    cut[i] = tone * (0.8 + 0.9 * bump[i]);
                }
                Vec car = bp(rng.normal_vec(m), cut, 0.9, sr);
                const double g = p.f("cars") * rng.uniform(0.15, 0.4) / (stdev(car) + 1e-9);
                for (size_t i = 0; i < m; ++i) car[i] *= bump[i] * g;
                const double way = rng.random() < 0.5 ? 1.0 : -1.0;
                const double w = p.f("width");
                const Stereo st = pan(car, map(tt, [way, w](double u) { return way * w * (2 * u - 1) * 0.8; }));
                const long a = std::max(0L, s0), b = std::min(long(n), s0 + long(m));
                for (long i = a; i < b; ++i) {
                    x.l[size_t(i)] += st.l[size_t(i - s0)];
                    x.r[size_t(i)] += st.r[size_t(i - s0)];
                }
            }
        }
        if (p.f("swell") > 0) {   // the room breathes: a slow level movement
            Vec sw = smooth(rng.normal_vec(n), size_t(4.0 * sr));
            const double mx = maxabs(sw) + 1e-9;
            for (auto& v : sw) v = 1.0 + 0.5 * p.f("swell") * v / mx;
            mul(x, sw);
        }
        const double atk = std::max(0.01, std::min(p.f("attack"), 0.5 * double(n_on) / sr));   // a short note still sounds
        const double ton = double(n_on) / sr, rel = std::max(0.01, p.f("release"));
        const double g = vel_gain(vel, 0.4) * p.f("volume") * 0.35;
        mul(x, gen(n, [&](size_t i) {
            const double a = clip(t[i] / atk, 0.0, 1.0);
            const double r = t[i] < ton ? 1.0 : std::exp(-(t[i] - ton) * 4.6 / rel);
            return a * r * g;
        }));
        return x;
    }
};

}  // namespace

PMG_PLUGIN_FACTORY(BrushKit, make_brushkit)
PMG_PLUGIN_FACTORY(NightRoom, make_nightroom)

}  // namespace pmg::dsp
