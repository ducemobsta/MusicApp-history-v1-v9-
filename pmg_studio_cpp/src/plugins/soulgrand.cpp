// SOULGRAND - a pop-soul ballad grand piano, modelled (port of pmg_dsp/plugins/soulgrand.py): stiff-string
// partials, velocity-hard hammer, two detuned strings, double decay, hammer knock, damper, then soundboard, lid,
// studio compressor and room over the part.
#include "pmg/plugins/kit.h"

#include <complex>
#include <mutex>

namespace pmg::dsp {
namespace {

using namespace kit;

// the soundboard and case: a few wooden modes and a short dense tail (about 120 ms)
Stereo body_ir(int sr, int64_t seed = 5) {
    static std::mutex mu;
    static std::map<int, Stereo> cache;
    std::lock_guard<std::mutex> lk(mu);
    auto it = cache.find(sr);
    if (it != cache.end()) return it->second;
    const size_t n = size_t(0.14 * sr);
    Rng rng(static_cast<uint64_t>(seed));
    Stereo ir(n);
    const double modes[7][3] = {{92, .09, 1.0}, {148, .07, .8}, {210, .06, .7}, {305, .05, .55},
                                {440, .04, .4}, {610, .03, .3}, {940, .02, .2}};
    for (int c = 0; c < 2; ++c) {
        Vec& tail = ir.ch(c);
        for (size_t i = 0; i < n; ++i) tail[i] = rng.normal() * std::exp(-double(i) / sr / 0.03);
        for (const auto& md : modes) {
            const double ph = rng.uniform(0, 6.28);
            for (size_t i = 0; i < n; ++i) {
                const double t = double(i) / sr;
                tail[i] += std::sin(TWO_PI * md[0] * (1 + 0.01 * c) * t + ph) * std::exp(-t / md[1]) * md[2] * 6;
            }
        }
    }
    const std::vector<Band> b = {{"hp", 60.0, 2}, {"lp", 5200.0, 2}};
    ir = static_filter(ir, [&](double f) { return eq_curve(f, b); }, sr);
    double el = 0, er = 0;
    for (size_t i = 0; i < n; ++i) { el += ir.l[i] * ir.l[i]; er += ir.r[i] * ir.r[i]; }
    ir *= 1.0 / (std::sqrt(std::max(el, er)) + 1e-12);
    return cache.emplace(sr, ir).first->second;
}

class SoulGrand final : public Instrument {
public:
    SoulGrand() {
        name = "soulgrand";
        label = "SoulGrand";
        style = "pop-soul ballad grand piano (the singer-at-the-piano sound), modelled";
        description = "modelled grand piano for soul / R&B / pop ballads: hammer tone, felt, warmth, lid, two-string "
                      "shimmer, sustain pedal, key noise, studio compression, tape wow, room";
        roles = {"comp", "lead", "pad"};
        params = {
            P_float("tone", 0.5, 0, 1, "", "HAMMER", false, "hammer hardness: dark felt .. bright"),
            P_float("felt", 0.0, 0, 1, "", "FELT", false, "a felt strip between hammers and strings (soft, muted)"),
            P_float("warmth", 0.5, 0, 1, "", "WARMTH"),
            P_float("air", 0.4, 0, 1, "", "AIR"),
            P_enum("lid", "open", {"open", "half", "closed"}, "LID"),
            P_float("shimmer", 0.35, 0, 1, "", "SHIMMER", false, "how far apart the two strings of a note are tuned"),
            P_float("dynamics", 0.75, 0, 1, "", "DYNAMICS", false, "how much velocity changes loudness"),
            P_float("decay", 1.0, 0.4, 2.0, "", "SUSTAIN", false, "string decay time, x the model's own"),
            P_float("pedal", 0.35, 0, 1, "", "PEDAL", false, "sustain pedal: how long notes ring past their end"),
            P_float("key_noise", 0.3, 0, 1, "", "KEY NOISE"),
            P_float("compress", 0.4, 0, 1, "", "COMPRESS", false, "the studio compressor of a ballad piano"),
            P_float("tape", 0.0, 0, 1, "", "TAPE", false, "tape wow and soft saturation (sampled-soul keys)"),
            P_float("width", 0.7, 0, 1, "", "WIDTH"),
            P_float("room", 0.18, 0, 1, "", "ROOM"),
            P_float("room_size", 0.45, 0, 1, "", "SIZE"),
            P_int("octave", 0, -2, 2, "OCT"),
            P_float("volume", 0.8, 0, 1, "", "VOLUME"),
        };
        presets = {
            {"Soul Ballad", {}},
            {"Bright Pop Grand", {{"tone", 0.72}, {"air", 0.65}, {"warmth", 0.4}, {"compress", 0.55}, {"room", 0.14}}},
            {"Intimate Felt", {{"felt", 0.8}, {"tone", 0.3}, {"key_noise", 0.6}, {"lid", "closed"}, {"room", 0.08},
                               {"compress", 0.25}, {"pedal", 0.5}, {"warmth", 0.7}}},
            {"Gospel Chapel", {{"tone", 0.6}, {"room", 0.38}, {"room_size", 0.8}, {"dynamics", 0.9}, {"pedal", 0.5},
                               {"width", 0.9}}},
            {"Neo-Soul Warm", {{"tone", 0.36}, {"warmth", 0.8}, {"air", 0.2}, {"lid", "half"}, {"shimmer", 0.5},
                               {"compress", 0.5}, {"room", 0.12}}},
            {"Late Night Upright", {{"tone", 0.45}, {"shimmer", 0.85}, {"lid", "closed"}, {"key_noise", 0.55},
                                    {"warmth", 0.65}, {"decay", 0.7}, {"room", 0.1}, {"width", 0.4}}},
            {"Lo-fi Tape Keys", {{"tape", 0.7}, {"tone", 0.3}, {"air", 0.1}, {"lid", "half"}, {"compress", 0.6},
                                 {"shimmer", 0.6}, {"room", 0.1}, {"key_noise", 0.4}}},
            {"Concert Hall", {{"tone", 0.55}, {"room", 0.45}, {"room_size", 0.95}, {"compress", 0.1},
                              {"dynamics", 1.0}, {"width", 1.0}, {"air", 0.55}}},
        };
    }

