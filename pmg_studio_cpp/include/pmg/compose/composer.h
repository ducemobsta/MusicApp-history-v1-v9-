#pragma once
// The studio's composer (port of studio/music/compose/composer.py): a normalised composition sheet + the genre's
// generation spec -> a multi-track score (melody, harmony, bass, comping, arpeggios, counter-lines, drums, colours,
// the orchestrator's parts), played with the genre's feel. Every random choice is drawn exactly like the Python
// original (random.Random((seed * 1_000_003) ^ crc32(salt))), so a sheet and seed give the same score.
//
// Scope of this port: compose(sheet, genre_spec, seed, loop, energy_shift, palette, humanize) without a loaded
// SoundBank (sound=None), without specialist player plans (players=None) and without the house arranger (a sheet
// with "craft") -- the paths the studio takes when it composes for the General MIDI pack. Those three inputs are
// refused with std::invalid_argument rather than silently composed differently.
#include <algorithm>
#include <functional>
#include <tuple>
#include <map>
#include <memory>
#include <optional>
#include <set>
#include <string>
#include <utility>
#include <vector>

#include "pmg/json.h"
#include "pmg/perform/drum_engine.h"
#include "pmg/perform/idioms.h"
#include "pmg/perform/score.h"
#include "pmg/pyrandom.h"
#include "pmg/studio/feel.h"
#include "pmg/studio/palette.h"

namespace pmg::compose {

class ComposerError : public std::invalid_argument {
public:
    using std::invalid_argument::invalid_argument;
};

// The composer's constant tables (embedded JSON from composer.py; dicts as ordered [key, value] pair lists).
const JsonValue& tables();
const JsonValue& table(const char* name);
const JsonValue* od_get(const JsonValue& od, const std::string& key);   // ordered-dict lookup (string key)
const JsonValue* od_get(const JsonValue& od, double key);               // (numeric key)
const JsonValue::Array& od_items(const JsonValue& od);                  // [[key, value], ...]

// A chord degree as the sheet writes it: a scale degree, or a colour chord's name ("bVI", "V/V", ...).
struct Degree {
    int d = 0;
    std::string spec;   // empty: a scale degree
    bool is_spec() const { return !spec.empty(); }
    bool operator==(const Degree& o) const { return d == o.d && spec == o.spec; }
    bool operator!=(const Degree& o) const { return !(*this == o); }
};

struct Chord {
    int degree = 0;
    int root = 0;                 // semitones above the tonic
    std::vector<int> tones;       // semitones above the tonic, root first
    std::set<int> pcs;            // pitch classes
    std::vector<int> cscale;      // the 7 scale steps over this chord
    std::optional<std::string> spec;
    double start = 0.0, end = 0.0;
    bool has_pc(int pc) const { return pcs.count(((pc % 12) + 12) % 12) != 0; }
};

using Note = perform::Note;   // (beat, beats, pitch, velocity): orders like the Python tuple

struct CC { long long tick; int cc; int value; };
struct PB { long long tick; int value; };

struct Part {
    std::string name;
    std::optional<int> channel;
    int program = 0, bank = 0;
    std::vector<Note> notes;
    std::vector<CC> cc;
    std::vector<PB> pb;
    bool kit = false, brush = false;
};

struct Section {
    std::string name;
    int bars = 0, energy = 0, start = 0, occ = 0;
    std::string melody;
    std::optional<std::pair<int, int>> ramp;
    JsonValue marks;   // lead / instrumental / solo / stripped / hopeful / final, when the sheet sets them
};

// a melody line element: (beat, length, degree) with nullopt for a rest
struct MNote {
    double t, d;
    std::optional<int> g;
};

struct ComposeOptions {
    long long seed = 1;
    bool loop = true;
    int energy_shift = 0;
    bool palette = true;
    bool humanize = true;
};

class Composer;

// The orchestrator (port of music/compose/orchestrator.py): the genre's ensemble parts after the core band and the
// colours, up to the 14 melodic MIDI channels, as many as the piece's complexity asks for.
namespace orch {
struct SlotDef {
    std::string name, func;
    studio::palette::Weighted kinds;
    int lo, hi, e;
    double pan;
    int rev;
    double db;
    std::string kind;   // chords / line / pad / arp: how the fingering agent treats it
};
const std::vector<SlotDef>& slots();          // ENSEMBLE order
const SlotDef* slot(const std::string& name);
constexpr int MAX_MELODIC = 14;
int melodic_parts(const Composer& c);
JsonValue orchestrate(Composer& c);           // -> the report {"budget", "core", "added", ["full"], "total"}
}  // namespace orch

class Composer {
public:
    Composer(const JsonValue& sheet, const JsonValue& gs, const ComposeOptions& opt);
    ~Composer();

