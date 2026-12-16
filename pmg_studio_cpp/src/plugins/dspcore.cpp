#include "pmg/plugins/dspcore.h"
#include "pmg/fft.h"

#include <algorithm>
#include <cmath>
#include <map>
#include <mutex>
#include <stdexcept>
#include <tuple>

namespace pmg::dsp {

const std::vector<std::string> NOTE_NAMES = {"C", "C#", "D", "D#", "E", "F", "F#", "G", "G#", "A", "A#", "B"};

const std::map<std::string, std::vector<int>> SCALES = {
    {"chromatic", {0, 1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11}}, {"major", {0, 2, 4, 5, 7, 9, 11}},
    {"minor", {0, 2, 3, 5, 7, 8, 10}}, {"harm_minor", {0, 2, 3, 5, 7, 8, 11}}, {"dorian", {0, 2, 3, 5, 7, 9, 10}},
    {"mixolydian", {0, 2, 4, 5, 7, 9, 10}}, {"pent_major", {0, 2, 4, 7, 9}}, {"pent_minor", {0, 3, 5, 7, 10}},
    {"blues", {0, 3, 5, 6, 7, 10}}, {"phrygian", {0, 1, 3, 5, 7, 8, 10}}, {"lydian", {0, 2, 4, 6, 7, 9, 11}},
    {"locrian", {0, 1, 3, 5, 6, 8, 10}}, {"mel_minor", {0, 2, 3, 5, 7, 9, 11}},
    {"spanish", {0, 1, 4, 5, 7, 8, 10}}, {"whole_tone", {0, 2, 4, 6, 8, 10}}};

const std::map<std::string, double> DIVISIONS = {
    {"1/32", 0.125}, {"1/16", 0.25}, {"1/16d", 0.375}, {"1/8", 0.5}, {"3/16", 0.75}, {"1/8d", 0.75},
    {"1/4", 1.0},    {"1/4d", 1.5},  {"1/2", 2.0},     {"1/1", 4.0}, {"1/2d", 3.0},  {"1/4t", 2.0 / 3.0},
    {"1/8t", 1.0 / 3.0}, {"1/16t", 1.0 / 6.0}, {"1/32t", 1.0 / 12.0}, {"1/64", 0.0625}};

const std::map<std::string, std::string> GATE_PATTERNS = {
    {"straight", "1010101010101010"}, {"pump", "0111011101110111"}, {"trance", "1101101101101101"},
    {"stutter", "1111000011001100"},  {"offbeat", "0101010101010101"}, {"build", "1000100010101111"},
    {"chop", "1011011010110110"},     {"half", "1100110011001100"}};

// ------------------------------------------------------------------------------------------------ Stereo
Vec Stereo::mid() const {
    Vec m(size());
    for (size_t i = 0; i < m.size(); ++i) m[i] = 0.5 * (l[i] + r[i]);
    return m;
}

double Stereo::peak() const {
    double p = 0.0;
    for (size_t i = 0; i < size(); ++i) p = std::max(p, std::max(std::abs(l[i]), std::abs(r[i])));
    return p;
}

Stereo& Stereo::operator+=(const Stereo& o) {
    size_t n = std::min(size(), o.size());
    for (size_t i = 0; i < n; ++i) { l[i] += o.l[i]; r[i] += o.r[i]; }
    return *this;
}

Stereo& Stereo::operator*=(double g) {
    for (auto& v : l) v *= g;
    for (auto& v : r) v *= g;
    return *this;
}

void Stereo::add_at(const Stereo& w, size_t s0, double g) {
    if (s0 >= size()) return;
    size_t e = std::min(size(), s0 + w.size());
    for (size_t i = s0; i < e; ++i) { l[i] += g * w.l[i - s0]; r[i] += g * w.r[i - s0]; }
}

Stereo Stereo::slice(size_t a, size_t b) const {
    b = std::min(b, size());
    if (a >= b) return Stereo();
    return Stereo(Vec(l.begin() + long(a), l.begin() + long(b)), Vec(r.begin() + long(a), r.begin() + long(b)));
}

void Stereo::sanitize() {
    for (auto* c : {&l, &r})
        for (auto& v : *c)
            if (!std::isfinite(v)) v = 0.0;
}

// ------------------------------------------------------------------------------------------------ Rng
static uint64_t splitmix(uint64_t& x) {
    uint64_t z = (x += 0x9E3779B97F4A7C15ULL);
    z = (z ^ (z >> 30)) * 0xBF58476D1CE4E5B9ULL;
    z = (z ^ (z >> 27)) * 0x94D049BB133111EBULL;
    return z ^ (z >> 31);
}

uint64_t mix_seed(std::initializer_list<uint64_t> parts) {
    uint64_t h = 0x243F6A8885A308D3ULL;
    for (uint64_t p : parts) { h ^= p + 0x9E3779B97F4A7C15ULL + (h << 6) + (h >> 2); splitmix(h); }
    return h;
}

uint64_t str_seed(const std::string& s) {
    uint64_t h = 1469598103934665603ULL;
    for (unsigned char c : s) { h ^= c; h *= 1099511628211ULL; }
    return h;
}

Rng::Rng(uint64_t seed) {
    uint64_t s = seed;
    std::seed_seq seq{uint32_t(splitmix(s)), uint32_t(splitmix(s)), uint32_t(splitmix(s)), uint32_t(splitmix(s))};
    eng_.seed(seq);
}

Rng Rng::of(std::initializer_list<uint64_t> seeds) { return Rng(mix_seed(seeds)); }

Rng Rng::entropy() {
    std::random_device rd;
    return Rng((uint64_t(rd()) << 32) ^ rd());
}

double Rng::random() { return std::uniform_real_distribution<double>(0.0, 1.0)(eng_); }
double Rng::uniform(double lo, double hi) { return lo + (hi - lo) * random(); }
double Rng::normal(double mu, double sigma) { return std::normal_distribution<double>(mu, sigma)(eng_); }

int64_t Rng::integers(int64_t lo, int64_t hi) {
    if (hi <= lo) return lo;
    return std::uniform_int_distribution<int64_t>(lo, hi - 1)(eng_);
}

Vec Rng::uniform_vec(size_t n, double lo, double hi) {
    Vec v(n);
    for (auto& x : v) x = uniform(lo, hi);
    return v;
}

Vec Rng::normal_vec(size_t n) {
    std::normal_distribution<double> d(0.0, 1.0);
    Vec v(n);
    for (auto& x : v) x = d(eng_);
    return v;
}

// ------------------------------------------------------------------------------------------------ small helpers
Vec midi_hz(const Vec& p) {
    Vec f(p.size());
    for (size_t i = 0; i < p.size(); ++i) f[i] = midi_hz(p[i]);
    return f;
}

double db(double x) { return 20.0 * std::log10(std::max(std::abs(x), 1e-12)); }

Vec db(const Vec& x) {
    Vec o(x.size());
    for (size_t i = 0; i < x.size(); ++i) o[i] = db(x[i]);
    return o;
}

Vec from_db(const Vec& d) {
    Vec o(d.size());
    for (size_t i = 0; i < d.size(); ++i) o[i] = from_db(d[i]);
    return o;
}

Vec linspace(double a, double b, size_t n) {
    Vec v(n);
    if (n == 1) { v[0] = a; return v; }
    for (size_t i = 0; i < n; ++i) v[i] = a + (b - a) * double(i) / double(n - 1);
    return v;
}

Vec arange_t(size_t n, int sr) {
    Vec t(n);
    for (size_t i = 0; i < n; ++i) t[i] = double(i) / sr;
    return t;
}

Vec hanning(size_t n, bool periodic) {
    Vec w(n);
    if (n == 1) { w[0] = 1.0; return w; }
    double d = periodic ? double(n) : double(n - 1);
    for (size_t i = 0; i < n; ++i) w[i] = 0.5 - 0.5 * std::cos(TWO_PI * double(i) / d);
    return w;
}

Vec blackman(size_t n) {
    Vec w(n);
    if (n == 1) { w[0] = 1.0; return w; }
    for (size_t i = 0; i < n; ++i) {
        double a = TWO_PI * double(i) / double(n - 1);
        w[i] = 0.42 - 0.5 * std::cos(a) + 0.08 * std::cos(2.0 * a);
    }
    return w;
}

Vec convolve_same(const Vec& x, const Vec& h) {
    size_t N = x.size(), M = h.size();
    if (N == 0 || M == 0) return Vec();
    size_t L = std::max(N, M);
    size_t off = (std::min(N, M) - 1) / 2;
    Vec out(L, 0.0);
    for (size_t o = 0; o < L; ++o) {
        size_t k = o + off;                 // index into the full convolution
        size_t j0 = k >= N - 1 ? k - (N - 1) : 0;
        size_t j1 = std::min(M - 1, k);
        double s = 0.0;
        for (size_t j = j0; j <= j1; ++j) s += h[j] * x[k - j];
        out[o] = s;
    }
    return out;
}

double percentile(Vec v, double q) {
    if (v.empty()) return 0.0;
    std::sort(v.begin(), v.end());
    double pos = clip(q, 0.0, 100.0) / 100.0 * double(v.size() - 1);
    size_t i = size_t(std::floor(pos));
    double f = pos - double(i);
    return i + 1 < v.size() ? v[i] * (1.0 - f) + v[i + 1] * f : v[i];
}

double median(Vec v) { return percentile(std::move(v), 50.0); }

Vec interp(const Vec& xq, const Vec& xp, const Vec& fp, double left, double right) {
    Vec out(xq.size());
    if (xp.empty()) return out;
    double lv = std::isnan(left) ? fp.front() : left, rv = std::isnan(right) ? fp.back() : right;
    for (size_t i = 0; i < xq.size(); ++i) {
        double x = xq[i];
        if (x < xp.front()) { out[i] = lv; continue; }
        if (x > xp.back()) { out[i] = rv; continue; }
        size_t j = size_t(std::upper_bound(xp.begin(), xp.end(), x) - xp.begin());
        if (j == 0) { out[i] = fp.front(); continue; }
        if (j >= xp.size()) { out[i] = fp.back(); continue; }
        double x0 = xp[j - 1], x1 = xp[j];
        double t = x1 > x0 ? (x - x0) / (x1 - x0) : 0.0;
        out[i] = fp[j - 1] + (fp[j] - fp[j - 1]) * t;
    }
    return out;
}

double mean(const Vec& x) {
    if (x.empty()) return 0.0;
    double s = 0.0;
    for (double v : x) s += v;
    return s / double(x.size());
}

double rms(const Vec& x) {
    if (x.empty()) return 0.0;
    double s = 0.0;
    for (double v : x) s += v * v;
    return std::sqrt(s / double(x.size()));
}

double rms(const Stereo& x) {
    if (x.empty()) return 0.0;
    double s = 0.0;
    for (size_t i = 0; i < x.size(); ++i) s += x.l[i] * x.l[i] + x.r[i] * x.r[i];
    return std::sqrt(s / double(2 * x.size()));
}

// ------------------------------------------------------------------------------------------------ oscillators
void phase_ramp(const Vec& freq, size_t n, int sr, double phase0, Vec& ph, Vec& inc) {
    ph.assign(n, 0.0);
    inc.assign(n, 0.0);
    for (size_t i = 0; i < n; ++i) inc[i] = (freq.size() == 1 ? freq[0] : (i < freq.size() ? freq[i] : freq.back())) / sr;
    double acc = 0.0;
    for (size_t i = 0; i < n; ++i) {
        double v = std::fmod(acc + phase0, 1.0);
        ph[i] = v < 0 ? v + 1.0 : v;
        acc += inc[i];
    }
}

static inline double blep(double t, double dt) {
    if (t < dt) { double x = t / dt; return 2.0 * x - x * x - 1.0; }
    if (t > 1.0 - dt) { double x = (t - 1.0) / dt; return x * x + 2.0 * x + 1.0; }
    return 0.0;
}

static Vec osc_impl(const std::string& wave, const Vec& freq, size_t n, int sr, double pw, Rng& rng, double phase0) {
    if (n == 0) return Vec();
    if (wave == "noise") return rng.uniform_vec(n, -1.0, 1.0);
    double p0 = phase0 < 0.0 ? rng.random() : phase0;
    Vec t, dt;
    if (freq.size() == 1) {
        double step = freq[0] / sr;
        t.resize(n);
        dt.assign(n, step);
        for (size_t i = 0; i < n; ++i) {
            double v = std::fmod(p0 + double(i) * step, 1.0);
            t[i] = v < 0 ? v + 1.0 : v;
        }
    } else {
        phase_ramp(freq, n, sr, p0, t, dt);
    }
    for (auto& d : dt) d = clip(d, 1e-9, 0.49);
    Vec y(n);
    if (wave == "sine") {
        for (size_t i = 0; i < n; ++i) y[i] = std::sin(TWO_PI * t[i]);
    } else if (wave == "saw") {
        for (size_t i = 0; i < n; ++i) y[i] = 2.0 * t[i] - 1.0 - blep(t[i], dt[i]);
    } else if (wave == "square" || wave == "pulse") {
        double w = wave == "square" ? 0.5 : clip(pw, 0.05, 0.95);
        for (size_t i = 0; i < n; ++i) {
            double t2 = std::fmod(t[i] + 1.0 - w, 1.0);
            y[i] = (t[i] < w ? 1.0 : -1.0) + blep(t[i], dt[i]) - blep(t2, dt[i]) - (2.0 * w - 1.0);
        }
    } else if (wave == "tri") {
        for (size_t i = 0; i < n; ++i) y[i] = 2.0 * std::abs(2.0 * t[i] - 1.0) - 1.0;
    } else {
        throw std::invalid_argument("unknown wave '" + wave + "'");
    }
    return y;
}

Vec osc(const std::string& wave, double freq, size_t n, int sr, double pw, Rng& rng, double phase0) {
    return osc_impl(wave, Vec{freq}, n, sr, pw, rng, phase0);
}

Vec osc(const std::string& wave, const Vec& freq, size_t n, int sr, double pw, Rng& rng, double phase0) {
    return osc_impl(wave, freq, n, sr, pw, rng, phase0);
}

Vec lfo(const std::string& wave, double rate, size_t n, int sr, Rng& rng, double phase0) {
    Vec y(n);
    if (wave == "sine" || wave == "tri" || wave == "square") {
        for (size_t i = 0; i < n; ++i) {
            double t = std::fmod(double(i) / sr * rate + phase0, 1.0);
            if (t < 0) t += 1.0;
            if (wave == "sine") y[i] = std::sin(TWO_PI * t);
            else if (wave == "tri") y[i] = 2.0 * std::abs(2.0 * t - 1.0) - 1.0;
            else y[i] = t < 0.5 ? 1.0 : -1.0;
        }
        return y;
    }
    if (n == 0) return y;
    std::vector<int64_t> steps(n);
    int64_t mx = 0;
    for (size_t i = 0; i < n; ++i) {
        steps[i] = int64_t(std::floor(double(i) / sr * rate + phase0));
        mx = std::max(mx, steps[i]);
    }
    Vec vals = rng.uniform_vec(size_t(mx) + 1, -1.0, 1.0);
    for (size_t i = 0; i < n; ++i) y[i] = vals[size_t(std::max<int64_t>(0, steps[i]))];
    return y;
}

Stereo pan(const Vec& x, double pos) {
    double a = (clip(pos, -1.0, 1.0) + 1.0) * (PI / 4.0);
    double gl = std::cos(a) * std::sqrt(2.0), gr = std::sin(a) * std::sqrt(2.0);
    Stereo o(x.size());
    for (size_t i = 0; i < x.size(); ++i) { o.l[i] = x[i] * gl; o.r[i] = x[i] * gr; }
    return o;
}

Stereo pan(const Vec& x, const Vec& pos) {
    Stereo o(x.size());
    for (size_t i = 0; i < x.size(); ++i) {
        double a = (clip(i < pos.size() ? pos[i] : pos.back(), -1.0, 1.0) + 1.0) * (PI / 4.0);
        o.l[i] = x[i] * std::cos(a) * std::sqrt(2.0);
        o.r[i] = x[i] * std::sin(a) * std::sqrt(2.0);
    }
    return o;
}

static Stereo unison_impl(const std::string& wave, const Vec& freq, size_t n, int voices, double detune_cents,
                          double spread, int sr, Rng& rng, double pw) {
    int v = std::max(1, voices);
    Vec offs = v > 1 ? linspace(-1.0, 1.0, size_t(v)) : Vec{0.0};
    Stereo out(n);
    for (double o : offs) {
        double k = std::pow(2.0, o * detune_cents / 1200.0);
        Vec f(freq);
        for (auto& x : f) x *= k;
        out += pan(osc_impl(wave, f, n, sr, pw, rng, -1.0), o * spread);
    }
    out *= 1.0 / std::sqrt(double(v));
    return out;
}

Stereo unison(const std::string& wave, double freq, size_t n, int voices, double detune_cents, double spread, int sr,
              Rng& rng, double pw) {
    return unison_impl(wave, Vec{freq}, n, voices, detune_cents, spread, sr, rng, pw);
}

Stereo unison(const std::string& wave, const Vec& freq, size_t n, int voices, double detune_cents, double spread,
              int sr, Rng& rng, double pw) {
    return unison_impl(wave, freq, n, voices, detune_cents, spread, sr, rng, pw);
}

// ------------------------------------------------------------------------------------------------ envelopes
Vec adsr(size_t n, size_t n_on, double a, double d, double s, double r, int sr) {
    a = std::max(a, 5e-4);
    d = std::max(d, 1e-3);
    r = std::max(r, 1e-3);
    double ton = double(n_on) / sr;
    auto on = [&](double tt) { return tt < a ? tt / a : s + (1.0 - s) * std::exp(-4.6 * std::max(tt - a, 0.0) / d); };
    double lvl = on(ton);
    Vec env(n);
    for (size_t i = 0; i < n; ++i) {
        double t = double(i) / sr;
        env[i] = t < ton ? on(t) : lvl * std::exp(-4.6 * std::max(t - ton, 0.0) / r);
    }
    size_t fade = std::min(n, size_t(0.004 * sr));
    if (fade > 1)
        for (size_t k = 0; k < fade; ++k) env[n - fade + k] *= 1.0 - double(k) / double(fade - 1);
    return env;
}

double vel_gain(int vel, double sens) {
    double v = double(std::max(1, std::min(127, vel))) / 127.0;
    return (1.0 - sens) + sens * std::pow(v, 1.3);
}

Vec softclip(const Vec& x, double drive) {
    if (drive <= 0.0) return x;
    double k = 1.0 + drive * 9.0, tk = std::tanh(k);
    Vec y(x.size());
    for (size_t i = 0; i < x.size(); ++i) y[i] = std::tanh(k * x[i]) / tk;
    return y;
}

Stereo softclip(const Stereo& x, double drive) { return Stereo(softclip(x.l, drive), softclip(x.r, drive)); }

Vec smooth(const Vec& x, size_t n) {
    if (n <= 1 || x.empty()) return x;
    size_t N = x.size();
    Vec c(N + 1, 0.0);
    for (size_t i = 0; i < N; ++i) c[i + 1] = c[i] + x[i];
    Vec out(N);
    for (size_t i = 0; i < N; ++i) {
        size_t lo = i >= n / 2 ? i - n / 2 : 0;
        size_t hi = std::min(N, i + (n - n / 2));
        out[i] = (c[hi] - c[lo]) / double(hi - lo);
    }
    return out;
}

Stereo smooth(const Stereo& x, size_t n) { return Stereo(smooth(x.l, n), smooth(x.r, n)); }

Vec env_follow(const Vec& m, int sr, double win_ms) {
    Vec sq(m.size());
    for (size_t i = 0; i < m.size(); ++i) sq[i] = m[i] * m[i];
    sq = smooth(sq, std::max<size_t>(2, size_t(win_ms * sr / 1000.0)));
    for (auto& v : sq) v = std::sqrt(std::max(v, 0.0));
    return sq;
}

Vec env_follow(const Stereo& x, int sr, double win_ms) { return env_follow(x.mid(), sr, win_ms); }

// ------------------------------------------------------------------------------------------------ filters
double filter_resp(double f, double fc, double res, const std::string& mode) {
    double q = 0.707 + std::pow(clip(res, 0.0, 1.0), 1.5) * 9.0;
    double r = f / fc;
    auto lp2 = [](double rr, double qq) { return 1.0 / std::sqrt((1.0 - rr * rr) * (1.0 - rr * rr) + (rr / qq) * (rr / qq)); };
    double h;
    if (mode == "lp12") h = lp2(r, q);
    else if (mode == "lp24") h = lp2(r, q) * lp2(r, 0.707);
    else if (mode == "hp12") h = lp2(r > 0 ? 1.0 / std::max(r, 1e-12) : 1e12, q);
    else if (mode == "bp") h = (r / q) * lp2(r, q);
    else if (mode == "notch") h = std::abs(1.0 - r * r) * lp2(r, q);
    else throw std::invalid_argument("unknown filter mode '" + mode + "'");
    return std::isfinite(h) ? h : 0.0;
}

static Vec apply_gains_full(const Vec& x, const Vec& H, size_t L) {
    auto X = pmg::rfft(x, L);
    for (size_t k = 0; k < X.size() && k < H.size(); ++k) X[k] *= H[k];
    Vec y = pmg::irfft(X, L);
    y.resize(x.size());
    return y;
}

static size_t static_len(size_t n) { return next_pow2(n + 8192); }

Vec static_filter(const Vec& x, double cutoff, double res, const std::string& mode, int sr) {
    if (x.empty()) return x;
    size_t L = static_len(x.size());
    Vec f = pmg::rfftfreq(L, 1.0 / sr);
    double fc = std::min(std::max(cutoff, 16.0), 0.47 * sr);
    Vec H(f.size());
    for (size_t k = 0; k < f.size(); ++k) H[k] = filter_resp(f[k], fc, res, mode);
    return apply_gains_full(x, H, L);
}

Vec static_filter(const Vec& x, const Resp& resp, int sr) {
    if (x.empty()) return x;
    size_t L = static_len(x.size());
    Vec f = pmg::rfftfreq(L, 1.0 / sr);
    Vec H(f.size());
    for (size_t k = 0; k < f.size(); ++k) {
        double h = resp(f[k]);
        H[k] = std::isfinite(h) ? h : 0.0;
    }
    return apply_gains_full(x, H, L);
}

Stereo static_filter(const Stereo& x, double cutoff, double res, const std::string& mode, int sr) {
    return Stereo(static_filter(x.l, cutoff, res, mode, sr), static_filter(x.r, cutoff, res, mode, sr));
}

Stereo static_filter(const Stereo& x, const Resp& resp, int sr) {
    return Stereo(static_filter(x.l, resp, sr), static_filter(x.r, resp, sr));
}

// sqrt-Hann analysis and synthesis at 50 % overlap (sums to exactly 1), the response per frame.
static void stft_core(std::vector<const Vec*> ins, std::vector<Vec*> outs, const FrameResp& hfun, size_t nfft, int sr) {
    size_t n = ins[0]->size();
    for (size_t c = 0; c < outs.size(); ++c) outs[c]->assign(n, 0.0);
    if (n == 0) return;
    size_t hop = nfft / 2, pf = nfft - hop;
    size_t total = pf + n + nfft;
    total += (hop - (total - nfft) % hop) % hop;
    size_t F = (total - nfft) / hop + 1;
    Vec w(nfft);
    for (size_t k = 0; k < nfft; ++k) w[k] = std::sqrt(0.5 - 0.5 * std::cos(TWO_PI * double(k) / double(nfft)));
    Vec freqs = pmg::rfftfreq(nfft, 1.0 / sr);
    Vec H(freqs.size(), 1.0);
    std::vector<Vec> acc(ins.size(), Vec(total + nfft, 0.0));
    Vec frame(nfft);
    for (size_t f = 0; f < F; ++f) {
        size_t start = f * hop;                                    // in padded coordinates
        long centre = long(start + nfft / 2) - long(pf);
        size_t centre_c = size_t(std::max(0L, std::min(long(n) - 1, centre)));
        bool any = false;
        for (size_t c = 0; c < ins.size() && !any; ++c) {
            for (size_t k = 0; k < nfft; ++k) {
                long src = long(start + k) - long(pf);
                if (src >= 0 && src < long(n) && (*ins[c])[size_t(src)] != 0.0) { any = true; break; }
            }
        }
        if (!any) continue;
        std::fill(H.begin(), H.end(), 1.0);
        hfun(centre_c, freqs, H);
        for (size_t c = 0; c < ins.size(); ++c) {
            for (size_t k = 0; k < nfft; ++k) {
                long src = long(start + k) - long(pf);
                frame[k] = (src >= 0 && src < long(n)) ? (*ins[c])[size_t(src)] * w[k] : 0.0;
            }
            auto X = pmg::rfft(frame.data(), nfft);
            for (size_t k = 0; k < X.size(); ++k) X[k] *= H[k];
            Vec y = pmg::irfft(X, nfft);
            for (size_t k = 0; k < nfft; ++k) acc[c][start + k] += y[k] * w[k];
        }
    }
    for (size_t c = 0; c < outs.size(); ++c)
        for (size_t i = 0; i < n; ++i) (*outs[c])[i] = acc[c][pf + i];
}

Vec stft_apply(const Vec& x, const FrameResp& hfun, size_t nfft, int sr) {
    Vec y;
    stft_core({&x}, {&y}, hfun, nfft, sr);
    return y;
}

Stereo stft_apply(const Stereo& x, const FrameResp& hfun, size_t nfft, int sr) {
    Stereo y;
    stft_core({&x.l, &x.r}, {&y.l, &y.r}, hfun, nfft, sr);
    return y;
}

static FrameResp tv_resp(const Vec& cutoff, double res, const std::string& mode, int sr) {
    return [&cutoff, res, mode, sr](size_t centre, const Vec& freqs, Vec& H) {
        double fc = cutoff.size() == 1 ? cutoff[0] : cutoff[std::min(centre, cutoff.size() - 1)];
        fc = clip(fc, 16.0, 0.47 * sr);
        for (size_t k = 0; k < freqs.size(); ++k) H[k] = filter_resp(freqs[k], fc, res, mode);
    };
}

Vec tv_filter(const Vec& x, double cutoff, double res, const std::string& mode, int sr) {
    if (!x.empty() && x.size() <= STATIC_MAX) return static_filter(x, cutoff, res, mode, sr);
    Vec c{cutoff};
    return stft_apply(x, tv_resp(c, res, mode, sr), 1024, sr);
}

Vec tv_filter(const Vec& x, const Vec& cutoff, double res, const std::string& mode, int sr, size_t nfft) {
    if (cutoff.size() == 1) return tv_filter(x, cutoff[0], res, mode, sr);
    return stft_apply(x, tv_resp(cutoff, res, mode, sr), nfft, sr);
}

Stereo tv_filter(const Stereo& x, double cutoff, double res, const std::string& mode, int sr) {
    if (!x.empty() && x.size() <= STATIC_MAX) return static_filter(x, cutoff, res, mode, sr);
    Vec c{cutoff};
    return stft_apply(x, tv_resp(c, res, mode, sr), 1024, sr);
}

Stereo tv_filter(const Stereo& x, const Vec& cutoff, double res, const std::string& mode, int sr, size_t nfft) {
    if (cutoff.size() == 1) return tv_filter(x, cutoff[0], res, mode, sr);
    return stft_apply(x, tv_resp(cutoff, res, mode, sr), nfft, sr);
}

Vec fft_convolve(const Vec& x, const Vec& ir) {
    size_t n = x.size(), m = ir.size();
    if (n == 0 || m == 0) return Vec(n, 0.0);
    size_t L = std::max(next_pow2(std::max<size_t>(2, 2 * m)), size_t(1) << 14);
    size_t B = L - m + 1;
    auto irf = pmg::rfft(ir, L);
    Vec out(n + L, 0.0);
    Vec seg(L);
    for (size_t i = 0; i < n; i += B) {
        size_t len = std::min(B, n - i);
        bool any = false;
        for (size_t k = 0; k < len; ++k) if (x[i + k] != 0.0) { any = true; break; }
        if (!any) continue;
        std::fill(seg.begin(), seg.end(), 0.0);
        std::copy(x.begin() + long(i), x.begin() + long(i + len), seg.begin());
        auto S = pmg::rfft(seg.data(), L);
        for (size_t k = 0; k < S.size(); ++k) S[k] *= irf[k];
        Vec y = pmg::irfft(S, L);
        for (size_t k = 0; k < L; ++k) out[i + k] += y[k];
    }
    out.resize(n);
    return out;
}

// ------------------------------------------------------------------------------------------------ delay lines
Vec shift(const Vec& x, long d) {
    Vec out(x.size(), 0.0);
    if (d >= 0 && size_t(d) < x.size())
        std::copy(x.begin(), x.end() - d, out.begin() + d);
    return out;
}

Vec frac_read(const Vec& x, const Vec& delay) {
    size_t n = x.size();
    Vec y(n, 0.0);
    for (size_t i = 0; i < n; ++i) {
        double pos = double(i) - (i < delay.size() ? delay[i] : delay.back());
        double fl = std::floor(pos);
        long i0 = long(fl);
        double fr = pos - fl;
        double a = (i0 >= 0 && i0 < long(n)) ? x[size_t(i0)] : 0.0;
        double b = (i0 + 1 >= 0 && i0 + 1 < long(n)) ? x[size_t(i0 + 1)] : 0.0;
        y[i] = a * (1.0 - fr) + b * fr;
    }
    return y;
}

Stereo chorus(const Stereo& x, double rate, double depth_ms, double base_ms, double mix, int sr) {
    if (mix <= 0) return x;
    Stereo out(x.size());
    for (int c = 0; c < 2; ++c) {
        Vec d(x.size());
        for (size_t i = 0; i < d.size(); ++i)
            d[i] = (base_ms + depth_ms * 0.5 * (1.0 + std::sin(TWO_PI * rate * double(i) / sr + c * PI / 2))) * sr / 1000.0;
        Vec w = frac_read(x.ch(c), d);
        for (size_t i = 0; i < d.size(); ++i) out.ch(c)[i] = x.ch(c)[i] * (1.0 - 0.5 * mix) + w[i] * mix;
    }
    return out;
}

Stereo delay(const Stereo& x, double time_s, double fb, double mix, bool pingpong, int sr, double damp) {
    if (mix <= 0 || time_s <= 0) return x;
    size_t D = std::max<size_t>(1, size_t(time_s * sr));
    fb = clip(fb, 0.0, 0.92);
    int taps = fb <= 0 ? 1 : std::min(16, int(std::ceil(std::log(1e-3) / std::log(fb))) + 1);
    Vec src = pingpong ? x.mid() : Vec();
    Stereo wet(x.size());
    for (int k = 1; k <= taps; ++k) {
        double g = std::pow(fb, k - 1) * std::pow(1.0 - damp, k - 1);
        if (size_t(k) * D >= x.size() || g < 1e-4) break;
        size_t off = size_t(k) * D;
        if (pingpong) {
            Vec& dst = wet.ch((k + 1) % 2);
            for (size_t i = off; i < x.size(); ++i) dst[i] += src[i - off] * g;
        } else {
            for (size_t i = off; i < x.size(); ++i) { wet.l[i] += x.l[i - off] * g; wet.r[i] += x.r[i - off] * g; }
        }
    }
    Stereo out = x;
    out.add_at(wet, 0, mix);
    return out;
}

Stereo reverb(const Stereo& x, double size, double mix, double damp, int sr, int seed) {
    if (mix <= 0) return x;
    static std::mutex mu;
    static std::map<std::tuple<long, long, int, int>, Stereo> cache;
    double rt = 0.3 + 3.2 * size;
    auto key = std::make_tuple(long(std::lround(rt * 100)), long(std::lround(damp * 100)), sr, seed);
    Stereo ir;
    {
        std::lock_guard<std::mutex> lock(mu);
        auto it = cache.find(key);
        if (it != cache.end()) ir = it->second;
    }
    if (ir.empty()) {
        Rng rng(static_cast<uint64_t>(seed));
        size_t m = size_t(rt * sr), pre = size_t(0.012 * sr);
        ir = Stereo(m + pre);
        for (int c = 0; c < 2; ++c) {
            Vec nz = rng.normal_vec(m);
            for (size_t i = 0; i < m; ++i) ir.ch(c)[pre + i] = nz[i] * std::exp(-6.9 * (double(i) / sr) / rt);
        }
        ir = tv_filter(ir, 11000.0 * std::pow(2.0, -damp * 3.0), 0.0, "lp12", sr);
        for (int c = 0; c < 2; ++c) {
            double e = 0.0;
            for (double v : ir.ch(c)) e += v * v;
            double g = 1.0 / (std::sqrt(e) + 1e-12);
            for (auto& v : ir.ch(c)) v *= g;
        }
        std::lock_guard<std::mutex> lock(mu);
        if (cache.size() > 16) cache.clear();
        cache[key] = ir;
    }
    Stereo out(x.size());
    for (int c = 0; c < 2; ++c) {
        Vec wet = fft_convolve(x.ch(c), ir.ch(c));
        for (size_t i = 0; i < x.size(); ++i) out.ch(c)[i] = x.ch(c)[i] * (1.0 - 0.4 * mix) + wet[i] * mix * 0.9;
    }
    return out;
}

Stereo tremolo(const Stereo& x, double rate, double depth, const std::string& mode, int sr) {
    if (depth <= 0) return x;
    Stereo o(x.size());
    for (size_t i = 0; i < x.size(); ++i) {
        double lv = 0.5 * (1.0 + std::sin(TWO_PI * rate * double(i) / sr));
        double gl = 1.0 - depth * lv, gr = mode == "pan" ? 1.0 - depth * (1.0 - lv) : gl;
        o.l[i] = x.l[i] * gl;
        o.r[i] = x.r[i] * gr;
    }
    return o;
}

Stereo wah(const Stereo& x, const std::string& mode, double rate, double depth, double center, double q, int sr,
           double mix) {
    if (mode == "off" || depth <= 0) return x;
    size_t n = x.size();
    Vec cut(n);
    if (mode == "lfo") {
        for (size_t i = 0; i < n; ++i)
            cut[i] = center * std::pow(2.0, depth * 1.6 * std::sin(TWO_PI * rate * double(i) / sr));
    } else {
        Vec e = env_follow(x, sr, 25.0);
        double p95 = percentile(e, 95.0) + 1e-9;
        for (size_t i = 0; i < n; ++i)
            cut[i] = center * std::pow(2.0, depth * 3.0 * (clip(e[i] / p95, 0.0, 1.5) - 0.3));
    }
    Stereo bp = tv_filter(x, cut, 0.35 + 0.6 * q, "bp", sr);
    Stereo o(n);
    for (size_t i = 0; i < n; ++i) {
        o.l[i] = x.l[i] * (1.0 - mix) + (bp.l[i] * 1.8 + x.l[i] * 0.2) * mix;
        o.r[i] = x.r[i] * (1.0 - mix) + (bp.r[i] * 1.8 + x.r[i] * 0.2) * mix;
    }
    return o;
}

Stereo gate(const Stereo& x, const std::string& pattern, double step_beats, double depth, double bpm,
            double smooth_ms, int sr, double t0) {
    if (depth <= 0) return x;
    Vec pat;
    for (char ch : pattern) pat.push_back(ch == '1' ? 1.0 : 0.0);
    if (pat.empty()) pat.push_back(1.0);
    double step_s = step_beats * 60.0 / std::max(1.0, bpm);
    Vec g(x.size());
    for (size_t i = 0; i < g.size(); ++i) {
        long idx = long(std::floor((double(i) / sr + t0) / step_s)) % long(pat.size());
        if (idx < 0) idx += long(pat.size());
        g[i] = pat[size_t(idx)];
    }
    g = smooth(g, std::max<size_t>(1, size_t(smooth_ms * sr / 1000.0)));
    Stereo o(x.size());
    for (size_t i = 0; i < g.size(); ++i) {
        double gg = 1.0 - depth + depth * g[i];
        o.l[i] = x.l[i] * gg;
        o.r[i] = x.r[i] * gg;
    }
    return o;
}

Stereo rotary(const Stereo& x, const std::string& speed, double mix, int sr) {
    if (speed == "off" || mix <= 0) return x;
    Vec mono = x.mid();
    Vec low = tv_filter(mono, 800.0, 0.0, "lp24", sr);
    Vec high(mono.size());
    for (size_t i = 0; i < mono.size(); ++i) high[i] = mono[i] - low[i];
    double hr = speed == "fast" ? 6.7 : 0.83, dr = speed == "fast" ? 5.8 : 0.67;
    size_t n = x.size();
    Stereo out(n);
    for (int c = 0; c < 2; ++c) {
        double ph = c == 0 ? 0.0 : PI / 2;
        Vec dh(n), dd(n), ah(n), ad(n);
        for (size_t i = 0; i < n; ++i) {
            double t = double(i) / sr;
            double th = TWO_PI * hr * t + ph, td = TWO_PI * dr * t + ph + 1.3;
            dh[i] = (1.0 + 0.45 * std::sin(th)) * sr / 1000.0;
            dd[i] = (1.0 + 0.25 * std::sin(td)) * sr / 1000.0;
            ah[i] = 1.0 - 0.35 * (0.5 + 0.5 * std::cos(th));
            ad[i] = 1.0 - 0.18 * (0.5 + 0.5 * std::cos(td));
        }
        Vec h = frac_read(high, dh), d = frac_read(low, dd);
        for (size_t i = 0; i < n; ++i) out.ch(c)[i] = h[i] * ah[i] * 1.1 + d[i] * ad[i];
    }
    Stereo o(n);
    for (size_t i = 0; i < n; ++i) {
        o.l[i] = x.l[i] * (1.0 - mix) + out.l[i] * mix;
        o.r[i] = x.r[i] * (1.0 - mix) + out.r[i] * mix;
    }
    return o;
}

std::vector<int> scale_set(int tonic, const std::string& scale) {
    auto it = SCALES.find(scale);
    const auto& iv = it != SCALES.end() ? it->second : SCALES.at("chromatic");
    std::vector<int> out;
    for (int s : iv) out.push_back(((tonic + s) % 12 + 12) % 12);
    std::sort(out.begin(), out.end());
    out.erase(std::unique(out.begin(), out.end()), out.end());
    return out;
}

// ------------------------------------------------------------------------------------------------ EQ curves
double eq_curve(double f, const std::vector<Band>& bands) {
    using C = std::complex<double>;
    double H = 1.0;
    for (const auto& b : bands) {
        double fc = std::max(1.0, b.fc);
        double w = std::max(f, 1e-6) / fc;
        if (b.kind == "peak") {
            if (std::abs(b.a) < 1e-6) continue;
            double q = std::max(0.1, b.q), A = std::pow(10.0, b.a / 40.0);
            C s(0.0, w);
            H *= std::abs((s * s + s * (A / q) + 1.0) / (s * s + s / (A * q) + 1.0));
        } else if (b.kind == "loshelf" || b.kind == "hishelf") {
            if (std::abs(b.a) < 1e-6) continue;
            double A = std::pow(10.0, b.a / 40.0), k = std::sqrt(A) / 0.707;
            C s(0.0, w);
            if (b.kind == "loshelf") H *= std::abs(A * (s * s + k * s + A) / (A * s * s + k * s + 1.0));
            else H *= std::abs(A * (A * s * s + k * s + 1.0) / (s * s + k * s + A));
        } else if (b.kind == "hp") {
            H /= std::sqrt(1.0 + std::pow(std::min(w, 1e6), -2.0 * int(b.a)));
        } else if (b.kind == "lp") {
            H /= std::sqrt(1.0 + std::pow(std::min(w, 1e6), 2.0 * int(b.a)));
        } else {
            throw std::invalid_argument("unknown eq section '" + b.kind + "'");
        }
    }
    return std::isfinite(H) ? H : 0.0;
}

Vec shape(const Vec& x, const Resp& resp, int sr, size_t nfft) {
    if (x.empty()) return x;
    if (x.size() <= STATIC_MAX) return static_filter(x, resp, sr);
    Vec fr = pmg::rfftfreq(nfft, 1.0 / sr), Hc(fr.size());
    for (size_t k = 0; k < fr.size(); ++k) Hc[k] = resp(fr[k]);
    return stft_apply(x, [Hc](size_t, const Vec&, Vec& H) { H = Hc; }, nfft, sr);
}

Stereo shape(const Stereo& x, const Resp& resp, int sr, size_t nfft) {
    if (x.empty()) return x;
    if (x.size() <= STATIC_MAX) return static_filter(x, resp, sr);
    Vec fr = pmg::rfftfreq(nfft, 1.0 / sr), Hc(fr.size());
    for (size_t k = 0; k < fr.size(); ++k) Hc[k] = resp(fr[k]);
    return stft_apply(x, [Hc](size_t, const Vec&, Vec& H) { H = Hc; }, nfft, sr);
}

Vec eq(const Vec& x, const std::vector<Band>& bands, int sr) {
    if (bands.empty()) return x;
    return shape(x, [&bands](double f) { return eq_curve(f, bands); }, sr);
}

Stereo eq(const Stereo& x, const std::vector<Band>& bands, int sr) {
    if (bands.empty()) return x;
    return shape(x, [&bands](double f) { return eq_curve(f, bands); }, sr);
}

// ------------------------------------------------------------------------------------------------ nonlinear
static const Vec& halfband31() {
    static const Vec h = [] {
        const int taps = 31;
        Vec bl = blackman(taps), hh(taps);
        double s = 0.0;
        for (int i = 0; i < taps; ++i) {
            double k = (double(i) - (taps - 1) / 2.0) / 2.0;
            double sinc = std::abs(k) < 1e-12 ? 1.0 : std::sin(PI * k) / (PI * k);
            hh[size_t(i)] = sinc * 0.5 * bl[size_t(i)];
            s += hh[size_t(i)];
        }
        for (auto& v : hh) v /= s;
        return hh;
    }();
    return h;
}

Vec up2(const Vec& x) {
    Vec h2 = halfband31();
    for (auto& v : h2) v *= 2.0;
    Vec y(2 * x.size(), 0.0);
    for (size_t i = 0; i < x.size(); ++i) y[2 * i] = x[i];
    return convolve_same(y, h2);
}

Vec down2(const Vec& x) {
    Vec y = convolve_same(x, halfband31());
    Vec o((y.size() + 1) / 2);
    for (size_t i = 0; i < o.size(); ++i) o[i] = y[2 * i];
    return o;
}

Vec shaper(const Vec& x, const Curve& fn, int os) {
    if (os <= 1 || x.empty()) {
        Vec y(x.size());
        for (size_t i = 0; i < x.size(); ++i) y[i] = fn(x[i]);
        return y;
    }
    int stages = os >= 4 ? 2 : 1;
    const size_t block = size_t(1) << 17, m = 48;
    size_t n = x.size();
    Vec out(n);
    for (size_t a = 0; a < n; a += block) {
        size_t b = std::min(n, a + block);
        size_t a0 = a >= m ? a - m : 0, b0 = std::min(n, b + m);
        Vec seg(x.begin() + long(a0), x.begin() + long(b0));
        for (int s = 0; s < stages; ++s) seg = up2(seg);
        for (auto& v : seg) v = fn(v);
        for (int s = 0; s < stages; ++s) seg = down2(seg);
        for (size_t i = a; i < b; ++i) out[i] = seg[i - a0];
    }
    return out;
}

Stereo shaper(const Stereo& x, const Curve& fn, int os) { return Stereo(shaper(x.l, fn, os), shaper(x.r, fn, os)); }

double tube(double x, double drive, double bias) {
    double k = 1.0 + std::max(0.0, drive) * 24.0, c = std::tanh(bias);
    return (std::tanh(k * x + bias) - c) / (k * (1.0 - c * c));
}

double tube_norm(double x, double drive, double bias) {
    double k = 1.0 + std::max(0.0, drive) * 24.0, c = std::tanh(bias);
    return (std::tanh(k * x + bias) - c) / (1.0 + std::abs(c));
}

double hardclip(double x, double drive) { return clip(x * (1.0 + std::max(0.0, drive) * 30.0), -1.0, 1.0); }
double fold(double x, double drive) { return std::sin(x * (1.0 + std::max(0.0, drive) * 6.0) * (PI / 2.0)); }

double fuzz(double x, double drive) {
    double k = 2.0 + std::max(0.0, drive) * 60.0;
    double s = x > 0 ? 1.0 : (x < 0 ? -1.0 : 0.0);
    return s * (1.0 - std::exp(-std::abs(x) * k));
}

Vec crush(const Vec& x, double bits, int hold) {
    Vec y = x;
    hold = std::max(1, hold);
    if (hold > 1)
        for (size_t i = 0; i < y.size(); ++i) y[i] = x[(i / size_t(hold)) * size_t(hold)];
    if (bits < 24) {
        double q = std::pow(2.0, std::max(2.0, bits) - 1.0);
        for (auto& v : y) v = std::nearbyint(v * q) / q;
    }
    return y;
}

Stereo crush(const Stereo& x, double bits, int hold) { return Stereo(crush(x.l, bits, hold), crush(x.r, bits, hold)); }

static Curve distortion_curve(const std::string& kind, double d) {
    if (kind == "soft") {
        double k = 1.0 + d * 9.0, tk = std::tanh(k);
        return [k, tk](double v) { return std::tanh(k * v) / tk; };
    }
    if (kind == "tube") return [d](double v) { return tube_norm(v, d, 0.12); };
    if (kind == "hard") return [d](double v) { return hardclip(v, d); };
    if (kind == "fold") return [d](double v) { return fold(v, d); };
    if (kind == "fuzz") return [d](double v) { return fuzz(v, d); };
    throw std::invalid_argument("unknown distortion '" + kind + "'");
}

Vec distort(const Vec& x, const std::string& kind, double drive, int os) {
    if (kind == "off" || drive <= 0.0) return x;
    return shaper(x, distortion_curve(kind, drive), os);
}

Stereo distort(const Stereo& x, const std::string& kind, double drive, int os) {
    if (kind == "off" || drive <= 0.0) return x;
    return shaper(x, distortion_curve(kind, drive), os);
}

// ------------------------------------------------------------------------------------------------ dynamics
Vec rms_env(const Vec& m, int sr, double win_ms) {
    Vec sq(m.size());
    for (size_t i = 0; i < m.size(); ++i) sq[i] = m[i] * m[i];
    sq = smooth(sq, std::max<size_t>(2, size_t(win_ms * sr / 1000.0)));
    for (auto& v : sq) v = std::sqrt(std::max(v, 0.0));
    return sq;
}

Vec rms_env(const Stereo& x, int sr, double win_ms) {
    Vec m(x.size());
    for (size_t i = 0; i < m.size(); ++i) m[i] = std::max(std::abs(x.l[i]), std::abs(x.r[i]));
    return rms_env(m, sr, win_ms);
}

static Vec compress_gain(const Vec& env, double thresh_db, double ratio, int sr, double release_ms, bool makeup,
                         double knee_db) {
    double k = std::max(0.1, knee_db);
    Vec g(env.size());
    for (size_t i = 0; i < env.size(); ++i) {
        double over = db(env[i]) - thresh_db;
        double red = over <= -k / 2 ? 0.0 : (over >= k / 2 ? over : (over + k / 2) * (over + k / 2) / (2 * k));
        g[i] = -red * (1.0 - 1.0 / ratio);
    }
    g = smooth(g, std::max<size_t>(2, size_t(release_ms * sr / 1000.0 / 3.0)));
    for (auto& v : g) {
        if (makeup) v -= thresh_db * (1.0 - 1.0 / ratio) * 0.5;
        v = from_db(v);
    }
    return g;
}

Vec compress(const Vec& x, double thresh_db, double ratio, int sr, double win_ms, double release_ms, bool makeup,
             double knee_db) {
    if (ratio <= 1.0) return x;
    Vec g = compress_gain(rms_env(x, sr, win_ms), thresh_db, ratio, sr, release_ms, makeup, knee_db);
    Vec y(x.size());
    for (size_t i = 0; i < x.size(); ++i) y[i] = x[i] * g[i];
    return y;
}

Stereo compress(const Stereo& x, double thresh_db, double ratio, int sr, double win_ms, double release_ms,
                bool makeup, double knee_db) {
    if (ratio <= 1.0) return x;
    Vec g = compress_gain(rms_env(x, sr, win_ms), thresh_db, ratio, sr, release_ms, makeup, knee_db);
    Stereo y(x.size());
    for (size_t i = 0; i < x.size(); ++i) { y.l[i] = x.l[i] * g[i]; y.r[i] = x.r[i] * g[i]; }
    return y;
}

static Vec gate_gain(const Vec& env, double thresh_db, int sr, double range_db) {
    Vec g(env.size());
    for (size_t i = 0; i < env.size(); ++i) {
        double u = clip((db(env[i]) - thresh_db) / 6.0 + 0.5, 0.0, 1.0);
        g[i] = from_db(-range_db * (1.0 - u * u * (3.0 - 2.0 * u)));
    }
    return smooth(g, std::max<size_t>(2, size_t(0.015 * sr)));
}

Stereo gate_noise(const Stereo& x, double thresh_db, int sr, double win_ms, double range_db) {
    Vec g = gate_gain(rms_env(x, sr, win_ms), thresh_db, sr, range_db);
    Stereo y(x.size());
    for (size_t i = 0; i < x.size(); ++i) { y.l[i] = x.l[i] * g[i]; y.r[i] = x.r[i] * g[i]; }
    return y;
}

Vec gate_noise(const Vec& x, double thresh_db, int sr, double win_ms, double range_db) {
    Vec g = gate_gain(rms_env(x, sr, win_ms), thresh_db, sr, range_db);
    Vec y(x.size());
    for (size_t i = 0; i < x.size(); ++i) y[i] = x[i] * g[i];
    return y;
}

Vec limit(const Vec& x, double ceiling) {
    double pk = 0.0;
    for (double v : x) pk = std::max(pk, std::abs(v));
    if (pk <= 0.7 * ceiling) return x;
    Vec y(x.size());
    for (size_t i = 0; i < x.size(); ++i) y[i] = ceiling * std::tanh(x[i] / ceiling);
    return y;
}

Stereo limit(const Stereo& x, double ceiling) {
    if (x.peak() <= 0.7 * ceiling) return x;
    Stereo y(x.size());
    for (size_t i = 0; i < x.size(); ++i) {
        y.l[i] = ceiling * std::tanh(x.l[i] / ceiling);
        y.r[i] = ceiling * std::tanh(x.r[i] / ceiling);
    }
    return y;
}

// ------------------------------------------------------------------------------------------------ resampling
Vec read_cubic(const Vec& x, const Vec& pos) {
    size_t m = x.size();
    Vec y(pos.size(), 0.0);
    if (m == 0) return y;
    auto at = [&](long i) { return x[size_t(std::max(0L, std::min(long(m) - 1, i)))]; };
    for (size_t k = 0; k < pos.size(); ++k) {
        double p = clip(pos[k], 0.0, double(m) - 1.0);
        long i = long(std::floor(p));
        double fr = p - double(i);
        double a = at(i - 1), b = at(i), c = at(i + 1), d = at(i + 2);
        y[k] = b + 0.5 * fr * (c - a + fr * (2.0 * a - 5.0 * b + 4.0 * c - d + fr * (3.0 * (b - c) + d - a)));
    }
    return y;
}

Stereo read_cubic(const Stereo& x, const Vec& pos) { return Stereo(read_cubic(x.l, pos), read_cubic(x.r, pos)); }

Vec resample(const Vec& x0, double ratio) {
    if (std::abs(ratio - 1.0) < 1e-9 || x0.size() < 4) return x0;
    Vec x = x0;
    if (ratio > 1.02) {
        double fc = 0.45 * SR / ratio;
        std::vector<Band> b{{"lp", fc, 6}};
        x = shape(x, [&b](double f) { return eq_curve(f, b); }, SR);
    }
    size_t n = std::max<size_t>(1, size_t(double(x.size()) / ratio));
    Vec pos(n);
    for (size_t i = 0; i < n; ++i) pos[i] = double(i) * ratio;
    return read_cubic(x, pos);
}

Stereo resample(const Stereo& x, double ratio) { return Stereo(resample(x.l, ratio), resample(x.r, ratio)); }

Stereo time_stretch(const Stereo& x, double rate, int sr, double win_s) {
    size_t n = x.size();
    if (std::abs(rate - 1.0) < 1e-6 || n < size_t(win_s * sr) * 2) return x;
    size_t W = size_t(win_s * sr) / 2 * 2, hs = W / 2, tol = W / 4;
    size_t n_out = size_t(double(n) / rate);
    size_t frames = std::max<long>(1, (long(n_out) - long(W)) / long(hs) + 1);
    Vec win(W);
    for (size_t k = 0; k < W; ++k) win[k] = 0.5 - 0.5 * std::cos(TWO_PI * double(k) / double(W));
    Stereo out(frames * hs + W);
    const size_t dec = 4;
    Vec mono = x.mid(), md;
    for (size_t i = 0; i < mono.size(); i += dec) md.push_back(mono[i]);
    long pos = 0;
    long lim = long(n) - long(W) - 1;
    for (size_t k = 0; k < frames; ++k) {
        long ideal = long(double(k * hs) * rate), rd;
        if (k == 0) {
            rd = 0;
        } else {
            long nat = pos + long(hs);
            long lo = std::max(0L, ideal - long(tol)), hi = std::min(lim, ideal + long(tol));
            if (hi <= lo || nat + long(hs) >= long(n)) {
                rd = std::max(0L, std::min(ideal, std::max(0L, lim)));
            } else {
                size_t t0 = size_t(nat) / dec, t1 = size_t(nat + long(hs)) / dec;
                size_t r0 = size_t(lo) / dec, r1 = std::min(md.size(), size_t(hi + long(hs)) / dec + 1);
                t1 = std::min(t1, md.size());
                size_t lt = t1 > t0 ? t1 - t0 : 0, lr = r1 > r0 ? r1 - r0 : 0;
                if (lr > lt && lt > 8) {
                    double best = -1e300;
                    size_t bi = 0;
                    for (size_t s = 0; s + lt <= lr; ++s) {
                        double c = 0.0;
                        for (size_t j = 0; j < lt; ++j) c += md[r0 + s + j] * md[t0 + j];
                        if (c > best) { best = c; bi = s; }
                    }
                    rd = lo + long(bi * dec);
                } else {
                    rd = ideal;
                }
                rd = std::max(0L, std::min(rd, lim));
            }
        }
        for (size_t j = 0; j < W; ++j) {
            size_t src = size_t(rd) + j;
            double wl = src < n ? x.l[src] : 0.0, wr = src < n ? x.r[src] : 0.0;
            out.l[k * hs + j] += wl * win[j];
            out.r[k * hs + j] += wr * win[j];
        }
        pos = rd;
    }
    out.resize(n_out);
    return out;
}

Vec time_stretch(const Vec& x, double rate, int sr, double win_s) {
    return time_stretch(Stereo::mono(x), rate, sr, win_s).l;
}

Stereo pitch_shift_keep(const Stereo& x, double semis, int sr) {
    if (std::abs(semis) < 1e-3) return x;
    double r = std::pow(2.0, semis / 12.0);
    Stereo y = resample(time_stretch(x, 1.0 / r, sr), r);
    y.resize(x.size());
    return y;
}

Vec pitch_shift_keep(const Vec& x, double semis, int sr) { return pitch_shift_keep(Stereo::mono(x), semis, sr).l; }

// ------------------------------------------------------------------------------------------------ modulation
Stereo flanger(const Stereo& x, double rate, double depth_ms, double base_ms, double feedback, double mix, int sr,
               double t0) {
    if (mix <= 0) return x;
    size_t n = x.size();
    double fb = clip(feedback, 0.0, 0.9);
    Stereo out(n);
    for (int c = 0; c < 2; ++c) {
        Vec d(n);
        for (size_t i = 0; i < n; ++i) {
            double t = double(i) / sr + t0;
            d[i] = (base_ms + depth_ms * 0.5 * (1.0 + std::sin(TWO_PI * rate * t + c * 0.6))) * sr / 1000.0;
        }
        Vec wet(n, 0.0);
        double g = 1.0;
        int kmax = fb > 0.05 ? 5 : 2;
        for (int k = 1; k < kmax; ++k) {
            Vec dk(d);
            for (auto& v : dk) v *= k;
            Vec rd = frac_read(x.ch(c), dk);
            for (size_t i = 0; i < n; ++i) wet[i] += rd[i] * g;
            g *= fb;
        }
        for (size_t i = 0; i < n; ++i) out.ch(c)[i] = x.ch(c)[i] * (1.0 - 0.5 * mix) + wet[i] * mix * 0.8;
    }
    return out;
}

Stereo phaser(const Stereo& x, double rate, double depth, double center, int stages, double feedback, double mix,
              int sr, double t0) {
    if (mix <= 0 || depth <= 0) return x;
    int k = std::max(1, stages / 2);
    auto hfun = [=](size_t centre, const Vec& freqs, Vec& H) {
        double t = double(centre) / sr + t0;
        double fc = center * std::pow(2.0, depth * 1.5 * std::sin(TWO_PI * rate * t));
        for (size_t b = 0; b < freqs.size(); ++b) {
            double h = 1.0;
            for (int j = 0; j < k; ++j) {
                double fj = fc * std::pow(2.2, j);
                double r = (freqs[b] - fj) / (0.22 * fj);
                h *= 1.0 - (1.0 - 0.08) / (1.0 + r * r);
            }
            double q = (freqs[b] - fc * 1.5) / (0.3 * fc);
            H[b] = h * (1.0 + feedback * 1.5 / (1.0 + q * q));
        }
    };
    Stereo wet = stft_apply(x, hfun, 1024, sr);
    Stereo o(x.size());
    for (size_t i = 0; i < x.size(); ++i) {
        o.l[i] = x.l[i] * (1.0 - mix) + wet.l[i] * mix;
        o.r[i] = x.r[i] * (1.0 - mix) + wet.r[i] * mix;
    }
    return o;
}

// ------------------------------------------------------------------------------------------------ noise
Vec pink(size_t n, Rng& rng) {
    if (n == 0) return Vec();
    size_t L = next_pow2(std::max<size_t>(16, n));
    auto X = pmg::rfft(rng.normal_vec(L), L);
    for (size_t k = 0; k < X.size(); ++k) X[k] /= std::sqrt(k == 0 ? 1.0 : double(k));
    Vec y = pmg::irfft(X, L);
    y.resize(n);
    double pk = 0.0;
    for (double v : y) pk = std::max(pk, std::abs(v));
    for (auto& v : y) v /= pk + 1e-12;
    return y;
}

Stereo vinyl(size_t n, double amount, Rng& rng, int sr) {
    Stereo out(n);
    if (amount <= 0 || n == 0) return out;
    Vec kern(24);
    for (int k = 0; k < 24; ++k) kern[size_t(k)] = std::exp(-k / 3.0) * std::cos(k * 1.1);
    for (int c = 0; c < 2; ++c) {
        Vec hiss = rng.normal_vec(n);
        Vec ticks(n, 0.0);
        size_t k = std::max<size_t>(1, size_t(double(n) / sr * (3 + 22 * amount)));
        std::vector<int64_t> at(k);
        for (auto& a : at) a = rng.integers(0, int64_t(n));
        Vec u1 = rng.uniform_vec(k, -1.0, 1.0), u2 = rng.uniform_vec(k, 0.2, 1.0);
        for (size_t j = 0; j < k; ++j) ticks[size_t(at[j])] = u1[j] * std::pow(u2[j], 3) * 0.5;
        ticks = convolve_same(ticks, kern);
        for (size_t i = 0; i < n; ++i) out.ch(c)[i] = hiss[i] * 0.012 + ticks[i];
    }
    Vec rum = static_filter(rng.normal_vec(std::min(n, size_t(1) << 18)), 45.0, 0.2, "lp12", sr);
    for (size_t i = 0; i < n; ++i) {
        double v = rum[i % rum.size()] * 0.25;
        out.l[i] += v;
        out.r[i] += v;
    }
    std::vector<Band> b{{"hp", 25.0, 2}, {"lp", 9000.0, 2}};
    out = eq(out, b, sr);
    out *= amount;
    return out;
}

Stereo wow(const Stereo& x, double depth, double rate, double flutter, int sr) {
    if (depth <= 0 && flutter <= 0) return x;
    size_t n = x.size();
    Vec d(n);
    for (size_t i = 0; i < n; ++i) {
        double t = double(i) / sr;
        d[i] = (depth * 2.2 * (1.0 + std::sin(TWO_PI * rate * t)) + flutter * 0.25 * (1.0 + std::sin(TWO_PI * 7.3 * t))) *
               sr / 1000.0;
    }
    return Stereo(frac_read(x.l, d), frac_read(x.r, d));
}

}  // namespace pmg::dsp
