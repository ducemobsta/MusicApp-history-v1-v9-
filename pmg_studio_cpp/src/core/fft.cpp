#include "pmg/fft.h"
#include <cmath>
#include <map>
#include <memory>
#include <mutex>
#include <stdexcept>

namespace pmg {

static constexpr double PI = 3.14159265358979323846;

size_t next_pow2(size_t v) {
    if (v <= 1) return 1;
    v--;
    v |= v >> 1; v |= v >> 2; v |= v >> 4;
    v |= v >> 8; v |= v >> 16; v |= v >> 32;
    return v + 1;
}

namespace {

// Exact twiddles and bit-reversal per size, built once: long buffers (1M points) keep full precision.
struct Plan {
    size_t n;
    std::vector<uint32_t> rev;
    std::vector<Complex> tw;      // e^{-2 pi i k / n}, k < n/2
};

const Plan& plan_for(size_t n) {
    static std::mutex mu;
    static std::map<size_t, std::unique_ptr<Plan>> cache;
    std::lock_guard<std::mutex> lock(mu);
    auto it = cache.find(n);
    if (it != cache.end()) return *it->second;
    auto p = std::make_unique<Plan>();
    p->n = n;
    p->rev.resize(n);
    int bits = 0;
    while ((size_t(1) << bits) < n) ++bits;
    for (size_t i = 0; i < n; ++i) {
        size_t r = 0;
        for (int b = 0; b < bits; ++b) if (i & (size_t(1) << b)) r |= size_t(1) << (bits - 1 - b);
        p->rev[i] = static_cast<uint32_t>(r);
    }
    p->tw.resize(n / 2);
    for (size_t k = 0; k < n / 2; ++k) {
        double a = -2.0 * PI * double(k) / double(n);
        p->tw[k] = Complex(std::cos(a), std::sin(a));
    }
    const Plan& ref = *p;
    cache.emplace(n, std::move(p));
    return ref;
}

void transform(std::vector<Complex>& x, bool inverse) {
    size_t n = x.size();
    if (n <= 1) return;
    if (n & (n - 1)) throw std::invalid_argument("fft: size must be a power of 2");
    const Plan& p = plan_for(n);
    for (size_t i = 0; i < n; ++i) if (i < p.rev[i]) std::swap(x[i], x[p.rev[i]]);
    for (size_t len = 2; len <= n; len <<= 1) {
        size_t half = len / 2, step = n / len;
        for (size_t i = 0; i < n; i += len) {
            for (size_t j = 0; j < half; ++j) {
                Complex w = p.tw[j * step];
                if (inverse) w = std::conj(w);
                Complex u = x[i + j], t = w * x[i + j + half];
                x[i + j] = u + t;
                x[i + j + half] = u - t;
            }
        }
    }
    if (inverse) {
        double inv = 1.0 / double(n);
        for (auto& v : x) v *= inv;
    }
}

}  // namespace

void fft(std::vector<Complex>& x) { transform(x, false); }
void ifft(std::vector<Complex>& x) { transform(x, true); }

// Real input of length n (a power of two, zero-padded up to one): packed into n/2 complex points, one half-size
// transform, then split into the n/2+1 bins.
std::vector<Complex> rfft(const double* data, size_t n) {
    if (n == 0) return {};
    size_t N = next_pow2(n);
    if (N < 4) {
        std::vector<Complex> x(N);
        for (size_t i = 0; i < n; ++i) x[i] = data[i];
        fft(x);
        x.resize(N / 2 + 1);
        return x;
    }
    size_t M = N / 2;
    std::vector<Complex> z(M);
    for (size_t k = 0; k < M; ++k) {
        double re = 2 * k < n ? data[2 * k] : 0.0;
        double im = 2 * k + 1 < n ? data[2 * k + 1] : 0.0;
        z[k] = Complex(re, im);
    }
    fft(z);
    const Plan& p = plan_for(N);
    std::vector<Complex> X(M + 1);
    for (size_t k = 0; k <= M; ++k) {
        Complex a = z[k % M], b = std::conj(z[(M - k) % M]);
        Complex fe = 0.5 * (a + b);
        Complex fo = Complex(0, -0.5) * (a - b);
        Complex w = k < M ? p.tw[k] : Complex(-1.0, 0.0);
        X[k] = fe + w * fo;
    }
    return X;
}

std::vector<Complex> rfft(const float* data, size_t n) {
    std::vector<double> d(data, data + n);
    return rfft(d.data(), n);
}

std::vector<Complex> rfft(const std::vector<double>& data, size_t n) {
    size_t sz = n > 0 ? n : data.size();
    if (data.size() >= sz) return rfft(data.data(), sz);
    std::vector<double> padded(sz, 0.0);
    std::copy(data.begin(), data.end(), padded.begin());
    return rfft(padded.data(), sz);
}

std::vector<double> irfft(const std::vector<Complex>& spec, size_t n) {
    if (spec.empty() || n == 0) return std::vector<double>(n, 0.0);
    size_t N = next_pow2(n);
    size_t M = N / 2;
    auto bin = [&](size_t k) { return k < spec.size() ? spec[k] : Complex(0, 0); };
    std::vector<double> out(n);
    if (N < 4) {
        std::vector<Complex> x(N);
        for (size_t k = 0; k <= M && k < N; ++k) x[k] = bin(k);
        for (size_t k = 1; k < M; ++k) x[N - k] = std::conj(x[k]);
        ifft(x);
        for (size_t i = 0; i < n; ++i) out[i] = x[i].real();
        return out;
    }
    const Plan& p = plan_for(N);
    std::vector<Complex> z(M);
    for (size_t k = 0; k < M; ++k) {
        Complex a = bin(k), b = std::conj(bin(M - k));
        // numpy ignores the imaginary part of the DC and Nyquist bins
        if (k == 0) { a = Complex(a.real(), 0); b = Complex(bin(M).real(), 0); }
        Complex fe = 0.5 * (a + b);
        Complex fo = 0.5 * (a - b) * std::conj(p.tw[k]);
        z[k] = fe + Complex(0, 1) * fo;
    }
    ifft(z);
    for (size_t k = 0; k < M; ++k) {
        if (2 * k < n) out[2 * k] = z[k].real();
        if (2 * k + 1 < n) out[2 * k + 1] = z[k].imag();
    }
    return out;
}

std::vector<double> rfftfreq(size_t n, double sample_spacing) {
    if (n == 0) return {};
    std::vector<double> f(n / 2 + 1);
    double factor = 1.0 / (double(n) * sample_spacing);
    for (size_t i = 0; i < f.size(); ++i) f[i] = double(i) * factor;
    return f;
}


// Bluestein: an n-point DFT as a convolution with a chirp, done with power-of-two FFTs of size >= 2n-1.
std::vector<Complex> dft(std::vector<Complex> x, bool inverse) {
    const size_t n = x.size();
    if (n <= 1) return x;
    if ((n & (n - 1)) == 0) {
        transform(x, inverse);
        return x;
    }
    const double sgn = inverse ? 1.0 : -1.0;
    std::vector<Complex> w(n);
    for (size_t k = 0; k < n; ++k) {
        const unsigned long long kk = (unsigned long long)k * k % (2ULL * n);   // exact angle, no k*k overflow
        const double a = sgn * PI * double(kk) / double(n);
        w[k] = Complex(std::cos(a), std::sin(a));
    }
    const size_t m = next_pow2(2 * n - 1);
    std::vector<Complex> a(m), b(m);
    for (size_t k = 0; k < n; ++k) a[k] = x[k] * w[k];
    b[0] = std::conj(w[0]);
    for (size_t k = 1; k < n; ++k) b[k] = b[m - k] = std::conj(w[k]);
    transform(a, false);
    transform(b, false);
    for (size_t k = 0; k < m; ++k) a[k] *= b[k];
    transform(a, true);
    const double scale = inverse ? 1.0 / double(n) : 1.0;
    for (size_t k = 0; k < n; ++k) x[k] = a[k] * w[k] * scale;
    return x;
}

std::vector<Complex> rfft_any(const std::vector<double>& data, size_t n) {
    if (n == 0) return {};
    if ((n & (n - 1)) == 0) return rfft(data, n);
    std::vector<Complex> x(n);
    for (size_t i = 0; i < n && i < data.size(); ++i) x[i] = data[i];
    x = dft(std::move(x), false);
    x.resize(n / 2 + 1);
    return x;
}

std::vector<double> irfft_any(const std::vector<Complex>& spec, size_t n) {
    if (n == 0) return {};
    if ((n & (n - 1)) == 0) return irfft(spec, n);
    // numpy: the n/2+1 bins (missing ones are 0), Hermitian-completed; the imaginary parts of DC (and Nyquist
    // for even n) are ignored.
    std::vector<Complex> x(n);
    const size_t h = n / 2;
    for (size_t k = 0; k <= h; ++k) x[k] = k < spec.size() ? spec[k] : Complex(0, 0);
    x[0] = Complex(x[0].real(), 0.0);
    if (n % 2 == 0) x[h] = Complex(x[h].real(), 0.0);
    for (size_t k = 1; k < (n + 1) / 2; ++k) x[n - k] = std::conj(x[k]);
    x = dft(std::move(x), true);
    std::vector<double> out(n);
    for (size_t i = 0; i < n; ++i) out[i] = x[i].real();
    return out;
}

}  // namespace pmg
