#pragma once
// Hosted synths (port of pmg_dsp/plugins/hosted.py and the shared parts of pmg_dsp/vendor/<engine>): a synth engine
// with its own voices, filters, FX and presets played as a PMG instrument. Its dotted parameters ("a.cutoff",
// "filter.type") are the plugin's params with "_" ("a_cutoff", "filter_type"); its factory presets are the plugin's
// presets. The engine renders the whole part offline, note on / note off at their samples, the way it would play
// live (envelopes, glide, arpeggiator and effects run across notes), at the host's tempo.
#include "pmg/plugins/plugin.h"

#include <array>
#include <complex>
#include <functional>
#include <map>
#include <memory>
#include <mutex>
#include <set>
#include <string>
#include <vector>

namespace pmg::dsp::hosted {

// ============================================================================ parameters
struct VParam {
    enum class Kind { Float, Int, Bool, Enum, Steps };
    std::string key;
    Kind kind = Kind::Float;
    Value def;
    double lo = 0.0, hi = 1.0;
    std::vector<std::string> choices;
    std::string label, doc;
};
using Patch = std::map<std::string, Value>;    // dotted engine keys -> values
extern const std::vector<std::string> HOST_OWNED;   // the song's tempo, not a knob

std::string pname(const std::string& key);           // "a.cutoff" -> "a_cutoff"
std::string short_label(const std::string& key, const std::string& label = "");
std::vector<Param> convert_params(const std::vector<VParam>& vp, const std::set<std::string>& drop,
                                  const std::vector<std::string>& steps_options = {});

// Typed reads of a patch (the engine's coerced values; a missing key reads as its default).
struct PatchView {
    const Patch& p;
    double f(const std::string& k) const;
    int i(const std::string& k) const;
    bool b(const std::string& k) const;
    const std::string& s(const std::string& k) const;
};

// ============================================================================ wavetables
constexpr int WT_N = 2048;          // samples per cycle
constexpr int WT_NH = WT_N / 2;     // highest harmonic
constexpr int WT_NLEV = 21;         // mip levels half an octave apart
constexpr int WT_NFRAMES = 8;       // frames per morphing family
using Spectrum = std::vector<std::complex<double>>;   // WT_NH + 1 bins

// building blocks of the family definitions
Spectrum spec(const std::vector<double>& amp, double theta = -PI / 2);
Spectrum spec(const std::vector<double>& amp, const std::vector<double>& theta);
std::vector<double> amp_of(const std::function<double(double)>& fn);   // a[k] = fn(k), k >= 1; a[0] = 0
Spectrum cyc(const std::function<double(double)>& wave);              // one cycle x in [0,1) -> its spectrum (DC off)
double wt_saw(double x);
double wt_tri(double x);
double wt_fold(double y);
double gauss(double k, double c, double w);
Spectrum operator+(const Spectrum& a, const Spectrum& b);
Spectrum operator*(double g, const Spectrum& a);

struct Family {
    int frames = WT_NFRAMES;
    std::function<Spectrum(double)> fn;   // morph 0..1 -> spectrum
};

// Lazily rendered, mip-mapped tables (float, WT_N + 1 samples so a read never wraps); thread-safe.
class Bank {
public:
    Bank(std::vector<std::pair<std::string, Family>> families, double target_rms, std::string fallback);
    struct Row {
        const float* a = nullptr;
        const float* b = nullptr;   // second frame (morph), may equal a
        double t = 0.0;
        double read(double ph) const {   // ph in [0, 1)
            const double x = ph * WT_N;
            const int i = int(x);
            const double f = x - i;
            const double va = a[i] + (a[i + 1] - a[i]) * f;
            if (t == 0.0) return va;
            const double vb = b[i] + (b[i + 1] - b[i]) * f;
            return va + (vb - va) * t;
        }
    };
    Row row(const std::string& name, int level, double morph) const;
    bool has(const std::string& name) const;
    std::vector<std::string> names() const;

private:
    const std::vector<float>& frames(const std::string& name) const;   // nf * NLEV * (N + 1)
    std::vector<std::pair<std::string, Family>> fams_;
    double target_rms_;
    std::string fallback_;
    mutable std::mutex mu_;
    mutable std::map<std::string, std::vector<float>> cache_;
};
int level_for(double fmax, double sr);

// ============================================================================ filters / envelopes
using Section = std::array<double, 6>;   // b0 b1 b2 a0 a1 a2 (a0 = 1)
using Sos = std::vector<Section>;
double qr(double res, double qmin, double qmax);
Section bq(const char* kind, double w0, double q);       // lp | hp | bp | notch (RBJ)
Section pole(const char* kind, double w0);               // one-pole lp | hp (bilinear)
Section peak(double w0, double q, double gain_db);
// scipy.signal.sosfilt with state, in place (direct form II transposed); zi resized to the section count
void sosfilt(const Sos& sos, double* x, size_t n, std::vector<std::array<double, 2>>& zi);
double lp_coef(double fc, double sr);                    // one-pole coefficient a for y = (1-a) x + a y
double lfo_value(const std::string& shape, double ph, double held);

struct ADSR {
    enum Stage { IDLE, ATT, DEC, SUS, REL };
    int stage = IDLE;
    double v = 0.0;
    double amin, dmin, kd, kr;   // shortest attack / decay-release, decay and release time constants
    ADSR(double amin_, double dmin_, double kd_, double kr_) : amin(amin_), dmin(dmin_), kd(kd_), kr(kr_) {}
    void trigger() { stage = ATT; }   // keeps the current value: no click on retrigger / steal
    void release() { if (stage != IDLE) stage = REL; }
    void kill() { stage = IDLE; v = 0.0; }
    double advance(int n, double sr, double a, double d, double s, double r);
};


// 8-line feedback delay network with Hadamard mixing (both engines' reverb; the constants differ per engine).
class Fdn {
public:
    static constexpr size_t SIZE = 1 << 13;
    Fdn(double sr, size_t pre_size);
    // mono (already pre-delayed) -> L/R taps. rt: decay time (s), a_d: damping coefficient, mod_depth (samples)
    // and lfo_rate (Hz) of the line modulation, in_gain of the input, shimmer amount, tap_norm on the outputs
    void run(const Vec& mono, Vec& outl, Vec& outr, double rt, double a_d, double mod_depth, double lfo_rate,
             double in_gain, double shimmer, double tap_norm);
    Vec predelay(const Vec& mono, size_t d);   // write the block, then read d samples behind

private:
    double sr_;
    int lens_[8];
    Vec buf_[8];
    double damp_[8] = {};
    size_t w_ = 0, pw_ = 0;
    double lfo_ = 0.0;
    Vec pre_;
};

// ============================================================================ the plugin side
class Engine {
public:
    virtual ~Engine() = default;
    virtual void note_on(int note, double velocity, long when) = 0;   // velocity 0..127
    virtual void note_off(int note, long when) = 0;
    virtual Stereo render(size_t n) = 0;                              // n frames from where it stopped
};

class HostedSynth : public Instrument {
public:
    std::vector<VParam> vparams;
    std::string steps_key;
    std::map<std::string, std::vector<double>> patterns;   // enum name -> 16 step levels
    int control_block = 128;
    int max_voices = 16;

    Stereo render_notes(const std::vector<NoteEv>& notes, const Params& params, RenderCtx& ctx,
                        std::optional<size_t> n = std::nullopt) const override;
    Stereo voice(int pitch, double dur, int vel, const Params& p, RenderCtx& ctx) const override;
    Patch to_patch(const Params& p) const;
    double tail_s(const Params& p) const;   // what rings after the last note-off besides the release

protected:
    virtual std::unique_ptr<Engine> make_engine(int sr, uint64_t seed, const Patch& patch, double bpm) const = 0;
    const VParam* vparam(const std::string& key) const;
    Value engine_coerce(const VParam& vp, const Value& v, bool strict_enum) const;
    // the engine's factory presets as this plugin's presets (only what differs; a step pattern becomes its name)
    void load_presets(const std::string& json_pairs, bool strict_enum, const std::map<std::string, std::string>& pattern_names = {});
    // a steps param's values in the factory presets as named patterns -> (options, levels, preset -> name)
    void register_patterns(const std::string& prefix, const std::string& json_pairs,
                           std::vector<std::string>& options, std::map<std::string, std::string>& by_preset);
    static std::vector<double> coerce_steps(const Value& v);
};

}  // namespace pmg::dsp::hosted
