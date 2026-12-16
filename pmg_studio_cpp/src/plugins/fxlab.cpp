// The effect engines the suite shares: a tremolo engine, a wah engine and a guitar amplifier (pedals, preamp, tone
// stack, power stage, cabinet) (port of pmg_dsp/fxlab.py).
#include "pmg/fft.h"
#include "pmg/plugins/kit.h"
#include "pmg/plugins/shared.h"

#include <mutex>

namespace pmg::dsp::fxlab {

using namespace kit;

const std::vector<std::string> SYNC = {"free", "1/2", "1/4", "1/4t", "1/8", "1/8t", "1/16", "1/16t", "1/32"};
const std::vector<std::string> TREM_SHAPES = {"sine",      "triangle", "square",   "ramp_up",
                                              "ramp_down", "random",   "heartbeat"};
const std::vector<std::string> TREM_MODES = {"mono", "pan", "harmonic", "chop"};
const std::vector<std::string> WAH_MODES = {"auto_up", "auto_down", "lfo", "pedal", "rock", "talk"};
const std::vector<std::pair<std::string, std::pair<double, double>>> WAH_VOICES = {
    {"cry", {380.0, 2200.0}}, {"funk", {300.0, 2800.0}}, {"bass", {120.0, 900.0}}, {"vowel", {350.0, 2400.0}}};
const std::vector<std::string> PEDALS = {"off", "boost", "overdrive", "distortion", "fuzz", "octave"};
const std::vector<std::string> MODS = {"off", "chorus", "flanger", "phaser", "tremolo", "vibe", "rotary"};
const std::vector<std::string> DELAYS = {"off", "digital", "tape", "slap"};
const std::vector<std::string> REVERBS = {"off", "spring", "plate", "room", "hall"};

//                                     hp     mid fc  dB   q     db    st  k     bias  lp      os  mid_f  scoop
const std::vector<std::pair<std::string, AmpModel>> AMPS = {
    {"clean", {70.0, 800.0, 0.0, 0.7, 16.0, 1, 0.10, 0.05, 7500.0, 2, 500.0, -3.0}},
    {"crunch", {95.0, 900.0, 5.0, 0.8, 36.0, 2, 0.22, 0.12, 6500.0, 2, 750.0, 0.0}},
    {"lead", {120.0, 720.0, 8.0, 0.9, 54.0, 3, 0.30, 0.10, 5200.0, 4, 650.0, 3.0}},
    {"high", {150.0, 1300.0, 6.0, 1.0, 62.0, 3, 0.50, 0.04, 6000.0, 4, 700.0, -5.0}},
    {"bass", {28.0, 250.0, 2.0, 0.7, 22.0, 1, 0.16, 0.08, 4500.0, 2, 400.0, 0.0}},
};
const std::vector<std::pair<std::string, std::vector<Band>>> CABS = {
    {"1x12", {{"hp", 85.0, 2}, {"peak", 120.0, 3.0, 1.2}, {"peak", 2600.0, 4.0, 1.4}, {"lp", 5200.0, 4}}},
    {"2x12", {{"hp", 75.0, 2}, {"peak", 110.0, 4.0, 1.1}, {"peak", 420.0, -2.5, 1.0}, {"peak", 3000.0, 4.5, 1.6},
              {"lp", 5600.0, 4}}},
    {"4x12", {{"hp", 70.0, 2}, {"peak", 100.0, 5.0, 1.0}, {"peak", 500.0, -3.5, 0.9}, {"peak", 3400.0, 5.0, 1.8},
              {"lp", 5000.0, 5}}},
    {"1x15", {{"hp", 40.0, 2}, {"peak", 80.0, 4.0, 1.0}, {"peak", 1800.0, 2.0, 1.2}, {"lp", 3800.0, 4}}},
    {"small", {{"hp", 180.0, 2}, {"peak", 1200.0, 5.0, 1.0}, {"lp", 3600.0, 4}}},
};

std::vector<std::string> amp_names() {
    std::vector<std::string> v;
    for (const auto& [k, _] : AMPS) v.push_back(k);
    return v;
}
std::vector<std::string> cab_names() {
    std::vector<std::string> v;
    for (const auto& [k, _] : CABS) v.push_back(k);
    return v;
}

double lfo_rate(const std::string& sync, double hz, double bpm) {
    auto it = DIVISIONS.find(sync);
    if (sync == "free" || it == DIVISIONS.end()) return hz;
    return bpm / 60.0 / it->second;
}

Vec lfo_wave(const std::string& shape, const Vec& ph, double smooth_amt, int64_t seed) {
    const size_t n = ph.size();
    Vec y(n);
    if (shape == "random") {   // a new level every cycle
        int64_t kmin = 0, kmax = 0;
        for (size_t i = 0; i < n; ++i) {
            const int64_t k = int64_t(std::floor(ph[i]));
            if (i == 0) kmin = kmax = k;
            kmin = std::min(kmin, k);
            kmax = std::max(kmax, k);
        }
        if (n == 0) kmin = kmax = 0;
        Rng rng(static_cast<uint64_t>(seed));
        const Vec tab = rng.uniform_vec(size_t(kmax - kmin) + 2, 0, 1);
        for (size_t i = 0; i < n; ++i) y[i] = tab[size_t(int64_t(std::floor(ph[i])) - kmin)];
    } else {
        for (size_t i = 0; i < n; ++i) {
            const double u = ph[i] - std::floor(ph[i]);
            if (shape == "sine") y[i] = 0.5 - 0.5 * std::cos(TWO_PI * u);
            else if (shape == "triangle") y[i] = 1.0 - std::fabs(2.0 * u - 1.0);
            else if (shape == "square") y[i] = u < 0.5 ? 1.0 : 0.0;
            else if (shape == "ramp_up") y[i] = u;
            else if (shape == "ramp_down") y[i] = 1.0 - u;
            else if (shape == "heartbeat") {
                const double a = (u - 0.12) / 0.07, b = (u - 0.42) / 0.08;
                y[i] = std::exp(-a * a) + 0.7 * std::exp(-b * b);
            } else {
                y[i] = 0.5 - 0.5 * std::cos(TWO_PI * u);
            }
        }
    }
    const bool steppy = shape == "square" || shape == "ramp_up" || shape == "ramp_down" || shape == "random";
    if (steppy && smooth_amt > 0 && n > 8) {
        const double md = n > 1 ? (ph.back() - ph.front()) / double(n - 1) : 1.0;   // mean(diff(ph))
        const double per = std::max(8.0, 1.0 / std::max(1e-6, md));
        y = smooth(y, std::max<size_t>(2, size_t(per * 0.12 * smooth_amt)));
    }
    return y;
}

Stereo tremolo_engine(const Stereo& x, const TremoloOpts& o) {
    if (o.depth <= 0 || x.empty()) return x;
    const size_t n = x.size();
    const int sr = o.sr;
    const double hz = lfo_rate(o.sync, o.rate, o.bpm);
    Vec ph(n);
    if (o.follow > 0) {
        Vec env = rms_env(x, sr, 60.0);
        const double mx = maxabs(env) + 1e-9;
        double acc = 0.0;
        for (size_t i = 0; i < n; ++i) {
            acc += hz * (1.0 + o.follow * 1.5 * env[i] / mx);
            ph[i] = acc / sr + hz * o.t0;
        }
    } else {
        for (size_t i = 0; i < n; ++i) ph[i] = hz * (double(i) / sr + o.t0);
    }
    if (o.skew != 0.0) {
        const double k = std::pow(2.0, o.skew * 2.0);
        for (auto& v : ph) {
            const double fl = std::floor(v);
            v = fl + std::pow(v - fl, k);
        }
    }
    const std::string sh = o.mode == "chop" ? "square" : o.shape;
    const Vec a = lfo_wave(sh, ph, o.smooth, o.seed);
    Vec ph2 = ph;
    for (auto& v : ph2) v += o.phase / 360.0;
    const Vec b = lfo_wave(sh, ph2, o.smooth, o.seed);
    const double d = std::min(1.0, o.depth);
    Stereo y(n);
    if (o.mode == "mono" || o.mode == "chop") {
        for (size_t i = 0; i < n; ++i) {
            const double g = 1.0 - d * (1.0 - a[i]);
            y.l[i] = x.l[i] * g;
            y.r[i] = x.r[i] * g;
        }
        return y;
    }
    if (o.mode == "pan") {
        for (size_t i = 0; i < n; ++i) {
            y.l[i] = x.l[i] * (1.0 - d * (1.0 - a[i])) * (1.0 + 0.25 * d);
            y.r[i] = x.r[i] * (1.0 - d * (1.0 - b[i])) * (1.0 + 0.25 * d);
        }
        return y;
    }
    const std::vector<Band> lp = {{"lp", o.xover, 2}};   // harmonic
    const Stereo lo = shape(x, [&](double f) { return eq_curve(f, lp); }, sr);
    for (size_t i = 0; i < n; ++i) {
        const double ga = 1.0 - d * (1.0 - a[i]), gb = 1.0 - d * a[i];
        y.l[i] = lo.l[i] * ga + (x.l[i] - lo.l[i]) * gb;
        y.r[i] = lo.r[i] * ga + (x.r[i] - lo.r[i]) * gb;
    }
    return y;
}

Stereo wah_engine(const Stereo& x, const WahOpts& o) {
    if (o.mix <= 0 || x.empty()) return x;
    const size_t n = x.size();
    const int sr = o.sr;
    double flo = 380.0, fhi = 2200.0;
    for (const auto& [k, v] : WAH_VOICES)
        if (k == o.voice) { flo = v.first; fhi = v.second; }
    if (o.lo != 0.0) flo = o.lo;
    if (o.hi != 0.0) fhi = o.hi;
    if (fhi < flo * 1.2) fhi = flo * 1.2;
    Vec t(n);
    for (size_t i = 0; i < n; ++i) t[i] = double(i) / sr + o.t0;
    Vec pos;
    if (o.mode == "auto_up" || o.mode == "auto_down") {
        Vec env = rms_env(x, sr, std::max(2.0, o.attack * 1000.0));
        env = smooth(env, std::max<size_t>(2, size_t(o.decay * sr * 0.5)));
        const double pk = percentile(env, 98) + 1e-9;
        pos = map(env, [&](double e) { return std::pow(clip(e / pk * (0.4 + 1.6 * o.sens), 0.0, 1.0), 0.7); });
        if (o.mode == "auto_down")
            for (auto& v : pos) v = 1.0 - v;
    } else if (o.mode == "lfo") {
        pos = lfo_wave("sine", scaled(t, lfo_rate(o.sync, o.rate, o.bpm)));
    } else if (o.mode == "rock") {   // heel-toe on every note value: open on the beat
        pos = lfo_wave("ramp_down", scaled(t, lfo_rate(o.sync != "free" ? o.sync : "1/8", o.rate, o.bpm)), 0.6);
        for (auto& v : pos) v = std::pow(v, 1.5);
    } else {
        pos.assign(n, clip(o.pedal, 0.0, 1.0));
    }
    const double drv = o.drive;
    const Stereo pre = drv > 0 ? shaper(x, [drv](double v) { return tube_norm(v, drv * 0.5, 0.08); }, 2) : x;
    Stereo wet;
    if (o.mode == "talk" || o.voice == "vowel") {   // two formants gliding between "oo" and "ah"
        if (o.mode == "talk") pos = lfo_wave("sine", scaled(t, lfo_rate(o.sync, o.rate, o.bpm)));
        const double bw = 60.0 + 140.0 * (1.0 - o.q);
        const FrameResp hfun = [&](size_t center, const Vec& freqs, Vec& H) {
            const size_t ci = std::min(center, n - 1);
            const double c1 = 320.0 * std::pow(850.0 / 320.0, pos[ci]);
            const double c2 = 800.0 * std::pow(1500.0 / 800.0, pos[ci]);
            for (size_t k = 0; k < freqs.size(); ++k) {
                const double z1 = (freqs[k] - c1) / bw, z2 = (freqs[k] - c2) / (bw * 1.3);
                H[k] = (1.0 / std::sqrt(1.0 + z1 * z1) + 0.7 / std::sqrt(1.0 + z2 * z2)) * 1.6;
            }
        };
        wet = stft_apply(pre, hfun, 1024, sr);
    } else {
        const Vec fc = map(pos, [&](double p) { return flo * std::pow(fhi / flo, p); });
        wet = scaled(tv_filter(pre, fc, 0.35 + 0.6 * o.q, "bp", sr), 2.0 + 2.0 * o.q);
        const std::vector<Band> lp = {{"lp", flo * 0.8, 2}};
        axpy(wet, shape(pre, [&](double f) { return eq_curve(f, lp); }, sr), 0.35);   // the lows stay
    }
    const double ref = rms(x), got = rms(wet);
    if (got > 1e-9) wet *= std::min(6.0, ref / got);   // a wah colours, it does not make the part louder
    Stereo y(n);
    for (size_t i = 0; i < n; ++i) {
        y.l[i] = x.l[i] * (1.0 - o.mix) + wet.l[i] * o.mix;
        y.r[i] = x.r[i] * (1.0 - o.mix) + wet.r[i] * o.mix;
    }
    return y;
}

namespace {
template <class S>
S pedal_impl(const S& x, const std::string& kind, double amount, double tone, int sr) {
    if (kind == "off" || amount <= 0) return x;
    if (kind == "boost") return scaled(eq(x, {{"hishelf", 2500.0, 6.0 * tone}}, sr), 1.0 + 3.0 * amount);
    if (kind == "overdrive") {   // mid hump in, soft asymmetric clip, the lows kept clean
        const S pre = eq(x, {{"hp", 180.0, 1}, {"peak", 720.0, 6.0, 0.7}}, sr);
        S y = shaper(scaled(pre, 1.0 + 30.0 * amount), [](double v) { return tube_norm(v, 0.25, 0.15); }, 2);
        y = eq(y, {{"lp", 2000.0 + 5000.0 * tone, 1}}, sr);
        return add(scaled(y, 0.7), eq(x, {{"lp", 180.0, 1}}, sr));
    }
    if (kind == "distortion") {
        const S pre = eq(x, {{"hp", 120.0, 2}, {"peak", 1000.0, 4.0, 0.8}}, sr);
        const S y = shaper(scaled(pre, 1.0 + 80.0 * amount),
                           [](double v) { return clip(std::tanh(v * 1.5), -0.9, 0.9); }, 4);
        return scaled(eq(y, {{"peak", 500.0, -4.0, 0.8}, {"lp", 2500.0 + 5500.0 * tone, 2}}, sr), 0.6);
    }
    if (kind == "octave") {   // full-wave rectified: the octave-up fuzz
        S y = shaper(scaled(x, 1.0 + 20.0 * amount), [](double v) { return std::fabs(std::tanh(v)) * 2.0 - 0.8; }, 4);
        y = eq(y, {{"hp", 200.0, 2}, {"lp", 3000.0 + 4000.0 * tone, 2}}, sr);
        return add(scaled(y, 0.5), scaled(x, 0.3));
    }
    const S y = shaper(scaled(eq(x, {{"hp", 60.0, 1}}, sr), 1.0 + 200.0 * amount), [](double v) { return fuzz(v, 0.6); },
                       4);   // fuzz
    return scaled(eq(y, {{"peak", 800.0, -3.0 + 6.0 * tone, 0.6}, {"lp", 1800.0 + 5000.0 * tone, 2}}, sr), 0.5);
}
}  // namespace

Stereo pedal(const Stereo& x, const std::string& kind, double amount, double tone, int sr) {
    return pedal_impl(x, kind, amount, tone, sr);
}
Vec pedal(const Vec& x, const std::string& kind, double amount, double tone, int sr) {
    return pedal_impl(x, kind, amount, tone, sr);
}

Stereo spring_ir(double seconds, int sr, int64_t seed) {
    const size_t n = size_t(seconds * sr);
    Rng rng(static_cast<uint64_t>(seed));
    Stereo tail(n);
    for (size_t i = 0; i < n; ++i) {   // standard_normal((n, 2)): row-major draws
        const double e = std::exp(-double(i) / sr * 6.9 / seconds);
        tail.l[i] = rng.normal() * e;
        tail.r[i] = rng.normal() * e;
    }
    for (int c = 0; c < 2; ++c)
        for (int k = 1; k <= 8; ++k) {   // the chirped reflections
            const size_t at = size_t((0.033 + 0.004 * c) * k * sr);
            if (at >= n) continue;
            const size_t m = std::min(n - at, size_t(0.03 * sr));
            if (m <= 8) continue;
            for (size_t i = 0; i < m; ++i) {
                const double tt = double(i) / sr;
                tail.ch(c)[at + i] += std::sin(TWO_PI * (2600.0 * tt - 30000.0 * tt * tt)) * std::exp(-tt / 0.008) *
                                      std::pow(0.8, k) * 6.0;
            }
        }
    const std::vector<Band> bands = {{"hp", 180.0, 2}, {"lp", 4200.0, 3}, {"peak", 1200.0, 4.0, 1.0}};
    tail = static_filter(tail, [&](double f) { return eq_curve(f, bands); }, sr);
    double el = 0.0, er = 0.0;
    for (size_t i = 0; i < n; ++i) { el += tail.l[i] * tail.l[i]; er += tail.r[i] * tail.r[i]; }
    tail *= 1.0 / (std::sqrt(std::max(el, er)) + 1e-12);
    return tail;
}

Stereo amp_reverb(const Stereo& x, const std::string& kind, double mix, int sr) {
    if (kind == "off" || mix <= 0) return x;
    if (kind == "spring") {
        static std::mutex mu;
        static std::map<int, Stereo> cache;
        Stereo ir;
        {
            std::lock_guard<std::mutex> lk(mu);
            auto it = cache.find(sr);
            if (it == cache.end()) it = cache.emplace(sr, spring_ir(2.2, sr)).first;
            ir = it->second;
        }
        const Stereo wet(fft_convolve(x.l, ir.l), fft_convolve(x.r, ir.r));
        Stereo y = scaled(x, 1.0 - 0.4 * mix);
        axpy(y, wet, mix * 1.6);
        return y;
    }
    const double size = kind == "plate" ? 0.45 : kind == "room" ? 0.3 : 0.8;
    const double damp = kind == "plate" ? 0.3 : kind == "room" ? 0.6 : 0.5;
    return reverb(x, size, mix, damp, sr);
}

namespace {
const AmpModel& amp_of(const std::string& name) {
    for (const auto& [k, m] : AMPS)
        if (k == name) return m;
    return AMPS[1].second;   // crunch
}
const std::vector<Band>& cab_of(const std::string& name) {
    for (const auto& [k, b] : CABS)
        if (k == name) return b;
    return CABS[1].second;   // 2x12
}

template <class S>
S amplifier_impl(const S& x, const AmpOpts& o) {
    const AmpModel& m = amp_of(o.model);
    const int sr = o.sr;
    S y = eq(x, {{"hp", m.hp, 2}, {"peak", m.mid_fc, m.mid_db, m.mid_q}}, sr);
    const double drive = std::pow(10.0, o.gain * m.db / 20.0);   // how hard the valves are hit, in all
    const int st = m.stages;
    const double per = std::pow(drive, 1.0 / st);
    const double bias = m.bias;
    y = shaper(y, [st, per, bias](double v) {
        for (int i = 0; i < st; ++i) v = tube_norm(v * per, 0.0, bias * 3.0 * (i % 2 == 0 ? 1.0 : -1.0));
        return v;
    }, m.os);
    y = eq(y, {{"hp", 60.0, 1}, {"lp", m.lp, 2}, {"loshelf", 140.0, (o.bass - 0.5) * 24.0},
               {"peak", m.mid_f, (o.mid - 0.5) * 20.0 + m.scoop, 0.7}, {"hishelf", 2800.0, (o.treble - 0.5) * 22.0},
               {"peak", 4200.0, o.presence * 8.0, 1.2}}, sr);
    if (o.sag > 0) {   // the supply dips under load: louder is squashed
        const Vec env = rms_env(y, sr, 40.0);
        mul(y, map(env, [&](double e) { return 1.0 / (1.0 + o.sag * 2.5 * e); }));
    }
    y = shaper(scaled(y, 0.6 + 2.4 * o.master), [](double v) { return tube_norm(v, 0.03, 0.05); }, 2);
    if (o.cab != "off") {
        std::vector<Band> bands = cab_of(o.cab);
        bands.push_back({"hishelf", 3000.0, (o.mic - 0.5) * 10.0});
        y = eq(y, bands, sr);
    }
    return scaled(y, 0.5);
}
}  // namespace

Stereo amplifier(const Stereo& x, const AmpOpts& o) { return amplifier_impl(x, o); }
Vec amplifier(const Vec& x, const AmpOpts& o) { return amplifier_impl(x, o); }

}  // namespace pmg::dsp::fxlab
