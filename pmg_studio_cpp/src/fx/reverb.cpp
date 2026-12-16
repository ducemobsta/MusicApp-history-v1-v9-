// Reverb (port of studio/music/fx/reverb.py): a synthesised, seeded impulse response -- sparse early reflections,
// then noise whose low / mid / high bands decay at their own rates -- convolved, at half rate when the room has no
// top to lose.
#include <algorithm>
#include <cmath>
#include <mutex>
#include <tuple>

#include "pmg/fft.h"
#include "pmg/fx/fx.h"

namespace pmg::fx {

using dsp::PI;

const std::vector<std::pair<std::string, RoomKind>> REVERB_KINDS = {
    //            rt60, predelay ms, damping Hz, bass x, early level, build s, low cut
    {"room", {0.5, 4.0, 6500.0, 1.0, 0.9, 0.0, 120.0}},
    {"chamber", {1.1, 10.0, 5200.0, 1.15, 0.6, 0.01, 110.0}},
    {"plate", {1.6, 6.0, 8500.0, 0.9, 0.15, 0.0, 180.0}},
    {"hall", {2.4, 24.0, 4200.0, 1.25, 0.5, 0.06, 100.0}},
    {"cathedral", {4.5, 40.0, 3200.0, 1.35, 0.35, 0.12, 90.0}},
    {"spring", {1.3, 2.0, 4500.0, 0.8, 0.1, 0.0, 200.0}},
};

namespace {

const RoomKind* room_of(const std::string& kind) {
    for (const auto& [k, v] : REVERB_KINDS)
        if (k == kind) return &v;
    return nullptr;
}

using Key = std::tuple<int, std::string, long long, long long, long long, long long, int64_t>;
std::mutex cache_mu;
std::map<Key, Stereo> cache;

double r3(double v, double scale) { return std::nearbyint(v * scale); }

Vec band(const std::vector<Complex>& spec, const Vec& w, size_t n) {
    std::vector<Complex> s(spec.size());
    for (size_t k = 0; k < s.size(); ++k) s[k] = spec[k] * w[k];
    return irfft_any(s, n);
}

}  // namespace

Stereo reverb_impulse(int rate, const std::string& kind_in, std::optional<double> rt60, std::optional<double> predelay_ms,
                      std::optional<double> damp_hz, double size, int64_t seed) {
    const std::string kind = room_of(kind_in) ? kind_in : "plate";
    const RoomKind& base = *room_of(kind);
    const double rt = rt60 && *rt60 != 0.0 ? clampf(*rt60, 0.1, 12.0, base.rt60) : base.rt60;
    const double pre = predelay_ms ? clampf(*predelay_ms, 0.0, 250.0, base.predelay_ms) : base.predelay_ms;
    const double damp = damp_hz && *damp_hz != 0.0 ? clampf(*damp_hz, 800.0, 16000.0, base.damp_hz) : base.damp_hz;
    size = clampf(size, 0.3, 3.0, 1.0);
    const Key key{rate, kind, (long long)r3(rt, 1000), (long long)r3(pre, 10), (long long)r3(damp, 1),
                  (long long)r3(size, 100), seed};
    {
        std::lock_guard<std::mutex> lk(cache_mu);
        auto it = cache.find(key);
        if (it != cache.end()) return it->second;
    }
    const size_t n = size_t((rt * 1.15 + pre / 1000.0 + 0.05) * rate);
    uint64_t kind_sum = 0;
    for (unsigned char ch : kind) kind_sum += ch;
    dsp::Rng rng = dsp::Rng::of({uint64_t(seed & 0x7FFFFFFF), kind_sum});
    const Vec flat = rng.normal_vec(2 * n);   // standard_normal((n, 2)), row-major
    Stereo noise(n);
    for (size_t i = 0; i < n; ++i) {
        noise.l[i] = flat[2 * i];
        noise.r[i] = flat[2 * i + 1];
    }
    const Vec f = rfftfreq(n, 1.0 / rate);   // n may be any length (numpy semantics)
    Vec lo_w(f.size()), hi_w(f.size());
    for (size_t k = 0; k < f.size(); ++k) {
        lo_w[k] = 1.0 / (1.0 + std::pow(f[k] / 250.0, 4));
        hi_w[k] = 1.0 / (1.0 + std::pow(damp / std::max(f[k], 1.0), 4));
    }
    auto dec = [&](double r, size_t i) { return std::exp(-6.908 * (double(i) / rate) / std::max(0.05, r)); };
    Stereo ir(n);
    for (int c = 0; c < 2; ++c) {
        const auto spec = rfft_any(noise.ch(c), n);
        const Vec low = band(spec, lo_w, n), high = band(spec, hi_w, n);
        Vec& t = ir.ch(c);
        for (size_t i = 0; i < n; ++i) {
            const double mid = noise.ch(c)[i] - low[i] - high[i];
            t[i] = low[i] * dec(rt * base.bass_x, i) + mid * dec(rt, i) + high[i] * dec(rt * 0.35, i);
            if (base.build_s > 0) t[i] *= 1.0 - std::exp(-(double(i) / rate) / base.build_s);   // a big space fills slowly
        }
        if (kind == "spring") {   // dispersion: the highs arrive late (the boing)
            auto S = rfft_any(t, n);
            for (size_t k = 0; k < S.size(); ++k)
                S[k] *= std::polar(1.0, -2.0 * PI * f[k] * (0.035 * (f[k] / 4000.0)));
            t = irfft_any(S, n);
        }
    }
    auto normalise = [&]() {
        for (int c = 0; c < 2; ++c) {
            double e = 0.0;
            for (double v : ir.ch(c)) e += v * v;
            const double g = 1.0 / (std::sqrt(e) + 1e-12);
            for (double& v : ir.ch(c)) v *= g;
        }
    };
    normalise();
    if (base.early > 0 && n > 0) {   // early reflections: sparse, getting denser
        const int k = int(12 + 10 * size);
        for (int c = 0; c < 2; ++c) {
            Vec times = rng.uniform_vec(size_t(k), 0.004, 0.022 + 0.05 * size);
            std::sort(times.begin(), times.end());
            for (double& t : times) t *= 1.0 + 0.07 * c;
            for (int j = 0; j < k; ++j) {
                const double sign = rng.integers(0, 2) == 0 ? -1.0 : 1.0;   // choice([-1, 1])
                const double amp = base.early * 0.2 * sign * std::exp(-times[size_t(j)] * 28.0 / size);
                const size_t idx = std::min(n - 1, size_t(times[size_t(j)] * rate));
                ir.ch(c)[idx] += amp;
            }
        }
        normalise();
    }
    const size_t p = size_t(pre / 1000.0 * rate);
    if (p) {
        Stereo shifted(n);
        for (int c = 0; c < 2; ++c)
            for (size_t i = p; i < n; ++i) shifted.ch(c)[i] = ir.ch(c)[i - p];
        ir = std::move(shifted);
    }
    std::lock_guard<std::mutex> lk(cache_mu);
    if (cache.size() > 16) cache.clear();
    cache[key] = ir;
    return ir;
}

Stereo reverb(const Stereo& x, int rate, const Kw& kw) {
    std::string kind = kw.str("kind", "plate");
    if (!room_of(kind)) kind = "plate";
    const RoomKind& base = *room_of(kind);
    const auto lc_opt = kw.opt("low_cut_hz");
    const double lc = lc_opt ? clampf(*lc_opt, 0.0, 1000.0, base.low_cut_hz) : base.low_cut_hz;
    const double dtv = kw.truthy("damp_hz");
    const double damp = dtv != 0.0 ? clampf(dtv, 800.0, 16000.0, base.damp_hz) : base.damp_hz;
    const bool half = damp <= 9000.0 && rate >= 32000;   // nothing above 10 kHz to lose
    const int r = half ? rate / 2 : rate;
    Vec src = x.mid();
    if (lc > 0) src = highpass(src, rate, lc, 3);   // keep the bass out of the room
    if (half) {
        const size_t m = src.size() / 2;
        Vec d(m);
        for (size_t i = 0; i < m; ++i) d[i] = 0.5 * (src[2 * i] + src[2 * i + 1]);
        src = std::move(d);
    }
    const Stereo ir = reverb_impulse(r, kind, kw.opt("rt60"), kw.opt("predelay_ms"), damp,
                                     kw.num("size", 1.0), int64_t(kw.num("seed", 1)));
    Stereo wet = convolve2(src, ir.l, ir.r);
    if (half) {
        Vec pos(x.size());
        for (size_t i = 0; i < pos.size(); ++i) pos[i] = double(i) / 2.0 - 0.25;
        wet = Stereo(read_at(wet.l, pos), read_at(wet.r, pos));
    }
    const double w = clampf(kw.num("width", 1.0), 0.0, 1.5, 1.0);
    if (w != 1.0)
        for (size_t i = 0; i < wet.size(); ++i) {
            const double mid = 0.5 * (wet.l[i] + wet.r[i]), side = 0.5 * (wet.l[i] - wet.r[i]);
            wet.l[i] = mid + side * w;
            wet.r[i] = mid - side * w;
        }
    wet *= clampf(kw.num("mix", 0.15), 0.0, 1.5, 0.15) * std::sqrt(2.0);
    if (kw.flag("wet_only", false)) return wet;
    Stereo y = x;
    y.add_at(wet, 0, 1.0);
    return y;
}

}  // namespace pmg::fx
