// fx core + LFO (ports of studio/music/fx/core.py and lfo.py).
#include <algorithm>
#include <cmath>
#include <limits>

#include "pmg/fft.h"
#include "pmg/fx/fx.h"

namespace pmg::fx {

using dsp::PI;

// ------------------------------------------------------------------------------------------------ Kw
double KwVal::num() const {
    if (const double* d = std::get_if<double>(&v_)) return *d;
    if (const bool* b = std::get_if<bool>(&v_)) return *b ? 1.0 : 0.0;
    return std::numeric_limits<double>::quiet_NaN();
}

bool KwVal::flag() const {
    if (const bool* b = std::get_if<bool>(&v_)) return *b;
    if (const double* d = std::get_if<double>(&v_)) return *d != 0.0;
    return !std::get<std::string>(v_).empty();
}

const std::string& KwVal::str() const {
    static const std::string empty;
    const std::string* s = std::get_if<std::string>(&v_);
    return s ? *s : empty;
}

JsonValue KwVal::json() const {
    if (is_num()) return JsonValue(num());
    if (is_bool()) return JsonValue(flag());
    return JsonValue(str());
}

double Kw::num(const std::string& k, double def) const {
    auto it = m_.find(k);
    return it == m_.end() ? def : it->second.num();
}

std::optional<double> Kw::opt(const std::string& k) const {
    auto it = m_.find(k);
    if (it == m_.end()) return std::nullopt;
    return it->second.num();
}

double Kw::truthy(const std::string& k) const {
    auto it = m_.find(k);
    if (it == m_.end()) return 0.0;
    const double v = it->second.num();
    return std::isnan(v) ? 0.0 : v;
}

bool Kw::flag(const std::string& k, bool def) const {
    auto it = m_.find(k);
    return it == m_.end() ? def : it->second.flag();
}

std::string Kw::str(const std::string& k, const std::string& def) const {
    auto it = m_.find(k);
    return it == m_.end() || !it->second.is_str() ? def : it->second.str();
}

JsonValue Kw::json() const {
    JsonValue::Object o;
    for (const auto& [k, v] : m_) o[k] = v.json();
    return JsonValue(std::move(o));
}

// ------------------------------------------------------------------------------------------------ core
double db(double v) { return std::pow(10.0, v / 20.0); }

double rms(const Vec& x) {
    if (x.empty()) return 0.0;
    double s = 0.0;
    for (double v : x) s += v * v;
    return std::sqrt(s / double(x.size()));
}

double rms(const Stereo& x) {
    if (x.empty()) return 0.0;
    double s = 0.0;
    for (int c = 0; c < 2; ++c)
        for (double v : x.ch(c)) s += v * v;
    return std::sqrt(s / double(2 * x.size()));
}

double clampf(double v, double lo, double hi, double def) {
    if (!std::isfinite(v)) return def;
    return std::max(lo, std::min(hi, v));
}

Stereo stereo(const Vec& mono) { return Stereo::mono(mono); }

Vec spectral(const Vec& x, int rate, const Response& response, size_t block) {
    const size_t n = x.size();
    if (n == 0) return x;
    const size_t hop = block / 2;
    const Vec f = rfftfreq(block, 1.0 / rate);
    Vec H(f.size());
    for (size_t k = 0; k < f.size(); ++k) H[k] = response(f[k]);
    Vec win(block);   // np.hanning(block + 1)[:-1]
    for (size_t i = 0; i < block; ++i) win[i] = 0.5 - 0.5 * std::cos(2.0 * PI * double(i) / double(block));
    const size_t total = hop + n + block;   // pad + x + tail
    Vec out(total, 0.0), seg(block);
    auto at = [&](size_t i) { return i >= hop && i < hop + n ? x[i - hop] : 0.0; };
    for (size_t s = 0; s + block <= total; s += hop) {
        bool any = false;
        for (size_t i = 0; i < block; ++i) {
            seg[i] = at(s + i);
            any = any || seg[i] != 0.0;
        }
        if (!any) continue;
        for (size_t i = 0; i < block; ++i) seg[i] *= win[i];
        auto X = rfft(seg, block);
        for (size_t k = 0; k < X.size(); ++k) X[k] *= H[k];
        const Vec y = irfft(X, block);
        for (size_t i = 0; i < block; ++i) out[s + i] += y[i];
    }
    return Vec(out.begin() + long(hop), out.begin() + long(hop + n));
}

Stereo spectral(const Stereo& x, int rate, const Response& response, size_t block) {
    return Stereo(spectral(x.l, rate, response, block), spectral(x.r, rate, response, block));
}

namespace {
Response lp_response(double hz, int order) {
    const double c = std::max(20.0, hz);
    return [c, order](double f) { return 1.0 / std::sqrt(1.0 + std::pow(f / c, 2 * order)); };
}
Response hp_response(double hz, int order) {
    const double c = std::max(1.0, hz);
    return [c, order](double f) { return 1.0 / std::sqrt(1.0 + std::pow(c / std::max(f, 1e-3), 2 * order)); };
}
}  // namespace

Vec lowpass(const Vec& x, int rate, double hz, int order) { return spectral(x, rate, lp_response(hz, order)); }
Stereo lowpass(const Stereo& x, int rate, double hz, int order) { return spectral(x, rate, lp_response(hz, order)); }
Vec highpass(const Vec& x, int rate, double hz, int order) { return spectral(x, rate, hp_response(hz, order)); }
Stereo highpass(const Stereo& x, int rate, double hz, int order) { return spectral(x, rate, hp_response(hz, order)); }

namespace {
// Overlap-add with one or two responses sharing each input block's transform.
void ola(const Vec& x, const std::vector<const Vec*>& irs, std::vector<Vec*>& outs) {
    const size_t n = x.size();
    size_t m = 0;
    for (const Vec* ir : irs) m = std::max(m, ir->size());
    if (n == 0 || m == 0) return;
    const size_t size = next_pow2(std::max<size_t>(2 * m, 32768));
    const size_t B = size - m + 1;
    std::vector<std::vector<Complex>> H;
    for (const Vec* ir : irs) H.push_back(rfft(*ir, size));
    Vec blk(size);
    for (size_t s = 0; s < n; s += B) {
        const size_t len = std::min(B, n - s);
        bool any = false;
        for (size_t i = 0; i < len; ++i) any = any || std::abs(x[s + i]) > 1e-8;
        if (!any) continue;
        std::fill(blk.begin(), blk.end(), 0.0);
        std::copy(x.begin() + long(s), x.begin() + long(s + len), blk.begin());
        const auto X = rfft(blk, size);
        const size_t e = std::min(n, s + size);
        for (size_t c = 0; c < irs.size(); ++c) {
            auto Y = X;
            for (size_t k = 0; k < Y.size(); ++k) Y[k] *= H[c][k];
            const Vec y = irfft(Y, size);
            Vec& o = *outs[c];
            for (size_t i = s; i < e; ++i) o[i] += y[i - s];
        }
    }
}
}  // namespace

Vec convolve(const Vec& x, const Vec& ir) {
    Vec out(x.size(), 0.0);
    std::vector<Vec*> outs{&out};
    ola(x, {&ir}, outs);
    return out;
}

Stereo convolve2(const Vec& x, const Vec& ir_l, const Vec& ir_r) {
    Stereo out(x.size());
    std::vector<Vec*> outs{&out.l, &out.r};
    ola(x, {&ir_l, &ir_r}, outs);
    return out;
}

Vec read_at(const Vec& x, const Vec& pos) {
    const size_t n = x.size();
    Vec out(pos.size(), 0.0);
    if (n == 0) return out;
    if (n < 4) {   // np.interp with silence outside
        for (size_t j = 0; j < pos.size(); ++j) {
            const double p = pos[j];
            if (p < 0.0 || p > double(n - 1)) continue;
            const size_t i = std::min(n - 1, size_t(p));
            const double t = p - double(i);
            out[j] = i + 1 < n ? x[i] + (x[i + 1] - x[i]) * t : x[i];
        }
        return out;
    }
    const int64_t last = int64_t(n) - 1;
    auto at = [&](int64_t i) { return x[size_t(std::clamp<int64_t>(i, 0, last))]; };
    for (size_t j = 0; j < pos.size(); ++j) {
        const double p = pos[j];
        if (!std::isfinite(p)) continue;
        const double fl = std::floor(p);
        if (fl < 0.0 || fl > double(last)) continue;
        const int64_t i = int64_t(fl);
        const double t = p - fl;
        const double y0 = at(i - 1), y1 = at(i), y2 = at(i + 1), y3 = at(i + 2);
        const double c1 = 0.5 * (y2 - y0);
        const double c2 = y0 - 2.5 * y1 + 2.0 * y2 - 0.5 * y3;
        const double c3 = 0.5 * (y3 - y0) + 1.5 * (y1 - y2);
        out[j] = ((c3 * t + c2) * t + c1) * t + y1;
    }
    return out;
}

Stereo match_level(Stereo y, const Stereo& x, double limit_db) {
    const double a = fx::rms(x), b = fx::rms(y);
    if (a <= 1e-9 || b <= 1e-9) return y;
    const double g = std::max(db(-limit_db), std::min(db(limit_db), a / b));
    y *= g;
    return y;
}

// ------------------------------------------------------------------------------------------------ LFO
const std::vector<std::string> SHAPES = {"sine", "triangle", "saw", "ramp", "square", "sh", "drift"};

Vec lfo(size_t n, int rate, std::optional<double> hz_in, std::optional<double> beats, double bpm,
        const std::string& shape, double phase, int64_t seed, int64_t start) {
    double hz = hz_in.value_or(std::numeric_limits<double>::quiet_NaN());
    if (beats && *beats != 0.0 && !std::isnan(*beats))
        hz = clampf(bpm, 20.0, 400.0, 120.0) / 60.0 / clampf(*beats, 1.0 / 64, 256.0, 1.0);
    hz = clampf(hz, 0.005, 40.0, 1.0);
    if (!std::isfinite(phase)) phase = 0.0;
    Vec out(n);
    auto cyc_pos = [&](size_t i) { return double(start + int64_t(i)) * hz / rate + phase; };
    auto ph_of = [&](size_t i) {
        const double v = cyc_pos(i);
        return v - std::floor(v);   // Python % 1.0: always in [0, 1)
    };
    if (shape == "sh" || shape == "drift") {
        if (n == 0) return out;
        std::vector<int64_t> cyc(n);
        for (size_t i = 0; i < n; ++i) cyc[i] = int64_t(std::floor(cyc_pos(i)));
        const int64_t top = std::max<int64_t>(3, cyc.back() + 3);
        if (top > (int64_t(1) << 26)) throw FxError("lfo: too many cycles");
        dsp::Rng rng = dsp::Rng::of({uint64_t(seed & 0x7FFFFFFF), 7});
        const Vec vals = rng.uniform_vec(size_t(top), -1.0, 1.0);
        auto val = [&](int64_t k) {   // numpy indexing: a negative index counts from the end
            if (k < 0) k += top;
            return vals[size_t(std::clamp<int64_t>(k, 0, top - 1))];
        };
        for (size_t i = 0; i < n; ++i) {
            const double a = val(cyc[i]);
            if (shape == "sh") {
                out[i] = a;
                continue;
            }
            const double b = val(cyc[i] + 1);
            const double w = 0.5 - 0.5 * std::cos(PI * ph_of(i));
            out[i] = a + (b - a) * w;
        }
        return out;
    }
    for (size_t i = 0; i < n; ++i) {
        const double ph = ph_of(i);
        if (shape == "triangle")
            out[i] = (4.0 * std::abs(ph - 0.5) - 1.0) * -1.0;
        else if (shape == "saw")
            out[i] = 2.0 * ph - 1.0;
        else if (shape == "ramp")
            out[i] = 1.0 - 2.0 * ph;
        else if (shape == "square")
            out[i] = ph < 0.5 ? 1.0 : -1.0;
        else
            out[i] = std::sin(2.0 * PI * ph);
    }
    return out;
}

}  // namespace pmg::fx
