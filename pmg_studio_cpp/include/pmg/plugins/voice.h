#pragma once
// VoxLyra voice engine (port of pmg_dsp/voice): text/lyrics -> phonemes -> formant voice.
//
//   phonemes  ARPAbet table (formant targets, frication spectra), syllabification
//   g2p       text -> phonemes + syllables (bundled CMUdict + letter rules + the user's JSON lexicon)
//   engine    phoneme segments + pitch line -> audio (harmonic + noise synthesis)
//   sing      notes + syllables -> segments / pitch / dynamics       speak   text -> segments + intonation
//   listen    recording -> pitch, words -> melody, key detection, MIDI writer
//   profile   measured vowel colour ('studio' bundled, 'my_voice' the user's own, JSON only)
//   fx        the vocal chorus / reverb
// The lexicon and the profile are JSON data the user can edit; they are validated and never executed.
#include "pmg/plugins/plugin.h"

#include <array>
#include <map>
#include <memory>
#include <optional>
#include <string>
#include <utility>
#include <vector>

namespace pmg::dsp::voice {

// ============================================================================ phonemes
struct Noise { double fc, bw, g; };      // centre Hz, bandwidth Hz, gain dB
struct Ph {
    std::string sym, kind;               // kind: vowel glide liquid nasal fric stop affr asp
    bool voiced = true;
    std::array<double, 3> F{};           // F1..F3 targets (adult male tract)
    double av = 0.0, af = 0.0;           // voicing / frication amplitude
    std::vector<Noise> noise;
    double dur = 0.08;
    std::vector<std::pair<int, double>> card;   // (cardinal index a e i o u, weight)
    int noise_id = -1;                   // which shared noise spectrum (-1 none)
};
const Ph* find_ph(const std::string& sym);   // nullptr when unknown
bool is_vowel(const std::string& sym);
extern const std::map<std::string, std::pair<std::string, std::string>> DIPH;   // diphthong -> (held, offglide)
extern const std::array<char, 5> CARDINALS;                                       // a e i o u
using Phone = std::pair<std::string, int>;   // (symbol, stress: -1 consonant, 0/1/2 vowel)
Phone strip_stress(const std::string& sym);

struct Syl {
    std::vector<std::string> onset;
    std::string nuc;                     // "" = no vowel
    int stress = 0;
    std::vector<std::string> coda;
    std::string word, punct;
    int i = 0, n = 1;                    // syllable index in its word, syllables in the word
};
std::vector<Syl> syllabify(const std::vector<Phone>& phones);

// ============================================================================ g2p
extern const std::vector<std::string> FUNCTION_WORDS;
bool is_function_word(const std::string& w);
std::vector<std::string> number_words(long long n);
std::vector<std::string> letters_to_phones(const std::string& word);
std::vector<Phone> word_phones(const std::string& word);
std::vector<std::string> tokenize(const std::string& text);
bool known(const std::string& word);
std::vector<Phone> hyphen_phones(const std::string& word);
std::vector<Syl> word_syllables(const std::string& word);
struct LyricTok {
    enum Kind { SYL, HOLD, REST } kind = SYL;   // HOLD '~' extends the previous vowel, REST '_' leaves a note silent
    Syl syl;
};
std::vector<LyricTok> text_syllables(const std::string& text);
struct PhraseItem {
    std::string word;                    // the word, or the punctuation mark
    bool punct = false;
    std::vector<Phone> phones;
};
std::vector<PhraseItem> phrase_words(const std::string& text);
std::string to_arpabet(const std::string& text);
std::string lexicon_path();
std::string add_word(const std::string& word, const std::string& phones);   // -> the lexicon file

// ============================================================================ engine
constexpr double HOP_S = 0.005;
constexpr double GRID_HZ = 62.5;
constexpr int GRID_N = 129;              // 0 .. 8000 Hz

struct Seg {
    std::string sym;
    double t0 = 0.0, t1 = 0.0, gain = 1.0;
    int stress = 0;
};
struct Score {
    std::vector<Seg> segs;
    Vec f0;                              // Hz per HOP_S frame
    Vec amp;                             // 0..1 dynamics per frame
    double dur = 0.0;
    std::vector<std::array<double, 2>> phrases;   // speech: (start, end) per intonation phrase
    std::string phrase_marks;                     // speech: the punctuation closing each phrase
    size_t frames() const { return f0.size(); }
};
struct Profile {
    std::string name;
    double fscale = 1.0, f0_median = 0.0;
    std::vector<std::string> vowels;
    std::array<Vec, 5> corr;             // dB colour per cardinal vowel on the GRID
    Vec corr_mean;
    std::string to_json() const;
};
struct VoiceCfg {
    double fscale = 1.0, tension = 0.5, breath = 0.1, bw_scale = 1.0, consonants = 1.0, likeness = 0.0;
    std::shared_ptr<const Profile> profile;
    double fmax = 7600.0, nasal = 1.0, buzz = 0.0;
    bool f1_tune = true;
};
size_t frames_for(double dur);
double tilt_alpha(double tension, double buzz = 0.0);
double formant_db(double f, double F1, double F2, double F3, double fsc, double bw_scale = 1.0);
// score -> mono audio, n samples (default ceil(dur * sr))
Vec render(const Score& score, const VoiceCfg& cfg, int sr, Rng& rng, double formant_shift = 0.0,
           std::optional<size_t> n = std::nullopt);

// ============================================================================ voices
struct VoiceDef {
    double fscale, tension, breath, bw, speak_hz;
    int sing_mid;
    std::string profile, label;          // profile: "" = none, else studio | my_voice
    double buzz = 0.0, voicing = 1.0;
};
extern const std::vector<std::pair<std::string, VoiceDef>> VOICES;
const VoiceDef& voice_def(const std::string& name);
struct ScatDef { std::vector<std::string> onset; std::string nuc; std::vector<std::string> coda; };
extern const std::vector<std::pair<std::string, ScatDef>> SCAT;
std::vector<std::string> voice_names();
std::vector<std::string> scat_names();
VoiceCfg voice_cfg(const Params& p);

// ============================================================================ sing
struct LNote { double t, d, pitch, vel; };   // seconds, seconds, MIDI, gain
std::vector<std::vector<LNote>> split_lanes(std::vector<LNote> notes);
struct Group { Syl syl; std::vector<LNote> notes; };
Syl scat_syllable(const std::string& name);
// pair notes of one lane with lyric syllables; returns (groups, next syllable index)
std::pair<std::vector<Group>, size_t> assign_syllables(const std::vector<LNote>& lane,
                                                       const std::vector<LyricTok>& sylls,
                                                       const std::string& scat = "ah", size_t start = 0);
Score build_lane(const std::vector<Group>& groups, const Params& p, double dur_total, Rng& rng);

// ============================================================================ speak
Score build_speech(const std::string& text, const Params& p, double base_hz, Rng& rng, double lead = 0.08,
                   double tail = 0.3);
struct TimedWord { std::string text; double t0, t1; };
// re-voice timed words (whisper): f0_track Hz per HOP_S frame (0 = unvoiced), energy per HOP_S frame
Score speech_from_words(const std::vector<TimedWord>& words, const Vec* f0_track, const Vec* energy,
                        const Params& p, double base_hz, double dur, double keep_pitch, Rng& rng);

// ============================================================================ listen
struct Analysis { Vec hz, energy; double dur = 0.0; };   // both per HOP_S frame; hz 0 = unvoiced
Analysis analyze(const Vec& mono, int sr, double fmin = 65.0, double fmax = 1000.0);
struct KeyGuess { int tonic = 0; bool minor = false; double score = 0.0; };
KeyGuess detect_key(const std::vector<double>& midis, const std::vector<double>& weights);
struct MelodyNote { double t, d; int pitch, vel; };       // beats
struct Melody {
    std::vector<MelodyNote> notes;
    std::string lyrics;                  // the words heard, space separated
    std::vector<std::string> per_note;   // lyric per note: the word on its first syllable, '-' after
    int tonic = 0;
    bool minor = false;
    int syllables = 0;
    std::string key() const;             // like "Am"
};
Melody melody_from_words(const std::vector<TimedWord>& words, const Analysis& ana, double bpm, const std::string& key,
                         const std::string& scale, double grid_beats, bool quantize, int transpose = 0);
Melody melody_from_pitch(const Analysis& ana, double bpm, const std::string& key, const std::string& scale,
                         double grid_beats, bool quantize, int transpose = 0, int want = 0);
void write_midi(const std::string& path, const std::vector<MelodyNote>& notes, double bpm = 120.0,
                const std::vector<std::string>& lyrics = {}, const std::string& name = "VoxLyra vocal", int ppq = 480);

// ============================================================================ profile
std::string user_profile_path();
std::shared_ptr<const Profile> load_profile(const std::string& which);   // studio | my_voice (falls back to studio)
struct Measured { Vec env; double f0 = 0.0; int frames = 0; };
Measured measure_vowel(const Vec& mono, int sr, double fmin = 70.0, double fmax = 900.0);
Vec textbook_db(char vowel, double fscale, double f0, double tension = 0.5);
Profile build_profile(const std::map<char, Measured>& measured, const std::string& name = "my voice");
Profile profile_from_json(const std::string& text);   // throws PluginError when it fails validation
std::string save_user(const Profile& p);

// ============================================================================ fx (in place)
void reverb(Stereo& x, double size, double mix, double damp, int sr);
void chorus(Stereo& x, double rate, double depth_ms, double base_ms, double mix, int sr);

}  // namespace pmg::dsp::voice
