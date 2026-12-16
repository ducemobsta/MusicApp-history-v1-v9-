#pragma once
// Shared DSP primitives for the plugins (port of pmg_dsp/core.py). Signals are double; mono is Vec, stereo is
// planar Stereo{l, r}. Every function keeps the Python original's behaviour and parameter ranges.
#include <cmath>
#include <cstdint>
#include <functional>
#include <map>
#include <optional>
#include <random>
#include <string>
#include <vector>

namespace pmg::dsp {

using Vec = std::vector<double>;

constexpr int SR = 44100;
constexpr double PI = 3.14159265358979323846;
constexpr double TWO_PI = 2.0 * PI;

extern const std::vector<std::string> NOTE_NAMES;
extern const std::map<std::string, std::vector<int>> SCALES;
extern const std::map<std::string, double> DIVISIONS;
extern const std::map<std::string, std::string> GATE_PATTERNS;
constexpr size_t STATIC_MAX = size_t(1) << 20;

struct Stereo {
    Vec l, r;
    Stereo() = default;
    explicit Stereo(size_t n) : l(n, 0.0), r(n, 0.0) {}
    Stereo(Vec a, Vec b) : l(std::move(a)), r(std::move(b)) {}
    static Stereo mono(const Vec& x) { return Stereo(x, x); }
    size_t size() const { return l.size(); }
    bool empty() const { return l.empty(); }
    void resize(size_t n) { l.resize(n, 0.0); r.resize(n, 0.0); }
    Vec& ch(int c) { return c == 0 ? l : r; }
    const Vec& ch(int c) const { return c == 0 ? l : r; }
    Vec mid() const;                                       // (l + r) / 2
    double peak() const;
    Stereo& operator+=(const Stereo& o);                   // over the shorter length
    Stereo& operator*=(double g);
    void add_at(const Stereo& w, size_t s0, double g = 1.0);  // w added from sample s0, cut at this length
    Stereo slice(size_t a, size_t b) const;
    void sanitize();                                       // NaN / inf -> 0
};

// Seeded generator (std::mt19937_64; the same seed gives the same sound, though not numpy's exact numbers).
class Rng {
public:
    explicit Rng(uint64_t seed = 0);
    static Rng of(std::initializer_list<uint64_t> seeds);   // several seed parts (numpy default_rng([a, b]))
    static Rng entropy();
    double random();                                       // [0, 1)
    double uniform(double lo, double hi);
    double normal(double mu = 0.0, double sigma = 1.0);
    int64_t integers(int64_t lo, int64_t hi);              // [lo, hi)
    Vec uniform_vec(size_t n, double lo, double hi);
    Vec normal_vec(size_t n);
    template <class T> const T& choice(const std::vector<T>& v) { return v[size_t(integers(0, int64_t(v.size())))]; }
    std::mt19937_64& engine() { return eng_; }
private:
    std::mt19937_64 eng_;
};

uint64_t mix_seed(std::initializer_list<uint64_t> parts);
uint64_t str_seed(const std::string& s);                   // stable across runs (FNV-1a)

inline double midi_hz(double p) { return 440.0 * std::pow(2.0, (p - 69.0) / 12.0); }
inline double hz_midi(double f) { return 69.0 + 12.0 * std::log2(std::max(f, 1e-9) / 440.0); }
Vec midi_hz(const Vec& p);
double db(double x);                                       // 20 log10 |x|
Vec db(const Vec& x);
inline double from_db(double d) { return std::pow(10.0, d / 20.0); }
Vec from_db(const Vec& d);
Vec linspace(double a, double b, size_t n);
Vec arange_t(size_t n, int sr);                            // n samples of time in seconds

// ---- oscillators
void phase_ramp(const Vec& freq, size_t n, int sr, double phase0, Vec& ph, Vec& inc);
// wave: sine | saw | square | pulse | tri | noise. phase0 < 0: a random start phase from rng.
Vec osc(const std::string& wave, double freq, size_t n, int sr, double pw, Rng& rng, double phase0 = -1.0);
Vec osc(const std::string& wave, const Vec& freq, size_t n, int sr, double pw, Rng& rng, double phase0 = -1.0);
Vec lfo(const std::string& wave, double rate, size_t n, int sr, Rng& rng, double phase0 = 0.0);
Stereo pan(const Vec& x, double pos);
Stereo pan(const Vec& x, const Vec& pos);
Stereo unison(const std::string& wave, double freq, size_t n, int voices, double detune_cents, double spread, int sr,
              Rng& rng, double pw = 0.5);
Stereo unison(const std::string& wave, const Vec& freq, size_t n, int voices, double detune_cents, double spread,
              int sr, Rng& rng, double pw = 0.5);

// ---- envelopes / shaping
Vec adsr(size_t n, size_t n_on, double a, double d, double s, double r, int sr = SR);
double vel_gain(int vel, double sens);
Vec softclip(const Vec& x, double drive);
Stereo softclip(const Stereo& x, double drive);
Vec smooth(const Vec& x, size_t n);
Stereo smooth(const Stereo& x, size_t n);
Vec env_follow(const Vec& x, int sr = SR, double win_ms = 20.0);
Vec env_follow(const Stereo& x, int sr = SR, double win_ms = 20.0);

// ---- filters. mode: lp12 | lp24 | hp12 | bp | notch
using Resp = std::function<double(double f)>;
double filter_resp(double f, double fc, double res, const std::string& mode);
Vec static_filter(const Vec& x, double cutoff, double res, const std::string& mode, int sr = SR);
Vec static_filter(const Vec& x, const Resp& resp, int sr = SR);
Stereo static_filter(const Stereo& x, double cutoff, double res, const std::string& mode, int sr = SR);
Stereo static_filter(const Stereo& x, const Resp& resp, int sr = SR);
Vec tv_filter(const Vec& x, double cutoff, double res = 0.0, const std::string& mode = "lp24", int sr = SR);
Vec tv_filter(const Vec& x, const Vec& cutoff, double res = 0.0, const std::string& mode = "lp24", int sr = SR,
              size_t nfft = 1024);
Stereo tv_filter(const Stereo& x, double cutoff, double res = 0.0, const std::string& mode = "lp24", int sr = SR);
Stereo tv_filter(const Stereo& x, const Vec& cutoff, double res = 0.0, const std::string& mode = "lp24",
                 int sr = SR, size_t nfft = 1024);
Vec fft_convolve(const Vec& x, const Vec& ir);

// ---- delay-line effects
Vec shift(const Vec& x, long d);
Vec frac_read(const Vec& x, const Vec& delay);             // y[i] = x[i - delay[i]], linear interpolation
Stereo chorus(const Stereo& x, double rate = 0.8, double depth_ms = 3.0, double base_ms = 12.0, double mix = 0.4,
              int sr = SR);
Stereo delay(const Stereo& x, double time_s, double fb = 0.35, double mix = 0.2, bool pingpong = true, int sr = SR,
             double damp = 0.3);
Stereo reverb(const Stereo& x, double size = 0.5, double mix = 0.2, double damp = 0.5, int sr = SR, int seed = 7);
Stereo tremolo(const Stereo& x, double rate = 4.0, double depth = 0.3, const std::string& mode = "pan", int sr = SR);
Stereo wah(const Stereo& x, const std::string& mode = "auto", double rate = 2.0, double depth = 0.6,
           double center = 800.0, double q = 0.5, int sr = SR, double mix = 1.0);
Stereo gate(const Stereo& x, const std::string& pattern = "1010101010101010", double step_beats = 0.25,
            double depth = 0.8, double bpm = 120.0, double smooth_ms = 4.0, int sr = SR, double t0 = 0.0);
Stereo rotary(const Stereo& x, const std::string& speed = "slow", double mix = 0.8, int sr = SR);
std::vector<int> scale_set(int tonic, const std::string& scale);   // sorted pitch classes

// ---- EQ curves (zero-phase magnitude shaping)
struct Band {
    std::string kind;          // peak | loshelf | hishelf | hp | lp
    double fc = 1000.0;
    double a = 0.0;            // gain dB (peak / shelves) or order (hp / lp)
    double q = 0.9;            // peak only
};
double eq_curve(double f, const std::vector<Band>& bands);
// hfun(frame centre sample, freqs, H): fill H (freqs.size() gains) for the frame
using FrameResp = std::function<void(size_t center, const Vec& freqs, Vec& H)>;
Vec stft_apply(const Vec& x, const FrameResp& hfun, size_t nfft = 1024, int sr = SR);
Stereo stft_apply(const Stereo& x, const FrameResp& hfun, size_t nfft = 1024, int sr = SR);
Vec shape(const Vec& x, const Resp& resp, int sr = SR, size_t nfft = 4096);
Stereo shape(const Stereo& x, const Resp& resp, int sr = SR, size_t nfft = 4096);
Vec eq(const Vec& x, const std::vector<Band>& bands, int sr = SR);
Stereo eq(const Stereo& x, const std::vector<Band>& bands, int sr = SR);

// ---- nonlinear stages (oversampled)
Vec up2(const Vec& x);
Vec down2(const Vec& x);
using Curve = std::function<double(double)>;
Vec shaper(const Vec& x, const Curve& fn, int os = 2);
Stereo shaper(const Stereo& x, const Curve& fn, int os = 2);
double tube(double x, double drive, double bias = 0.1);
double tube_norm(double x, double drive, double bias = 0.1);
double hardclip(double x, double drive);
double fold(double x, double drive);
double fuzz(double x, double drive);
Vec crush(const Vec& x, double bits = 12.0, int hold = 1);
Stereo crush(const Stereo& x, double bits = 12.0, int hold = 1);
// kind: off | soft | tube | hard | fold | fuzz
Vec distort(const Vec& x, const std::string& kind = "soft", double drive = 0.5, int os = 2);
Stereo distort(const Stereo& x, const std::string& kind = "soft", double drive = 0.5, int os = 2);

// ---- dynamics
Vec rms_env(const Vec& x, int sr = SR, double win_ms = 15.0);
Vec rms_env(const Stereo& x, int sr = SR, double win_ms = 15.0);  // from max(|l|, |r|)
Vec compress(const Vec& x, double thresh_db = -18.0, double ratio = 3.0, int sr = SR, double win_ms = 12.0,
             double release_ms = 120.0, bool makeup = true, double knee_db = 6.0);
Stereo compress(const Stereo& x, double thresh_db = -18.0, double ratio = 3.0, int sr = SR, double win_ms = 12.0,
                double release_ms = 120.0, bool makeup = true, double knee_db = 6.0);
Stereo gate_noise(const Stereo& x, double thresh_db = -50.0, int sr = SR, double win_ms = 8.0, double range_db = 40.0);
Vec gate_noise(const Vec& x, double thresh_db = -50.0, int sr = SR, double win_ms = 8.0, double range_db = 40.0);
Vec limit(const Vec& x, double ceiling = 0.95);
Stereo limit(const Stereo& x, double ceiling = 0.95);

// ---- reading samples at any speed
Vec read_cubic(const Vec& x, const Vec& pos);
Stereo read_cubic(const Stereo& x, const Vec& pos);
Vec resample(const Vec& x, double ratio);
Stereo resample(const Stereo& x, double ratio);
Stereo time_stretch(const Stereo& x, double rate, int sr = SR, double win_s = 0.07);
Vec time_stretch(const Vec& x, double rate, int sr = SR, double win_s = 0.07);
Stereo pitch_shift_keep(const Stereo& x, double semis, int sr = SR);
Vec pitch_shift_keep(const Vec& x, double semis, int sr = SR);

// ---- modulation effects
Stereo flanger(const Stereo& x, double rate = 0.3, double depth_ms = 2.5, double base_ms = 1.0,
               double feedback = 0.5, double mix = 0.5, int sr = SR, double t0 = 0.0);
Stereo phaser(const Stereo& x, double rate = 0.4, double depth = 0.8, double center = 900.0, int stages = 4,
              double feedback = 0.3, double mix = 0.5, int sr = SR, double t0 = 0.0);

// ---- noise / texture
Vec pink(size_t n, Rng& rng);
Stereo vinyl(size_t n, double amount, Rng& rng, int sr = SR);
Stereo wow(const Stereo& x, double depth = 0.3, double rate = 0.6, double flutter = 0.0, int sr = SR);

// ---- small helpers the plugins share
Vec hanning(size_t n, bool periodic = false);
Vec blackman(size_t n);
Vec convolve_same(const Vec& x, const Vec& h);              // np.convolve(x, h, mode="same")
double percentile(Vec v, double q);                          // q in 0..100, linear
double median(Vec v);
Vec interp(const Vec& xq, const Vec& xp, const Vec& fp, double left = NAN, double right = NAN);
double mean(const Vec& x);
double rms(const Vec& x);
double rms(const Stereo& x);
inline double clip(double v, double lo, double hi) { return v < lo ? lo : (v > hi ? hi : v); }

}  // namespace pmg::dsp
