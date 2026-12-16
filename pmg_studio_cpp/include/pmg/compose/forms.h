#pragma once
// Forms for two hands at the piano (port of studio/music/compose/forms.py): a sonata-allegro, a fugue, a
// twelve-tone (serial) or a free atonal miniature. Every form returns a Piece: the right- and left-hand notes
// (beat, duration, pitch, role), the sections and the harmony walked through. perform/piano plays a Piece.
//
// The random draws follow the Python original one for one (pmg::PyRandom), so a seed gives the same piece.
#include <array>
#include <map>
#include <optional>
#include <set>
#include <stdexcept>
#include <string>
#include <utility>
#include <vector>

#include "pmg/json.h"
#include "pmg/pyrandom.h"

namespace pmg::compose::forms {

extern const std::map<std::string, int> NOTE;
extern const std::array<int, 7> MAJOR, MINOR;
extern const std::map<std::string, int> TEMPO_TERMS;
extern const std::map<std::string, int> DYNAMICS;
extern const std::vector<std::string> FORMS, HARMONIES, TONALITIES, ANSWERS;

using Cell = std::vector<std::pair<double, double>>;   // (onset, length) in beats of a 4/4 bar
const std::vector<Cell>& cells(const std::string& character);   // "bold", "lyrical", "running"

// A key: tonic pitch class and mode. Degrees are 0-based scale steps (7 = the octave); a minor key's V and vii
// take the raised seventh (harmonic minor).
class Key {
public:
    explicit Key(int tonic = 0, const std::string& mode = "major");
    int tonic() const { return tonic_; }
    const std::string& mode() const { return mode_; }
    bool minor() const { return mode_ == "minor"; }
    const std::array<int, 7>& scale() const { return minor() ? MINOR : MAJOR; }

    int off(int deg, bool raised7 = false) const;
    int pitch(int deg, int ref, bool raised7 = false) const;   // the degree in the octave whose tonic is at/under ref
    std::vector<int> chord(int root_deg, bool seventh = false, bool quartal = false) const;
    std::set<int> pcs() const;
    Key related(const std::string& kind) const;   // dominant / relative / subdominant / parallel
    std::string name() const;

private:
    int tonic_ = 0;
    std::string mode_ = "major";
};

Key parse_key(const std::string& text);   // "C minor", "f#m", "Eb", "A major" (C major when unreadable)

// (beat, duration, pitch, role); role is melody / inner / bass / chord / run. Orders like the Python tuple.
struct PNote {
    double beat = 0.0, dur = 0.0;
    int pitch = 0;
    std::string role;
    bool operator<(const PNote& o) const;
    bool operator==(const PNote& o) const;
};

struct Section {
    std::string name, key, dynamic, character;
    int bar = 0, bars = 0;
    JsonValue::Object extra;   // articulation, bitonal, polytonal, pedal_point, ending, answer, stretto, picardy, row
    std::string str(const std::string& k) const;   // a string extra, "" when absent or not a string
    JsonValue json() const;
};

// One harmony the left hand played under: (beat, span, key name, absolute pitch classes).
struct ChordSpan {
    double beat = 0.0, span = 0.0;
    std::string key;
    std::vector<int> pcs;
    bool operator<(const ChordSpan& o) const;
};

class Piece {
public:
    Piece(std::string form, Key key, double bpm, int meter = 4);
    std::string form;
    Key key;
    double bpm;
    int meter;
    std::vector<PNote> rh, lh;
    std::vector<Section> sections;
    std::vector<ChordSpan> chords;
    int bars = 0;

    void add(const std::string& hand, double beat, double dur, int pitch, const std::string& role = "melody");
    Section& section(const std::string& name, int bar, int bars, const Key& key, const std::string& dyn,
                     const std::string& character);
    JsonValue json() const;
};

// Line builders.
int near_pc(const std::vector<int>& pcs_abs, double target, int lo, int hi);
int step(const Key& key, int p, bool up);
int melody_bar(Piece& piece, const Key& key, int bar, const std::vector<int>& chord, const Cell& cell, int prev,
               double rise, PyRandom& rng, int lo = 62, int hi = 86, std::optional<int> end_on = std::nullopt,
               const std::string& role = "melody");
void bass_pattern(Piece& piece, const Key& key, double beat, double span, const std::vector<int>& chord,
                  const std::string& style, int ref = 48, std::optional<int> bass_off = std::nullopt);

// Fugue material: (beat, duration, degree or semitone offset from the tonic).
struct Entry {
    double beat = 0.0, dur = 0.0;
    int value = 0;
};
std::vector<Entry> subject(const Key& key, PyRandom& rng, int bars = 2);
std::vector<Entry> answer(const std::vector<Entry>& sub, const Key& key, const std::string& kind = "tonal");
std::vector<Entry> countersubject(const std::vector<Entry>& ans, const Key& key, PyRandom& rng);

// Twelve-tone material.
std::vector<int> tone_row(int64_t seed);
std::map<std::string, std::vector<int>> row_forms(const std::vector<int>& row);   // P0, I0, R0, RI0

Piece sonata(const Key& key, double bpm, int64_t seed = 1, const std::string& harmony = "tertian",
             const std::string& tonality = "tonal");
Piece fugue(const Key& key, double bpm, int64_t seed = 1, const std::string& answer_kind = "tonal",
            const std::string& harmony = "tertian");
Piece serial(double bpm, int64_t seed = 1, bool atonal_free = false);
Piece make(const std::string& form, const Key& key, double bpm, int64_t seed = 1,
           const std::string& harmony = "tertian", const std::string& tonality = "tonal",
           const std::string& answer_kind = "tonal");   // throws std::invalid_argument on an unknown form

}  // namespace pmg::compose::forms
