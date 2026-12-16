#pragma once
// Harmony and pattern tools for the note writers and Verity's arpeggiator (port of pmg_dsp/patterns.py).
// All times are quarter-note beats; pitches are MIDI numbers; everything is deterministic for a seed.
#include "pmg/plugins/plugin.h"

#include <optional>
#include <string>
#include <tuple>
#include <vector>

namespace pmg::dsp {

extern const std::vector<std::pair<std::string, std::vector<int>>> CHORDS;   // kind -> intervals ("" = major)
extern const std::vector<std::string> MINORISH;
struct SigInfo { double beats; std::vector<int> groups; };
extern const std::map<std::string, SigInfo> SIGS;
extern const std::map<std::string, double> RATES;
extern const std::vector<std::string> ARP_MODES;
constexpr int MAX_BARS = 512;

const std::vector<int>& chord_intervals(const std::string& kind);   // unknown kind -> major
bool has_chord_kind(const std::string& kind);

struct Chord {
    double start = 0.0;        // beats
    double dur = 0.0;
    int root = 0;              // pitch class
    std::string kind;
    int bass = -1;             // a slash chord's bass pitch class (-1: the root)
    std::vector<int> pcs() const;
    bool minor() const;
    std::string name() const;
    std::vector<int> tones(int lo, int hi) const;   // chord notes between lo and hi, low to high
};

struct Section {
    std::string name;
    int start_bar = 0, bars = 0;
    double energy = 0.6;       // 0..1
};

struct Song {
    double bpm = 100.0;
    double beats_per_bar = 4.0;
    int bars = 4;
    int tonic = 0;
    std::string scale = "major";
    std::vector<Chord> chords;
    std::vector<double> kicks;     // beats where the kick lands
    std::vector<double> snares;
    std::vector<Section> sections;

    double beats() const { return bars * beats_per_bar; }
    Chord chord_at(double beat) const;
    std::vector<int> scale_pcs() const;
    double energy_at(double beat) const;
};

// a part handed to song_from_parts: role is bass | comp | pad | lead | arp | drums | ""
struct PartNotes {
    std::string role;
    std::vector<NoteEv> notes;
};

// a held chord group: (start, dur, pitches, velocity)
struct ChordEvent {
    double start = 0.0, dur = 0.0;
    std::vector<int> pitches;
    int vel = 96;
};

// (start, dur, pitches): what arpeggiate() takes
struct HeldChord {
    double start = 0.0, dur = 0.0;
    std::vector<int> pitches;
};

struct ChordTok { int root = 0; std::string kind; int bass = -1; };

bool scale_minor(const std::string& scale);
std::pair<int, std::string> parse_key(const std::string& text);              // 'F#m' / 'Bb' / 'D dorian'
ChordTok parse_chord(const std::string& tok);                                 // 'F#m7/C#'
ChordTok roman_chord(const std::string& tok, int tonic, const std::string& scale);
std::vector<std::vector<ChordTok>> parse_progression(const std::string& text, int tonic, const std::string& scale);
// key: "C", "F#m", "D dorian"... or give tonic + scale through key_tonic / key_scale (key empty)
Song song_from_progression(const std::string& prog, const std::string& key = "C", double bpm = 100.0, int bars = 0,
                           const std::string& sig = "4/4", const std::vector<double>* kicks = nullptr,
                           std::optional<std::pair<int, std::string>> key_pc = std::nullopt);
std::pair<int, std::string> estimate_chord(const std::vector<double>& weights, int bass_pc,
                                           const std::vector<int>& scale_pcs);
Song song_from_parts(const std::vector<PartNotes>& parts, double bpm, int bars, int tonic, const std::string& scale,
                     double beats_per_bar = 4.0, const std::vector<Section>* sections = nullptr, int per_bar = 1);
std::pair<int, std::string> detect_tonic(const std::vector<PartNotes>& parts);
double swing_time(double t, double amount, double grid = 0.5);
std::pair<int, std::vector<double>> accents(const std::string& sig, double steps_per_beat);
std::vector<int> scale_between(int a, int b, const std::vector<int>& pcs);
int nearest_tone(double pitch, const std::vector<int>& pcs, int lo = 0, int hi = 127);

struct ArpOptions {
    std::string mode = "up";
    std::string rate = "1/16";
    int octaves = 2;
    double gate = 0.8;
    double swing = 0.0;
    std::string sig = "4/4";
    std::optional<std::vector<int>> scale_pcs;
    double complexity = 0.0;
    double accent = 0.5;
    int vel = 96;
    bool retrig = true;
    int lo = 48, hi = 96;
    int64_t seed = 0;
    std::optional<double> end;
};
std::vector<NoteEv> arpeggiate(const std::vector<HeldChord>& chords, const ArpOptions& o);
std::vector<ChordEvent> chord_events(const std::vector<NoteEv>& notes, double spb = 1.0, double window = 0.12);

}  // namespace pmg::dsp
