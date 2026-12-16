#pragma once
#include <vector>
#include <complex>
#include <cstddef>

namespace pmg {

using Complex = std::complex<double>;

// In-place radix-2 Cooley-Tukey FFT. n must be a power of 2.
void fft(std::vector<Complex>& x);
void ifft(std::vector<Complex>& x);

// Real FFT: input n real samples (n power of 2), output n/2+1 complex bins.
std::vector<Complex> rfft(const double* data, size_t n);
std::vector<Complex> rfft(const float* data, size_t n);
std::vector<Complex> rfft(const std::vector<double>& data, size_t n = 0);

// Inverse real FFT: input n/2+1 complex bins, output n real samples.
std::vector<double> irfft(const std::vector<Complex>& spec, size_t n);

// Frequency bins for rfft output: n/2+1 values in [0, rate/2].
std::vector<double> rfftfreq(size_t n, double sample_spacing = 1.0 / 44100.0);

// Any-length transforms (numpy semantics: np.fft.fft / rfft(x, n) / irfft(X, n) for every n, not only powers of
// two). Power-of-two sizes go straight to the radix-2 path; other sizes use Bluestein's chirp-z.
std::vector<Complex> dft(std::vector<Complex> x, bool inverse = false);   // inverse includes the 1/n
std::vector<Complex> rfft_any(const std::vector<double>& data, size_t n);  // zero-pads or truncates to n
std::vector<double> irfft_any(const std::vector<Complex>& spec, size_t n);  // n real samples

// Round up to next power of 2.
size_t next_pow2(size_t v);

} // namespace pmg
