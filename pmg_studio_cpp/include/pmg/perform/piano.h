#pragma once
// The pianist (port of studio/music/perform/piano.py): a forms::Piece played as a pianist plays it, into MIDI.
// Double escapement (repeat limit), let-off (no note under LET_OFF), stretched Railsback tuning sent as a MIDI
// Tuning Standard table, touch weight, dynamics with hairpins, rubato / accel. / rit. tempo maps, legato and
// staccato, acciaccaturas, cadence trills, rolled final chords, a glissando, interior effects, pedalling.
#include <cstdint>
#include <set>
#include <string>
#include <utility>
#include <vector>

#include "pmg/compose/forms.h"
#include "pmg/json.h"

namespace pmg::perform::piano {

constexpr int TPB = 480;
constexpr int LET_OFF = 14;
constexpr int RH_CH = 0, LH_CH = 1, INTERIOR_CH = 2;
constexpr int PIANO_PROGRAM = 0;
constexpr int SPAN = 16;   // a hand covers about a tenth

double repeat_hz(const std::string& instrument);   // grand 14, upright 8 (default 14)
double touch_exp(const std::string& touch);         // light .85, normal 1, heavy 1.18 (default 1)

using Bytes = std::vector<uint8_t>;

double stretch_cents(int key);
Bytes mts_stretch(int program = 0, double amount = 1.0);   // an SMF sysex event body: F0 <len> ... F7
std::vector<Bytes> select_tuning(int ch, int program = 0);

using TempoMap = std::vector<std::pair<int, double>>;   // (beat, bpm), one entry a beat
TempoMap tempo_map(const compose::forms::Piece& piece, double base_bpm, double cx = 0.5);
double seconds_of(const TempoMap& tmap, double beat);

std::vector<compose::forms::PNote> hands_fit(const std::vector<compose::forms::PNote>& notes, int span = SPAN,
                                             int most = 5);

struct TickNote {
    int64_t tick = 0, dur = 0;
    int pitch = 0, vel = 0;
};
struct CC {
    int64_t tick = 0;
    int ctrl = 0, val = 0;
};
struct Track {
    std::string name;
    int channel = 0, program = 0;
    std::vector<TickNote> notes;
    std::vector<CC> cc;
    std::vector<std::pair<int64_t, Bytes>> sysex;
    bool rpn_tuning = false;
};
struct Performance {
    std::vector<Track> tracks;
    std::vector<std::pair<int64_t, double>> tempo;   // (tick, bpm)
    std::vector<std::string> techniques;             // sorted
    double seconds = 0.0, rubato = 0.0;
    JsonValue json() const;
};

Performance perform(const compose::forms::Piece& piece, double bpm, double cx = 0.6,
                    const std::string& touch = "normal", int64_t seed = 1, const std::string& instrument = "grand",
                    bool stretch = true);

Bytes midi_bytes(const Performance& perf);   // a format-1 SMF
// Writes midi_bytes(perf) to path (created or truncated). Throws std::runtime_error on an I/O failure.
// The caller decides which paths are allowed.
void write_midi(const std::string& path, const Performance& perf);

}  // namespace pmg::perform::piano
