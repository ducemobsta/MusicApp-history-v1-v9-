#pragma once
// Modules several plugins share. Each block names the Python module it ports and the port that owns it; the
// declarations here are the contract between ports and must not change shape.
#include "pmg/plugins/plugin.h"

#include <array>
#include <string>
#include <utility>
#include <vector>

namespace pmg::dsp {

// ============================================================================ analysis.py (src/plugins/analysis.cpp)
namespace analysis {
extern const std::array<double, 12> KK_MAJOR, KK_MINOR;
Vec mono(const Stereo& x);
std::vector<Vec> stft_mag(const Vec& m, size_t nfft = 2048, size_t hop = 512);     // frames x (nfft/2 + 1)
std::pair<Vec, double> onset_env(const Vec& m, int sr = SR, size_t nfft = 1024, size_t hop = 256);  // (env, hop s)
std::vector<int> pick_onsets(const Vec& env, double hop_s, double sens = 0.5, double min_gap_s = 0.06);
std::pair<double, double> tempo(const Vec& env, double hop_s, double lo = 60.0, double hi = 180.0);  // (bpm, clarity)
Vec chroma(const Vec& m, int sr = SR, size_t nfft = 8192, size_t hop = 4096, double fmin = 70.0, double fmax = 5000.0);
// frames=True: (per-frame chroma (frames x 12, each normalised), frame energy)
std::pair<std::vector<Vec>, Vec> chroma_frames(const Vec& m, int sr = SR, size_t nfft = 8192, size_t hop = 4096,
                                               double fmin = 70.0, double fmax = 5000.0);
struct KeyEstimate { int tonic = 0; std::string mode = "major"; double clarity = 0.0, majorness = 0.0; };
KeyEstimate estimate_key(const Vec& chroma12);
std::pair<double, double> median_pitch(const Vec& x, int sr = SR, double fmin = 60.0, double fmax = 1200.0);
std::pair<double, double> median_pitch(const Stereo& x, int sr = SR, double fmin = 60.0, double fmax = 1200.0);
}  // namespace analysis

// ============================================================================ tunesmith.py helpers (src/plugins/tunesmith.cpp)
struct PitchTrack {
    Vec f0;                         // Hz per frame (0 when unvoiced)
    std::vector<bool> voiced;
    std::vector<size_t> centers;    // frame centre sample
};
// vectorised YIN
PitchTrack detect_pitch(const Vec& mono, int sr, double fmin = 60.0, double fmax = 1000.0, size_t hop = 256,
                        size_t W = 1024, double thr = 0.15);
Vec snap_targets(const Vec& midi, const std::vector<int>& allowed_pcs);   // nearest allowed pitch per frame

// ============================================================================ pluckstring.py karplus (src/plugins/pluckstring.cpp)
// Karplus-Strong string at exact pitch f (integer loop + resampling). exciter: noise | (others as the original)
Vec karplus(double f, size_t n, int sr, Rng& rng, double bright = 0.6, double damping = 0.5, double t60 = 3.0,
            double pick = 0.2, const std::string& exciter = "noise");

// ============================================================================ vocode.py (src/plugins/vocode.cpp)
namespace vocode {
struct FormantTrack {
    std::array<Vec, 4> F;           // formant frequencies (Hz) per sample
    std::array<Vec, 4> A;           // strengths per sample
    size_t size() const { return F[0].size(); }
};
FormantTrack vowel_track(const std::string& word, size_t n, int sr, double open_s = 0.14, bool close = false);
Vec formant_filter(const Vec& x, const FormantTrack& t, int sr = SR, double sharp = 1.0, double shift = 0.0,
                   size_t nfft = 1024);
Stereo formant_filter(const Stereo& x, const FormantTrack& t, int sr = SR, double sharp = 1.0, double shift = 0.0,
                      size_t nfft = 1024);
std::vector<std::pair<double, double>> vowel_curve(const std::string& word, double pos = 1.0, int n = 64);
Stereo vocode(const Vec& mod, const Stereo& car, int sr = SR, int bands = 20, double lo = 100.0, double hi = 9000.0,
              double smooth_ms = 18.0, double formant = 0.0, size_t nfft = 1024, size_t hop = 256);
Vec vocode(const Vec& mod, const Vec& car, int sr = SR, int bands = 20, double lo = 100.0, double hi = 9000.0,
           double smooth_ms = 18.0, double formant = 0.0, size_t nfft = 1024, size_t hop = 256);
}  // namespace vocode

// ============================================================================ fxlab.py (src/plugins/fxlab.cpp)
namespace fxlab {
extern const std::vector<std::string> SYNC, TREM_SHAPES, TREM_MODES, WAH_MODES, PEDALS, MODS, DELAYS, REVERBS;
extern const std::vector<std::pair<std::string, std::pair<double, double>>> WAH_VOICES;
struct AmpModel {                  // fxlab.AMPS: pre-EQ, valve stages, how hard, voicing after
    double hp, mid_fc, mid_db, mid_q, db;
    int stages;
    double k, bias, lp;
    int os;
    double mid_f, scoop;
};
extern const std::vector<std::pair<std::string, AmpModel>> AMPS;            // ordered
extern const std::vector<std::pair<std::string, std::vector<Band>>> CABS;   // hp, body, presence, roll-off
std::vector<std::string> amp_names();
std::vector<std::string> cab_names();

double lfo_rate(const std::string& sync, double hz, double bpm);
Vec lfo_wave(const std::string& shape, const Vec& ph, double smooth_amt = 0.2, int64_t seed = 0);   // 0..1

struct TremoloOpts {
    std::string shape = "sine", sync = "free";
    double rate = 5.0, depth = 0.6;
    std::string mode = "mono";
    double phase = 180.0, smooth = 0.3, skew = 0.0, follow = 0.0, bpm = 120.0;
    int sr = SR;
    double t0 = 0.0;
    int64_t seed = 0;
    double xover = 700.0;
};
Stereo tremolo_engine(const Stereo& x, const TremoloOpts& o);

struct WahOpts {
    std::string mode = "auto_up", voice = "cry";
    double lo = 0.0, hi = 0.0, q = 0.6, sens = 0.7, attack = 0.01, decay = 0.2;
    std::string sync = "1/8";
    double rate = 2.0, pedal = 0.5, drive = 0.0, mix = 1.0, bpm = 120.0;
    int sr = SR;
    double t0 = 0.0;
};
Stereo wah_engine(const Stereo& x, const WahOpts& o);

Stereo pedal(const Stereo& x, const std::string& kind, double amount, double tone = 0.5, int sr = SR);
Vec pedal(const Vec& x, const std::string& kind, double amount, double tone = 0.5, int sr = SR);
Stereo spring_ir(double seconds = 2.2, int sr = SR, int64_t seed = 11);
Stereo amp_reverb(const Stereo& x, const std::string& kind, double mix, int sr = SR);

struct AmpOpts {
    std::string model = "crunch";
    double gain = 0.5, bass = 0.5, mid = 0.5, treble = 0.5, presence = 0.5, master = 0.6, sag = 0.3;
    std::string cab = "2x12";
    double mic = 0.5;
    int sr = SR;
};
Stereo amplifier(const Stereo& x, const AmpOpts& o);
Vec amplifier(const Vec& x, const AmpOpts& o);
}  // namespace fxlab

// ============================================================================ samples.py (src/plugins/samples.cpp)
namespace samples {
constexpr double MAX_SAMPLE_S = 600.0;
struct Word { double t = 0.0, e = 0.0; std::string w; };   // a transcribed word: start / end seconds
struct Meta {                       // a sample's description (the Python meta dict)
    std::string name, source;
    double start = 0.0;
    double seconds = 0.0, peak = 0.0, bpm = 0.0, bpm_clarity = 0.0;
    std::string key = "C";          // "A" / "Am"
    double key_clarity = 0.0;
    std::vector<double> onsets;     // hit times, seconds
    std::vector<Word> words;        // whisper.cpp word times when it was found
    std::string missing;            // asked for a name that is not there: the built-in loop plays
    std::string to_json() const;
    static Meta from_json(const std::string& text);   // tolerant: missing fields keep defaults
};
std::pair<Stereo, int> read_wav(const std::string& path);          // any PCM / float WAV -> (stereo, rate)
void write_wav(const std::string& path, const Stereo& x, int sr = SR);
Stereo read_audio(const std::string& path, double max_s = MAX_SAMPLE_S, double start_s = 0.0);  // at 44.1 kHz
std::pair<std::string, std::string> whisper_paths();              // (binary, model) or ("", "")
std::vector<Word> transcribe(const std::string& wav_path, double max_s = 120.0);
Meta describe(const Stereo& x, int sr = SR);
Meta add_sample(const std::string& file, const std::string& name = "", double start = 0.0, double seconds = 0.0,
                bool words = true);
std::vector<std::string> sample_names();
std::vector<Meta> list_samples();
std::pair<Stereo, Meta> builtin();                                 // four bars of soul made by the plugins
std::pair<Stereo, Meta> load(const std::string& name = "");
}  // namespace samples

// ============================================================================ sfplayer.py (src/plugins/sfplayer.cpp)
std::string sfplayer_auto_font();
// voxlyra.py VoxLyra.speak (src/plugins/voxlyra.cpp): talk mode, text -> stereo
Stereo voxlyra_speak(const std::string& text, const Params& params, RenderCtx& ctx);
Stereo voxlyra_finish(Stereo x, const Params& params, RenderCtx& ctx);   // chorus / reverb / volume      // the font with the fullest GM bank ("" when there is none)
namespace kitsmith {
struct BakeResult {
    size_t samples = 0, edited = 0;
    uint64_t bytes = 0;
    std::string font;
    int kit = 0;
    std::string out;
    std::vector<std::string> groups;
};
// KitSmith's edits written into a COPY of its SoundFont at dst (the original is never changed)
BakeResult bake(const Params& params, const std::string& dst, const std::string& font_name = "");
}  // namespace kitsmith

// ============================================================================ smiths.py (src/plugins/smiths.cpp)
struct Song;
// name -> (in a major key, in a minor key) roman numerals
extern const std::vector<std::pair<std::string, std::pair<std::string, std::string>>> SMITH_PROGRESSIONS;
// A stand-alone Song from a named progression (or chord text) in a key.
Song progression_song(const std::string& prog, int tonic, const std::string& scale, double bpm, int bars,
                      const std::string& sig = "4/4");

}  // namespace pmg::dsp
