#pragma once
// Score types shared by the composer and the performers (the Python studio's note tuples and composer.Chord).
#include <optional>
#include <set>
#include <string>
#include <tuple>
#include <vector>

namespace pmg::perform {

constexpr int TPB = 480;   // ticks per beat (render.TPB)

// A note: (beat, duration in beats, MIDI pitch, velocity). Orders like the Python tuple.
struct Note {
    double beat = 0.0, dur = 0.0;
    int pitch = 0, vel = 0;
    bool operator<(const Note& o) const { return std::tie(beat, dur, pitch, vel) < std::tie(o.beat, o.dur, o.pitch, o.vel); }
    bool operator==(const Note& o) const { return beat == o.beat && dur == o.dur && pitch == o.pitch && vel == o.vel; }
};

// A line before velocities are set: (beat, duration, pitch).
struct LineNote {
    double beat = 0.0, dur = 0.0;
    int pitch = 0;
};

// composer.Chord: root and tones are semitones above the tonic (tones ascending, root first); pcs are absolute.
struct Chord {
    int degree = 0, root = 0;
    std::vector<int> tones;
    std::set<int> pcs;
    std::vector<int> cscale;   // the 7 scale steps to use over this chord
    double start = 0.0, end = 0.0;
    Chord() = default;
    Chord(int degree_, int root_, std::vector<int> tones_, std::vector<int> cscale_, int tonic)
        : degree(degree_), root(root_), tones(std::move(tones_)), cscale(std::move(cscale_)) {
        for (int t : tones) pcs.insert(((tonic + t) % 12 + 12) % 12);
    }
};

// What a performer asks of the composer: the chord sounding at a beat, the key, the genre family, the end.
class ChordSource {
public:
    virtual ~ChordSource() = default;
    virtual const Chord& chord_at(double beat) const = 0;
    virtual int tonic() const = 0;
    virtual std::string family() const { return "pop"; }
    virtual std::optional<double> end_beat() const { return std::nullopt; }
};

// Python's % on ints: always in [0, m) for m > 0.
inline int pymod(int a, int m) { return ((a % m) + m) % m; }

}  // namespace pmg::perform
