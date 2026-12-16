// Effects (ports of studio/music/fx/gain.py, dynamics.py, delay.py, chorus.py, distortion.py, stereo.py, tone.py,
// polish.py). Same parameter names, defaults, ranges and maths as the originals.
#include <algorithm>
#include <array>
#include <cmath>
#include <numeric>

#include "pmg/fft.h"
#include "pmg/fx/fx.h"

namespace pmg::fx {

using dsp::PI;

namespace {

const double SQRT2 = std::sqrt(2.0);

Vec hanning(size_t m) {   // np.hanning(m)
    Vec w(m, 1.0);
    if (m > 1)
        for (size_t i = 0; i < m; ++i) w[i] = 0.5 - 0.5 * std::cos(2.0 * PI * double(i) / double(m - 1));
    return w;
}

Vec blackman(size_t m) {   // np.blackman(m)
    Vec w(m, 1.0);
    if (m > 1)
        for (size_t i = 0; i < m; ++i) {
            const double a = 2.0 * PI * double(i) / double(m - 1);
            w[i] = 0.42 - 0.5 * std::cos(a) + 0.08 * std::cos(2.0 * a);
        }
    return w;
}

// np.interp(arange(n), xp, fp): clamped at both ends.
Vec interp_index(size_t n, const Vec& xp, const Vec& fp) {
    Vec xq(n);
    std::iota(xq.begin(), xq.end(), 0.0);
    return dsp::interp(xq, xp, fp);
}

// ---- dynamics helpers (dynamics._follow / _spread)
Vec follow(const Vec& level_db, int rate, double attack_ms, double release_ms) {
    const double bt = double(BLOCK) / rate;
    const double a = std::exp(-bt / std::max(1e-4, attack_ms / 1000.0));
    const double r = std::exp(-bt / std::max(1e-4, release_ms / 1000.0));
    Vec out(level_db.size());
    double cur = level_db.empty() ? -120.0 : level_db[0];
    for (size_t i = 0; i < level_db.size(); ++i) {
        const double v = level_db[i];
        const double k = v > cur ? a : r;
        cur = k * cur + (1.0 - k) * v;
        out[i] = cur;
    }
    return out;
}

Vec spread(const Vec& gain_db, size_t n) {
    Vec centres(gain_db.size());
    for (size_t i = 0; i < centres.size(); ++i) centres[i] = (double(i) + 0.5) * BLOCK;
    Vec g = interp_index(n, centres, gain_db);
    for (double& v : g) v = std::pow(10.0, v / 20.0);
    return g;
}

// Per-block mean power over both channels (the last partial block is its own block).
Vec block_power(const Stereo& x) {
    const size_t n = x.size(), m = n / BLOCK * BLOCK;
    Vec p;
    p.reserve(m / BLOCK + 1);
    for (size_t b = 0; b < m; b += BLOCK) {
        double s = 0.0;
        for (size_t i = b; i < b + BLOCK; ++i) s += 0.5 * (x.l[i] * x.l[i] + x.r[i] * x.r[i]);
        p.push_back(s / BLOCK);
    }
    if (m < n) {
        double s = 0.0;
        for (size_t i = m; i < n; ++i) s += x.l[i] * x.l[i] + x.r[i] * x.r[i];
        p.push_back(s / double(2 * (n - m)));
    }
    return p;
}

Stereo scale_by(Stereo x, const Vec& g) {
    for (size_t i = 0; i < x.size(); ++i) {
        x.l[i] *= g[i];
        x.r[i] *= g[i];
    }
    return x;
}

Vec moved(const Vec& x, int rate, double base_ms, double depth_ms, double hz, double phase,
          const std::string& shape = "sine", int64_t seed = 0) {
    const size_t n = x.size();
    const Vec m = lfo(n, rate, hz, std::nullopt, 120.0, shape, phase, seed);
    Vec pos(n);
    for (size_t i = 0; i < n; ++i) pos[i] = double(i) - (base_ms + depth_ms * m[i]) * rate / 1000.0;
    return read_at(x, pos);
}

}  // namespace

// ================================================================================================ gain.py
Stereo gain(const Stereo& x, int, const Kw& kw) {
    Stereo y = x;
    y *= db(clampf(kw.num("db_", 0.0), -60.0, 24.0, 0.0));
    return y;
}

Stereo pan(const Stereo& x, int, const Kw& kw) {
    Stereo y = x;
    const double a = (clampf(kw.num("pos", 0.0), -1.0, 1.0, 0.0) + 1.0) * PI / 4.0;
    const double gl = std::cos(a) * SQRT2, gr = std::sin(a) * SQRT2;
    for (double& v : y.l) v *= gl;
    for (double& v : y.r) v *= gr;
    return y;
}

Stereo tremolo(const Stereo& x, int rate, const Kw& kw) {
    const double d = clampf(kw.num("depth", 0.5), 0.0, 1.0, 0.5);
    const Vec m = lfo(x.size(), rate, kw.num("hz", 5.0), kw.opt("beats"), kw.num("bpm", 120.0),
                      kw.str("shape", "sine"), 0.0, int64_t(kw.num("seed", 0)));
    Vec g(m.size());
    for (size_t i = 0; i < m.size(); ++i) g[i] = 1.0 - d * 0.5 * (1.0 - m[i]);
    return scale_by(x, g);
}

Stereo autopan(const Stereo& x, int rate, const Kw& kw) {
    const double d = clampf(kw.num("depth", 0.6), 0.0, 1.0, 0.6);
    const Vec m = lfo(x.size(), rate, kw.num("hz", 0.5), kw.opt("beats"), kw.num("bpm", 120.0),
                      kw.str("shape", "sine"), 0.0, int64_t(kw.num("seed", 0)));
    Stereo out(x.size());
    for (size_t i = 0; i < x.size(); ++i) {
        const double a = (m[i] * d + 1.0) * (PI / 4.0);
        const double mono = 0.5 * (x.l[i] + x.r[i]), side = 0.5 * (x.l[i] - x.r[i]);
        out.l[i] = mono * std::cos(a) * SQRT2 + side;
        out.r[i] = mono * std::sin(a) * SQRT2 - side;
    }
    return out;
}

Stereo pump(const Stereo& x, int rate, const Kw& kw) {
    const double bpm = kw.num("bpm", 120.0);
    const double period = 60.0 / clampf(bpm, 20.0, 400.0, 120.0) * clampf(kw.num("beats", 1.0), 0.125, 16.0, 1.0);
    const double off = kw.num("offset_beats", 0.0);
    const double rel = clampf(kw.num("release", 0.6), 0.05, 1.0, 0.6);
    const double g = db(-clampf(kw.num("depth_db", 4.0), 0.0, 24.0, 4.0));
    const double shift = std::isfinite(off) && std::isfinite(bpm) && bpm != 0.0 ? off * 60.0 / bpm : 0.0;
    Vec gv(x.size());
    for (size_t i = 0; i < x.size(); ++i) {
        double ph = (double(i) / rate - shift) / period;
        ph -= std::floor(ph);
        const double s = std::clamp(ph / rel, 0.0, 1.0);
        gv[i] = g + (1.0 - g) * (0.5 - 0.5 * std::cos(PI * s));
    }
    return scale_by(x, gv);
}

Stereo ride(const Stereo& x, int rate, const Kw& kw) {
    const double amount = clampf(kw.num("amount", 0.5), 0.0, 0.9, 0.5);
    const double max_db = clampf(kw.num("max_db", 6.0), 0.0, 12.0, 6.0);
    const size_t hop = std::max<size_t>(1, size_t(0.5 * rate));
    const size_t win = std::max(hop, size_t(clampf(kw.num("window_s", 3.0), 0.5, 10.0, 3.0) * rate));
    const size_t n = x.size();
    if (amount <= 0 || n < 2 * win) return x;
    Vec p(n + 1, 0.0);
    for (size_t i = 0; i < n; ++i) p[i + 1] = p[i] + 0.5 * (x.l[i] * x.l[i] + x.r[i] * x.r[i]);
    Vec centres, level;
    for (size_t c = 0; c < n; c += hop) {
        const size_t lo = c >= win / 2 ? c - win / 2 : 0, hi = std::min(n, c + win / 2);
        centres.push_back(double(c));
        level.push_back(10.0 * std::log10((p[hi] - p[lo]) / double(std::max<size_t>(1, hi - lo)) + 1e-12));
    }
    const double top = *std::max_element(level.begin(), level.end());
    Vec loud_lv, idx;
    for (size_t i = 0; i < level.size(); ++i)
        if (level[i] > top - 30.0) {
            loud_lv.push_back(level[i]);
            idx.push_back(double(i));
        }
    if (loud_lv.size() < 4) return x;
    const double med = dsp::median(loud_lv);
    Vec g_at(idx.size());
    for (size_t k = 0; k < idx.size(); ++k)
        g_at[k] = std::clamp(-amount * (loud_lv[k] - med), -max_db, max_db);
    // into and out of silence the gain holds the nearest playing moment's value
    Vec g = interp_index(level.size(), idx, g_at);
    // a 4 s glide: edge-padded 9-point Hann mean (np.convolve "valid")
    const Vec k = hanning(9);
    const double ks = std::accumulate(k.begin(), k.end(), 0.0);
    Vec sm(g.size());
    for (size_t i = 0; i < g.size(); ++i) {
        double s = 0.0;
        for (size_t j = 0; j < 9; ++j) {
            const int64_t src = std::clamp<int64_t>(int64_t(i) + int64_t(j) - 4, 0, int64_t(g.size()) - 1);
            s += g[size_t(src)] * k[8 - j];
        }
        sm[i] = s / ks;
    }
    Vec curve = interp_index(n, centres, sm);
    for (double& v : curve) v = std::pow(10.0, v / 20.0);
    return scale_by(x, curve);
}

// ================================================================================================ dynamics.py
Stereo compressor(const Stereo& x, int rate, const Kw& kw) {
    const size_t n = x.size();
    if (n < size_t(BLOCK)) return x;
    const double thr = clampf(kw.num("threshold_db", -20.0), -60.0, 0.0, -20.0);
    const double rt = clampf(kw.num("ratio", 3.0), 1.0, 30.0, 3.0);
    const double knee = clampf(kw.num("knee_db", 6.0), 0.0, 24.0, 6.0);
    Vec lv = block_power(x);
    for (double& v : lv) v = 10.0 * std::log10(v + 1e-12);
    lv = follow(lv, rate, clampf(kw.num("attack_ms", 10.0), 0.1, 200.0, 10.0),
                clampf(kw.num("release_ms", 120.0), 5.0, 3000.0, 120.0));
    const double slope = 1.0 - 1.0 / rt, makeup = clampf(kw.num("makeup_db", 0.0), 0.0, 24.0, 0.0);
    Vec g(lv.size());
    for (size_t i = 0; i < lv.size(); ++i) {
        const double over = lv[i] - thr;
        double v;
        if (knee > 0)
            v = over <= -knee / 2 ? 0.0 : over >= knee / 2 ? -slope * over
                                                              : -slope * (over + knee / 2) * (over + knee / 2) / (2 * knee);
        else
            v = over > 0 ? -slope * over : 0.0;
        g[i] = v + makeup;
    }
    return scale_by(x, spread(g, n));
}

Stereo limiter(const Stereo& x, int rate, const Kw& kw) {
    const size_t n = x.size();
    if (n == 0) return x;
    const double thr = std::pow(10.0, clampf(kw.num("threshold_db", -1.0), -30.0, 0.0, -1.0) / 20.0);
    const size_t look = std::max<size_t>(1, size_t(0.002 * rate));
    const size_t nb = (n + BLOCK - 1) / BLOCK;
    Vec pk(nb, 0.0);
    for (size_t i = look; i < n; ++i) {   // the gain leads the signal by `look`
        const double v = std::max(std::abs(x.l[i]), std::abs(x.r[i]));
        const size_t b = (i - look) / BLOCK;
        pk[b] = std::max(pk[b], v);
    }
    for (size_t b = 0; b + 1 < nb; ++b) pk[b] = std::max(pk[b], pk[b + 1]);   // a block's peak is the next one's too
    Vec want(nb), neg(nb);
    for (size_t b = 0; b < nb; ++b) {
        want[b] = 20.0 * std::log10(std::min(1.0, thr / std::max(pk[b], 1e-9)));
        neg[b] = -want[b];
    }
    Vec g = follow(neg, rate, 0.05, clampf(kw.num("release_ms", 80.0), 5.0, 2000.0, 80.0));
    for (size_t b = 0; b < nb; ++b) g[b] = std::min(-g[b], want[b]);
    Stereo y = scale_by(x, spread(g, n));
    for (int c = 0; c < 2; ++c)
        for (double& v : y.ch(c)) v = std::clamp(v, -thr, thr);
    return y;
}

// ================================================================================================ delay.py
namespace {
// [m] responses: from input channel i to output channel o (ir[i][o]).
std::array<std::array<Vec, 2>, 2> delay_ir(int rate, double seconds, double feedback, double damp_hz,
                                           double low_cut_hz, bool pingpong) {
    const size_t d = std::max<size_t>(1, size_t(std::llround(seconds * rate)));
    const double fb = clampf(feedback, 0.0, 0.92, 0.3);
    int reps = fb < 1e-3 ? 1 : std::min(MAX_REPEATS, int(std::ceil(std::log(1e-3) / std::log(fb))));
    reps = std::max(1, std::min(reps, int(MAX_TAIL_S / std::max(seconds, 1e-3))));
    const size_t k = 257;
    const Vec f = rfftfreq(512, 1.0 / rate);
    const Vec win = hanning(k);
    const size_t m = d * size_t(reps) + k + 8;
    std::array<std::array<Vec, 2>, 2> ir;
    for (auto& a : ir)
        for (auto& v : a) v.assign(m, 0.0);
    for (int r = 1; r <= reps; ++r) {
        std::vector<Complex> spec(f.size());
        for (size_t i = 0; i < f.size(); ++i) {
            const double lp = damp_hz >= 19000.0 ? 1.0 : 1.0 / std::sqrt(1.0 + std::pow(f[i] / std::max(200.0, damp_hz), 2));
            const double hp = 1.0 / std::sqrt(1.0 + std::pow(std::max(1.0, low_cut_hz) / std::max(f[i], 1e-3), 2));
            spec[i] = std::pow(lp, r) * hp;
        }
        const Vec raw = irfft(spec, 512);
        Vec kern(k);
        for (size_t i = 0; i < k; ++i)   // np.roll(raw, k // 2)[:k]
            kern[i] = raw[(i + 512 - k / 2) % 512] * win[i] * std::pow(fb, r - 1);
        const size_t at = d * size_t(r) >= k / 2 ? d * size_t(r) - k / 2 : 0;
        for (size_t i = 0; i < k && at + i < m; ++i) {
            if (pingpong) {   // the first repeat left, the next right, ...
                const int ch = (r - 1) % 2;
                ir[0][ch][at + i] += 0.5 * kern[i];
                ir[1][ch][at + i] += 0.5 * kern[i];
            } else {
                ir[0][0][at + i] += kern[i];
                ir[1][1][at + i] += kern[i];
            }
        }
    }
    return ir;
}
}  // namespace

Stereo delay(const Stereo& x, int rate, const Kw& kw) {
    double seconds;
    if (kw.truthy("beats") != 0.0)
        seconds = 60.0 / clampf(kw.num("bpm", 120.0), 20.0, 400.0, 120.0) * clampf(kw.num("beats", 0.5), 1.0 / 32, 8.0, 0.5);
    else
        seconds = clampf(kw.num("ms", NAN), 1.0, 2000.0, 250.0) / 1000.0;
    seconds = std::min(seconds, 2.0);
    const auto ir = delay_ir(rate, seconds, kw.num("feedback", 0.3), clampf(kw.num("damp_hz", 4500.0), 300.0, 20000.0, 4500.0),
                             clampf(kw.num("low_cut_hz", 180.0), 0.0, 2000.0, 180.0), kw.flag("pingpong", false));
    Stereo wet = convolve2(x.l, ir[0][0], ir[0][1]);
    wet += convolve2(x.r, ir[1][0], ir[1][1]);
    const double mix = clampf(kw.num("mix", 0.25), 0.0, 1.0, 0.25);
    Stereo y = x;
    y.add_at(wet, 0, mix);
    return y;
}

// ================================================================================================ chorus.py
Stereo chorus(const Stereo& x, int rate, const Kw& kw) {
    const int v = int(clampf(kw.num("voices", 3), 1, 6, 3));
    const double hz = clampf(kw.num("hz", 0.6), 0.02, 8.0, 0.6), depth = clampf(kw.num("depth_ms", 2.5), 0.0, 12.0, 2.5);
    const double base = clampf(kw.num("delay_ms", 14.0), 2.0, 40.0, 14.0);
    const double sp = clampf(kw.num("spread", 1.0), 0.0, 1.0, 1.0);
    const int64_t seed = int64_t(kw.num("seed", 0));
    const Vec mono = x.mid();
    Stereo wet(x.size());
    for (int i = 0; i < v; ++i) {
        const double ph = double(i) / v;
        const Vec y = moved(mono, rate, base * (1.0 + 0.23 * i), depth, hz * (1.0 + 0.11 * i), ph, "sine", seed + i);
        const double p = v == 1 ? 0.0 : (2.0 * i / (v - 1) - 1.0) * sp;
        const double a = (p + 1.0) * PI / 4.0;
        for (size_t j = 0; j < y.size(); ++j) {
            wet.l[j] += y[j] * std::cos(a);
            wet.r[j] += y[j] * std::sin(a);
        }
    }
    wet *= std::sqrt(2.0 / v);
    const double m = clampf(kw.num("mix", 0.3), 0.0, 1.0, 0.3);
    Stereo out = x;
    out *= 1.0 - 0.3 * m;
    out.add_at(wet, 0, m);
    return out;
}

Stereo flanger(const Stereo& x, int rate, const Kw& kw) {
    const double fb = clampf(kw.num("feedback", 0.5), 0.0, 0.85, 0.5);
    const double hz = clampf(kw.num("hz", 0.25), 0.02, 5.0, 0.25), depth = clampf(kw.num("depth_ms", 2.0), 0.1, 6.0, 2.0);
    const double base = std::max(depth + 0.2, clampf(kw.num("delay_ms", 2.5), 0.3, 10.0, 2.5));
    Stereo out(x.size());
    for (int c = 0; c < 2; ++c) {
        const double ph = 0.25 * c;   // the two sides a quarter cycle apart
        Vec cur = x.ch(c);
        Vec& wet = out.ch(c);
        for (int k = 1; k <= 4; ++k) {   // the fed-back sweep, four passes deep
            cur = moved(cur, rate, base, depth, hz, ph);
            const double g = std::pow(fb, k - 1);
            for (size_t i = 0; i < cur.size(); ++i) wet[i] += cur[i] * g;
        }
    }
    const double m = clampf(kw.num("mix", 0.5), 0.0, 1.0, 0.5);
    Stereo y = x;
    y *= 1.0 - 0.5 * m;
    y.add_at(out, 0, m * 0.7);
    return y;
}

Stereo vibrato(const Stereo& x, int rate, const Kw& kw) {
    const double hz = clampf(kw.num("hz", 5.5), 0.1, 12.0, 5.5);
    const double ratio = std::pow(2.0, clampf(kw.num("cents", 18.0), 0.0, 100.0, 18.0) / 1200.0) - 1.0;
    const double depth_ms = 1000.0 * ratio / (2.0 * PI * hz);
    return Stereo(moved(x.l, rate, depth_ms + 0.5, depth_ms, hz, 0.0), moved(x.r, rate, depth_ms + 0.5, depth_ms, hz, 0.0));
}

// ================================================================================================ distortion.py
const std::vector<std::string> DIST_KINDS = {"tape", "tube", "hard", "fuzz", "fold", "crush"};

namespace {
Vec halfband(size_t taps = 63) {
    const Vec bw = blackman(taps);
    Vec h(taps);
    double s = 0.0;
    for (size_t i = 0; i < taps; ++i) {
        const double t = (double(i) - double(taps / 2)) / 2.0;
        h[i] = (t == 0.0 ? 1.0 : std::sin(PI * t) / (PI * t)) * bw[i];
        s += h[i];
    }
    for (double& v : h) v /= s;
    return h;
}

double curve(double y, const std::string& kind) {
    if (kind == "tube") {
        const double z = y + 0.25;
        return (z >= 0 ? std::tanh(z) : std::tanh(z * 0.6) / 0.6) - std::tanh(0.25);
    }
    if (kind == "hard") return std::clamp(y, -1.0, 1.0);
    if (kind == "fuzz") {
        const double z = y + 0.1;
        const double sg = z > 0 ? 1.0 : z < 0 ? -1.0 : 0.0;
        return sg * (1.0 - std::exp(-std::abs(z) * 3.0)) - (1.0 - std::exp(-0.3));
    }
    if (kind == "fold") return std::sin(0.5 * PI * y);
    return std::tanh(y);
}
}  // namespace

Stereo distortion(const Stereo& x, int rate, const Kw& kw) {
    std::string kind = kw.str("kind", "tape");
    if (std::find(DIST_KINDS.begin(), DIST_KINDS.end(), kind) == DIST_KINDS.end()) kind = "tape";
    const double drive = db(clampf(kw.num("drive_db", 6.0), 0.0, 36.0, 6.0));
    double peak = x.peak();
    if (peak == 0.0) peak = 1.0;
    const size_t n = x.size();
    Stereo wet(n);
    if (kind == "crush") {
        const size_t step = std::max<size_t>(1, size_t(std::llround(rate / clampf(kw.num("rate_hz", 11025.0), 1000.0, double(rate), 11025.0))));
        const double q = std::pow(2.0, clampf(kw.num("bits", 8.0), 2.0, 16.0, 8.0) - 1.0);
        for (int c = 0; c < 2; ++c)
            for (size_t i = 0; i < n; ++i) {
                const double y = x.ch(c)[i / step * step] / peak * drive;   // sample-and-hold
                wet.ch(c)[i] = std::nearbyint(std::clamp(y / drive, -1.0, 1.0) * q) / q;   // round half to even
            }
    } else {
        const Vec h = halfband();
        Vec h2(h);
        for (double& v : h2) v *= 2.0;
        for (int c = 0; c < 2; ++c) {
            Vec up(2 * n, 0.0);
            for (size_t i = 0; i < n; ++i) up[2 * i] = x.ch(c)[i] / peak * drive;
            Vec u = dsp::convolve_same(up, h2);
            for (double& v : u) v = curve(v, kind);
            const Vec d = dsp::convolve_same(u, h);
            double mean = 0.0;
            for (size_t i = 0; i < n; ++i) {
                wet.ch(c)[i] = d[2 * i];
                mean += d[2 * i];
            }
            mean = n ? mean / double(n) : 0.0;   // an asymmetric curve leaves a DC step
            for (double& v : wet.ch(c)) v -= mean;
        }
    }
    wet = lowpass(wet, rate, clampf(kw.num("tone_hz", 9000.0), 500.0, 20000.0, 9000.0));
    wet = match_level(wet, x);
    const double m = clampf(kw.num("mix", 1.0), 0.0, 1.0, 1.0);
    Stereo out = x;
    out *= 1.0 - m;
    out.add_at(wet, 0, m);
    return match_level(out, x, 6.0);
}

// ================================================================================================ stereo.py
double width_db(const Stereo& x) {
    double m = 0.0, s = 0.0;
    for (size_t i = 0; i < x.size(); ++i) {
        const double mid = 0.5 * (x.l[i] + x.r[i]), side = 0.5 * (x.l[i] - x.r[i]);
        m += mid * mid;
        s += side * side;
    }
    if (x.empty()) return -120.0;
    m /= double(x.size());
    s /= double(x.size());
    return s <= 1e-14 || m <= 1e-14 ? -120.0 : 10.0 * std::log10(s / m);
}

Stereo mono_below(const Stereo& x, int rate, const Kw& kw) {
    Vec side(x.size()), mid(x.size());
    for (size_t i = 0; i < x.size(); ++i) {
        side[i] = 0.5 * (x.l[i] - x.r[i]);
        mid[i] = 0.5 * (x.l[i] + x.r[i]);
    }
    const Vec hi = highpass(side, rate, clampf(kw.num("hz", 120.0), 20.0, 500.0, 120.0), 4);
    Stereo out(x.size());
    for (size_t i = 0; i < x.size(); ++i) {
        out.l[i] = mid[i] + hi[i];
        out.r[i] = mid[i] - hi[i];
    }
    return out;
}

Stereo widen(const Stereo& x, int rate, const Kw& kw) {
    const double a = clampf(kw.num("amount", 0.5), 0.0, 1.0, 0.5);
    if (a <= 0) return x;
    std::string method = kw.str("method", "auto");
    if (method != "comb" && method != "haas" && method != "ms") method = width_db(x) < -20.0 ? "comb" : "ms";
    const double low = clampf(kw.num("low_hz", 200.0), 40.0, 800.0, 200.0);
    const size_t n = x.size();
    Vec mid(n), side(n);
    for (size_t i = 0; i < n; ++i) {
        mid[i] = 0.5 * (x.l[i] + x.r[i]);
        side[i] = 0.5 * (x.l[i] - x.r[i]);
    }
    const double d = clampf(kw.num("ms", 11.0), 3.0, 35.0, 11.0) * rate / 1000.0;
    auto shifted = [n](double by) {
        Vec p(n);
        for (size_t i = 0; i < n; ++i) p[i] = double(i) - by;
        return p;
    };
    Stereo out(n);
    if (method == "comb") {
        const Vec hi = highpass(mid, rate, low, 4);
        const Vec s1 = read_at(hi, shifted(d));
        const Vec s2 = read_at(lowpass(hi, rate, 5000.0), shifted(d * 1.73));   // a later, darker tap fills the notches
        for (size_t i = 0; i < n; ++i) {
            const double s = s1[i] * a + s2[i] * a * 0.5;
            out.l[i] = mid[i] + side[i] + s;
            out.r[i] = mid[i] - side[i] - s;
        }
        return out;
    }
    if (method == "haas") {
        const Vec late = read_at(lowpass(x.r, rate, 9000.0), shifted(d));
        const Vec lows = lowpass(x.r, rate, low);
        const Vec late_lows = lowpass(late, rate, low);
        out.l = x.l;
        for (size_t i = 0; i < n; ++i) out.r[i] = x.r[i] * (1.0 - a) + (late[i] - late_lows[i] + lows[i]) * a;
        return out;
    }
    const Vec hi = highpass(side, rate, low, 4);
    const double g = std::pow(10.0, a * 6.0 / 20.0) - 1.0;   // up to +6 dB on the sides above low_hz
    for (size_t i = 0; i < n; ++i) {
        out.l[i] = x.l[i] + hi[i] * g;
        out.r[i] = x.r[i] - hi[i] * g;
    }
    return out;
}

// ================================================================================================ tone.py
Stereo tone(const Stereo& x, int rate, const Kw& kw) {
    const double lc = clampf(kw.num("low_cut_hz", 0.0), 0.0, 2000.0, 0.0);
    const double hc = clampf(kw.num("high_cut_hz", 0.0), 0.0, 20000.0, 0.0);
    const double ls = clampf(kw.num("low_shelf_db", 0.0), -18.0, 18.0, 0.0);
    const double hs = clampf(kw.num("high_shelf_db", 0.0), -18.0, 18.0, 0.0);
    const double lf = clampf(kw.num("low_shelf_hz", 120.0), 30.0, 1000.0, 120.0);
    const double hf = clampf(kw.num("high_shelf_hz", 6000.0), 1000.0, 16000.0, 6000.0);
    const double bd = clampf(kw.num("bell_db", 0.0), -18.0, 18.0, 0.0);
    const double bf = clampf(kw.num("bell_hz", 1000.0), 30.0, 16000.0, 1000.0);
    const double bq = clampf(kw.num("bell_q", 1.0), 0.2, 8.0, 1.0);
    const double tilt = clampf(kw.num("tilt_db", 0.0), -6.0, 6.0, 0.0);
    auto response = [=](double f) {
        double g = 1.0;
        const double fs = std::max(f, 1.0);
        if (lc > 0) g /= std::sqrt(1.0 + std::pow(lc / fs, 4));
        if (hc > 0) g /= std::sqrt(1.0 + std::pow(f / hc, 4));
        if (ls != 0.0) g *= std::pow(db(ls), 1.0 / (1.0 + (fs / lf) * (fs / lf)));
        if (hs != 0.0) g *= std::pow(db(hs), 1.0 / (1.0 + (hf / fs) * (hf / fs)));
        if (bd != 0.0) {
            const double q = bq * (fs / bf - bf / fs);
            g *= std::pow(db(bd), 1.0 / (1.0 + q * q));
        }
        if (tilt != 0.0) g *= std::pow(db(tilt), std::clamp(std::log2(fs / 1000.0), -5.0, 4.4));
        return g;
    };
    return spectral(x, rate, response);
}

// ================================================================================================ polish.py
Stereo exciter(const Stereo& x, int rate, const Kw& kw) {
    if (x.empty()) return x;
    const double f = clampf(kw.num("freq_hz", 3000.0), 1000.0, 12000.0, 3000.0);
    const double drive = clampf(kw.num("drive_db", 12.0), 0.0, 30.0, 12.0);
    const double m = clampf(kw.num("mix", 0.1), 0.0, 0.5, 0.1);
    if (m <= 0) return x;
    const Stereo hi = highpass(x, rate, f, 2);
    const double h_rms = fx::rms(hi);
    if (h_rms <= 1e-9) return x;
    Stereo wet(x.size());
    const double k = std::pow(10.0, drive / 20.0);
    double pk = hi.peak();
    if (pk == 0.0) pk = 1.0;
    for (int c = 0; c < 2; ++c)
        for (size_t i = 0; i < x.size(); ++i) {
            const double h = hi.ch(c)[i];
            double w = std::abs(h);
            if (drive > 0) w += 0.25 * std::abs(h - std::tanh(h * (k / pk)) * (pk / k));   // rounder peaks
            wet.ch(c)[i] = w;
        }
    wet = highpass(wet, rate, f, 2);
    double w_rms = fx::rms(wet);
    if (w_rms == 0.0) w_rms = 1.0;
    Stereo out = x;
    out.add_at(wet, 0, m * (h_rms / w_rms));
    return out;
}

Stereo transient(const Stereo& x, int rate, const Kw& kw) {
    const size_t n = x.size();
    if (n < size_t(4 * BLOCK)) return x;
    const double a = clampf(kw.num("attack_db", 3.0), -6.0, 9.0, 3.0);
    const double s = clampf(kw.num("sustain_db", -2.0), -9.0, 6.0, -2.0);
    if (a == 0 && s == 0) return x;
    Vec lv = block_power(x);
    for (double& v : lv) v = 10.0 * std::log10(v + 1e-12);
    const Vec fast = follow(lv, rate, 1.0, 40.0), slow = follow(lv, rate, 25.0, 250.0);
    const double floor_db = *std::max_element(lv.begin(), lv.end()) - 60.0;   // silence and ring-out: left alone
    Vec g(lv.size());
    for (size_t i = 0; i < lv.size(); ++i) {
        const double d = fast[i] - slow[i];
        g[i] = lv[i] < floor_db ? 0.0 : d > 0 ? a * std::clamp(d / 6.0, 0.0, 1.0) : s * std::clamp(-d / 6.0, 0.0, 1.0);
    }
    g = dsp::convolve_same(g, Vec(3, 1.0 / 3.0));   // the gain moves smoothly: no zipper on a held note
    return scale_by(x, spread(g, n));
}

}  // namespace pmg::fx