    double release_s(const Params& p) const override { return 0.25 + 2.6 * p.f("pedal"); }

    Stereo voice(int pitch_in, double dur, int vel, const Params& p, RenderCtx& ctx) const override {
        const int sr = ctx.sr;
        Rng& rng = ctx.rng;
        const int pitch = std::min(108, std::max(21, pitch_in + 12 * p.i("octave")));
        const double f0 = midi_hz(pitch);
        const double v = std::max(1, std::min(127, vel)) / 127.0;
        const double key = (pitch - 21) / 87.0;   // 0 = A0, 1 = C8
        const double rel = (0.10 + 0.22 * (1.0 - key)) * (1.0 + 10.0 * p.f("pedal"));
        const size_t n_on = size_t(dur * sr);
        const double t60 = (16.0 * std::pow(1.0 - key, 1.6) + 0.9) * p.f("decay");   // long in the bass
        size_t n = size_t(std::min(double(n_on) + std::min(rel * 2.0, 6.0) * sr, t60 * 1.1 * sr)) + size_t(0.05 * sr);
        n = std::max(n, size_t(0.08 * sr));
        const double B = std::min(0.02, 9e-5 * std::pow(100.0, (pitch - 33) / 75.0));   // string stiffness
        const double felt = p.f("felt");
        const double hard = (0.25 + 0.75 * p.f("tone")) * (0.35 + 0.65 * std::pow(v, 0.8)) * (1.0 - 0.55 * felt);
        const double fc = f0 * (2.5 + 26.0 * hard) + 500.0;
        const int K = int(std::min(48.0, std::max(4.0, (0.42 * sr) / f0)));
        const double strike = 0.115 + 0.03 * key;
        const double det = (0.3 + 2.2 * p.f("shimmer")) * (1.0 - 0.6 * key) / 1200.0 * std::log(2.0);
        const double wide = 0.25 + 0.5 * p.f("width");
        Stereo out(n);
        using C = std::complex<double>;
        for (int k = 1; k <= K; ++k) {
            const double fk = k * f0 * std::sqrt(1.0 + B * k * k);
            if (fk > 0.46 * sr) break;
            const double a = std::fabs(std::sin(PI * k * strike)) / std::pow(k, 1.0 - 0.3 * hard) /
                             (1.0 + (fk / fc) * (fk / fc));
            if (a < 2e-4) continue;
            const double tau2 = t60 / 6.9 / (1.0 + 0.045 * std::pow(k - 1, 1.35) * (1.0 + 2.0 * key));
            const double tau1 = tau2 * 0.22;
            const size_t m = size_t(std::min(double(n), std::max(0.02, tau2 * 7.0) * sr));
            const double ph0 = rng.uniform(0, TWO_PI);
            // phasor recurrences: the string's phase, the half-beat phase, the two decays
            C z = std::polar(1.0, ph0), zr = std::polar(1.0, TWO_PI * fk / sr);
            const double wb = PI * fk * det * (1.0 + 0.15 * k);
            C b(1.0, 0.0), br = std::polar(1.0, wb / sr);
            double e1 = 0.62, e2 = 0.38;
            const double r1 = std::exp(-1.0 / (tau1 * sr)), r2 = std::exp(-1.0 / (tau2 * sr));
            for (size_t i = 0; i < m; ++i) {
                const double env = (e1 + e2) * a;
                const double common = z.imag() * b.real() * env;
                const double diff = z.real() * b.imag() * env * wide;
                out.l[i] += common + diff;
                out.r[i] += common - diff;
                z *= zr;
                b *= br;
                e1 *= r1;
                e2 *= r2;
                if ((i & 4095) == 4095) { z /= std::abs(z); b /= std::abs(b); }
            }
        }
        // the hammer's knock and the key
        const size_t m = std::min(n, size_t(0.045 * sr));
        const Vec nz = smooth(rng.uniform_vec(m, -1, 1), size_t(2 + int(10 * (1.0 - hard))));
        const double kg = (0.03 + 0.25 * p.f("key_noise")) * v * (0.4 + 0.6 * hard);
        for (size_t i = 0; i < m; ++i) {
            const double th = double(i) / sr;
            const double knock = std::sin(TWO_PI * (95.0 + 60.0 * key) * th) * std::exp(-th / 0.012) * 0.5 +
                                 nz[i] * std::exp(-th / 0.006) * 0.8;
            out.l[i] += knock * kg;
            out.r[i] += knock * kg;
        }
        // the damper
        const double ton = double(n_on) / sr;
        const double g = std::pow(v, 0.5 + 1.6 * p.f("dynamics")) * (1.0 - 0.35 * felt);
        const double pn = (key - 0.5) * 0.5 * p.f("width");   // bass left, treble right (player's seat)
        const double gl = 1.0 - std::max(0.0, pn), gr = 1.0 + std::min(0.0, pn);
        const size_t fade = std::min<size_t>(n, 256);
        for (size_t i = 0; i < n; ++i) {
            const double t = double(i) / sr;
            const double damp = t < ton ? 1.0 : std::exp(-(t - ton) * 6.9 / rel);
            const double att = clip(t / (0.0012 + 0.004 * felt), 0.0, 1.0);
            double w = damp * att * g * 0.5 * p.f("volume");
            if (i >= n - fade) w *= 1.0 - double(i - (n - fade)) / double(fade - 1 ? fade - 1 : 1);
            out.l[i] *= w * gl;
            out.r[i] *= w * gr;
        }
        return out;
    }