    JsonValue run();

    // stage access for the parity harness: run the pipeline up to (and including) `stage`, then dump the state
    JsonValue run_until(const std::string& stage);
    JsonValue state_json() const;

    // -- helpers (public: the orchestrator and the colour parts call them) --
    Part& part(const std::string& role, int program, std::optional<int> channel = std::nullopt, int bank = 0);
    std::optional<studio::palette::Pick> pick(const std::string& role);
    std::pair<int, int> voice(const std::string& role);
    int program(const std::string& role);
    bool keys_comp() const;
    void add(const std::string& role, double beat, double dur, int pitch, int vel);
    const Section& section_at(double beat) const;
    Section& section_at_mut(double beat);
    int energy_at(double beat) const;
    const Chord& chord_at(double beat) const;
    bool trap_bass() const;
    long long groove(double beat) const;

    // harmony
    Chord make_chord(const Degree& degree, std::optional<Degree> next = std::nullopt) const;
    Chord colour_chord(const std::string& spec) const;
    std::vector<Degree> section_progression(const Section& s, const std::vector<Degree>& prog) const;
    void plan_harmony();
    std::vector<int> voicing(const Chord& c, int lo, int hi, const std::vector<int>* prev, int voices) const;
    std::optional<std::string> voicing_style(const std::string& role) const;
    std::vector<std::pair<std::string, int>> chord_colours(const Chord& c) const;
    std::vector<int> styled_voicing(const Chord& c, const std::string& style, int lo, int hi,
                                    const std::vector<int>* prev, int energy = 3) const;

    // melody
    std::pair<std::vector<MNote>, int> motif() const;
    int cadence_target(double beat, const std::string& kind) const;
    std::vector<MNote> section_line(const Section& s, const std::vector<MNote>& M, int L) const;
    struct Realized { double b, d; int p; };
    std::vector<Realized> realize(const std::vector<MNote>& line, double base_beat, int lo, int hi, int anchor,
                                  std::optional<int>& prev) const;
    void compose_melody();
    void compose_pad();
    int bass_bottom() const;
    int bass_floor() const;
    int bass_root(int degree_st) const;
    std::optional<std::vector<std::tuple<double, double, char>>> kick_hits(const Chord& ch) const;
    void compose_bass();
    void compose_comp();
    void compose_arp();
    void compose_synth_arp();
    void compose_counter();
    void compose_drums();
    void compose_sub();
    std::vector<std::pair<double, int>> boundaries_up() const;   // (beat, section index)
    void compose_fx();
    void compose_hits() {}
    // colours (composer.py compose_colours and the parts it calls)
    bool mark(const Section& s, const char* k) const { return s.marks.is_object() && s.marks.has(k); }
    std::vector<std::pair<double, double>> lead_gaps(double min_len = 1.5) const;
    void compose_colours();
    void compose_brass();
    void compose_guitars();
    void compose_glock();
    void compose_skank();
    void compose_harmony();
    void drag_bass();
    void compose_warble_sub();
    void compose_bells();
    std::vector<int> section_battles() const;
    std::vector<std::tuple<double, double, int>> wail(int bar, int k, const std::string& who, PyRandom& r, int lift = 0) const;
    void compose_duel();
    void compose_string_chops();
    void compose_string_riff();
    void compose_horns();
    void compose_pad2();
    void compose_chops();
    void compose_march();
    void compose_trap_hats();
    void compose_room(const std::string& role, int pitch, int vel);
    void section_leads();
    void apply_structure();
    // performance and endings (composer.py perform .. run)
    std::pair<const perform::idioms::Profile*, std::optional<std::pair<int, int>>> instrument_of(const std::string& role) const;
    void perform();
    std::vector<Note> vary_bar(const std::vector<Note>& ns, int bar, const std::string& kind) const;
    void vary_repeats();
    void ep_floor();
    void choke_backbeat();
    void make_playable();
    void plan_stops();
    void apply_stops();
    void modulate_final_chorus();
    void finish();
    std::vector<std::pair<std::string, std::string>> reclaim();
    std::vector<PB> bend_ticks(std::vector<studio::TickNote> notes, const std::string& style) const;
    std::vector<CC> room_expression() const;
    std::optional<std::pair<int, int>> reference_voice(const std::string& role);
    JsonValue band_report() const;
    JsonValue fingering = JsonValue(JsonValue::Object{});
    std::map<std::string, double> player_trim;
    std::vector<std::pair<std::string, int>> varied, choked;   // the user's sample pads need a loaded SoundBank: nothing to do without one
    void hit(const std::string& voice, double beat, int vel, int bar);
    void fill(int bar, int start_step, int e, const std::string& style);
    void brush_bar(int bar, const std::vector<std::pair<std::string, std::string>>& pat, int e, std::optional<int> fill);
    int phase_of(const Section& s) const;
    std::vector<std::pair<double, int>> phase_starts() const;
    bool colour_on(const std::string& colour, const Section& s, int e) const;
    bool has_colour(const std::string& c) const { return std::find(colours.begin(), colours.end(), c) != colours.end(); }
    std::optional<std::pair<int, int>> colour_voice(const std::string& key, std::optional<int> def = std::nullopt) const;
    Part* colour_part(const std::string& role, const std::string& key);
    bool has_room(const std::string& role);

