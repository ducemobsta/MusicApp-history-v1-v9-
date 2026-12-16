#pragma once
// Small array helpers the plugin sources share (the numpy idioms the Python originals lean on).
#include "pmg/plugins/plugin.h"

#include <algorithm>
#include <cmath>
#include <memory>
#include <string>

namespace pmg::dsp::kit {

// an embedded data file (src/plugins/data/*.inc: raw-literal chunks ending in nullptr) as one string
inline std::string join_chunks(const char* const* c) {
    std::string s;
    for (; *c; ++c) s += *c;
    return s;
}


inline Vec zeros(size_t n) { return Vec(n, 0.0); }
inline Vec tvec(size_t n, int sr) { return arange_t(n, sr); }

inline Vec scaled(Vec x, double g) {
    for (auto& v : x) v *= g;
    return x;
}
inline Stereo scaled(Stereo x, double g) {
    x *= g;
    return x;
}
// y += a * x over the shorter length
inline void axpy(Vec& y, const Vec& x, double a = 1.0) {
    const size_t n = std::min(y.size(), x.size());
    for (size_t i = 0; i < n; ++i) y[i] += a * x[i];
}
inline void axpy(Stereo& y, const Stereo& x, double a = 1.0) {
    axpy(y.l, x.l, a);
    axpy(y.r, x.r, a);
}
// x *= env per sample (env shorter than x: the rest is zeroed)
inline void mul(Vec& x, const Vec& env) {
    for (size_t i = 0; i < x.size(); ++i) x[i] *= i < env.size() ? env[i] : 0.0;
}
inline void mul(Stereo& x, const Vec& env) {
    mul(x.l, env);
    mul(x.r, env);
}
inline Vec times(Vec x, const Vec& env) {
    mul(x, env);
    return x;
}
inline Stereo times(Stereo x, const Vec& env) {
    mul(x, env);
    return x;
}
inline Vec add(Vec a, const Vec& b) {
    axpy(a, b);
    return a;
}
inline Stereo add(Stereo a, const Stereo& b) {
    axpy(a, b);
    return a;
}
template <class F>
inline Vec map(const Vec& x, F f) {
    Vec y(x.size());
    for (size_t i = 0; i < x.size(); ++i) y[i] = f(x[i]);
    return y;
}
template <class F>
inline Vec gen(size_t n, F f) {   // f(i)
    Vec y(n);
    for (size_t i = 0; i < n; ++i) y[i] = f(i);
    return y;
}
inline Vec fit(Vec x, size_t n) {
    x.resize(n, 0.0);
    return x;
}
inline Stereo fit(Stereo x, size_t n) {
    x.resize(n);
    return x;
}
inline double maxabs(const Vec& x) {
    double m = 0.0;
    for (double v : x) m = std::max(m, std::fabs(v));
    return m;
}
inline Vec cumsum(const Vec& x) {
    Vec y(x.size());
    double s = 0.0;
    for (size_t i = 0; i < x.size(); ++i) y[i] = (s += x[i]);
    return y;
}
// Ramps a value onto a sample grid: np.interp over [0, 1] points (x in seconds)
inline Vec ramp(size_t n, double a, double b) { return linspace(a, b, n); }
inline double clamp01(double v) { return clip(v, 0.0, 1.0); }
inline size_t ns(double seconds, int sr) { return size_t(std::max(0.0, seconds) * sr); }

}  // namespace pmg::dsp::kit

// Plugin definitions: each source file defines `std::unique_ptr<Plugin> make_<name>()`.
#define PMG_PLUGIN_FACTORY(cls, fn) \
    std::unique_ptr<::pmg::dsp::Plugin> fn() { return std::make_unique<cls>(); }