    Stereo post(Stereo x, const Params& p, RenderCtx& ctx) const override {
        const int sr = ctx.sr;
        const Stereo ir = body_ir(sr);
        const Stereo body(fft_convolve(x.l, ir.l), fft_convolve(x.r, ir.r));
        x *= 0.8;
        axpy(x, body, 0.25 + 0.35 * p.f("warmth"));
        const std::string& lid = p.s("lid");
        const double l0 = lid == "half" ? -3.0 : lid == "closed" ? -7.0 : 0.0;
        const double l1 = lid == "half" ? 1.5 : lid == "closed" ? 3.0 : 0.0;
        x = eq(x, {{"hp", 28.0, 2}, {"loshelf", 220.0, -2.0 + 7.0 * p.f("warmth")}, {"peak", 320.0, l1, 0.8},
                   {"peak", 2800.0, -2.0 + 3.0 * p.f("tone"), 0.9}, {"hishelf", 6000.0, -5.0 + 11.0 * p.f("air") + l0}},
               sr);
        const double tape = p.f("tape");
        if (tape > 0) {
            x = wow(x, tape * 0.6, 0.55, tape * 0.5, sr);
            x = scaled(shaper(scaled(std::move(x), 1.0 + 2.0 * tape), [](double v) { return tube_norm(v, 0.03, 0.06); },
                              2), 1.0 / (1.0 + tape));
            x = eq(x, {{"lp", 12000.0 - 7000.0 * tape, 2}}, sr);
        }
        if (p.f("compress") > 0)
            x = compress(x, -24.0 - 8.0 * p.f("compress"), 1.0 + 3.5 * p.f("compress"), sr, 15.0, 180.0);
        return reverb(x, p.f("room_size"), p.f("room") * 0.6, 0.45, sr);
    }
};

}  // namespace

PMG_PLUGIN_FACTORY(SoulGrand, make_soulgrand)

}  // namespace pmg::dsp