    // state
    JsonValue sheet, gs;
    long long seed;
    bool loop;
    std::string genre, family, mode, group, complexity, drum_style;
    int tonic = 0, bpm = 0;
    std::vector<int> scale;
    bool sevenths = false, cx_explicit = false, modern = false, swing16 = false, sings = false;
    double cx = 0.5, swing = 0.0;
    std::optional<std::set<std::string>> allowed_roles;
    std::map<std::string, std::pair<int, int>> forced;
    std::optional<int> forced_kit;
    std::optional<std::string> kit_name;
    std::map<std::string, JsonValue> contract;   // part -> {bank, program, name, kind}
    std::optional<std::string> drum_family;
    std::unique_ptr<perform::drums::DrumPlan> drum_plan;
    std::map<int, JsonValue> drum_groove;
    std::vector<Section> sections;
    int total_bars = 0;
    double end_beat = 0.0;
    std::map<std::string, Part> parts;
    std::vector<std::string> part_order;   // creation order (Python dict order)
    std::vector<Chord> chords;
    std::vector<std::tuple<double, double, std::string>> stops;
    std::optional<double> modulated_from;
    std::vector<std::string> colours;
    std::map<std::string, std::string> bend;
    std::map<std::string, double> drag;
    std::map<std::string, std::pair<double, double>> tremolo;
    std::set<double> battle;
    JsonValue production;
    std::vector<std::string> dropped;
    std::vector<std::pair<std::string, JsonValue>> ensemble;   // slot -> {kind, preset, bank, program, func}
    JsonValue orch_report;
    bool in_ensemble(const std::string& r) const {
        for (const auto& e : ensemble)
            if (e.first == r) return true;
        return false;
    }
    void remove_part(const std::string& role) {
        parts.erase(role);
        part_order.erase(std::remove(part_order.begin(), part_order.end(), role), part_order.end());
    }
    std::set<int> pcs_at(double beat) const;
    std::unique_ptr<studio::palette::Palette> pal;
    std::map<std::string, std::optional<studio::palette::Pick>> picks;
    std::vector<std::string> pick_order;
    std::unique_ptr<studio::Feel> feel;
    // set by compose_melody
    int anchor = 0;
    std::vector<MNote> motif_notes;
    int motif_bars = 1;
    std::vector<std::tuple<double, double, int>> lead_rest;   // (start, end, section index)

private:
    void period_cadences(const Section& s, std::vector<std::tuple<double, double, Degree>>& slots) const;
    std::vector<std::string> stages_;
};

// compose(): checks the sheet like the original (ComposerError when a field is missing).
JsonValue compose(const JsonValue& sheet, const JsonValue& genre_spec, const ComposeOptions& opt);

// MIDI for a score (composer.write_score + render.write_midi, byte for byte): passes=2 writes the piece twice back
// to back (a loop whose reverb wraps into its own start); tail_s keeps the file running after the last bar.
// Throws ComposerError on a malformed score or one whose MIDI would pass 8 MB.
std::string score_midi(const JsonValue& score, int passes = 1, double tail_s = 0.0);

// PMG_DataCenter (pmg.DataCenter): found by its marker file pmg_paths.json (schema pmg.paths/1) at or above a
// folder; genre specs are read from its generation_spec layout entry (relative, no '..').
class DataCenter {
public:
    static DataCenter find(const std::string& start);
    JsonValue genre_spec(const std::string& genre) const;
    std::vector<std::string> genres() const;
    const std::string& root() const { return root_; }

private:
    std::string root_, spec_dir_;
};

}  // namespace pmg::compose
