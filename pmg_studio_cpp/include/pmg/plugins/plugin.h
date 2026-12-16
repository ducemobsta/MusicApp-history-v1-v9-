#pragma once
// Plugin framework (port of pmg_dsp/base.py and pmg_dsp/__init__.py): typed parameters, validation, presets,
// note rendering, the registry and the alias table. Nothing a score, a preset file or a request carries is run
// as code: every value is checked against its parameter's type, range and choices.
#include "pmg/plugins/dspcore.h"

#include <memory>
#include <optional>
#include <stdexcept>
#include <string>
#include <utility>
#include <vector>

namespace pmg::dsp {

constexpr double MAX_NOTE_S = 30.0;      // longest single note a voice renders
constexpr double MAX_RENDER_S = 600.0;   // longest buffer render_notes allocates
constexpr size_t MAX_NOTES = 20000;      // note lists from a model or a file are capped

// Bad plugin name / parameter / preset; the message is written for a person or a tool-calling model.
class PluginError : public std::runtime_error {
public:
    using std::runtime_error::runtime_error;
};

// A parameter value: a number (float and int params), a flag (bool) or text (enum and name params).
// Explicit constructors on purpose: a string literal must never decay to bool.
class Value {
public:
    enum class Type { Num, Bool, Str };
    Value() : t_(Type::Num) {}
    Value(double v) : t_(Type::Num), n_(v) {}
    Value(int v) : t_(Type::Num), n_(double(v)) {}
    Value(long v) : t_(Type::Num), n_(double(v)) {}
    Value(bool v) : t_(Type::Bool), b_(v) {}
    Value(const char* s) : t_(Type::Str), s_(s ? s : "") {}
    Value(std::string s) : t_(Type::Str), s_(std::move(s)) {}
    Type type() const { return t_; }
    bool is_num() const { return t_ == Type::Num; }
    bool is_bool() const { return t_ == Type::Bool; }
    bool is_str() const { return t_ == Type::Str; }
    double num() const { return t_ == Type::Num ? n_ : (t_ == Type::Bool ? (b_ ? 1.0 : 0.0) : 0.0); }
    bool flag() const { return t_ == Type::Bool ? b_ : (t_ == Type::Num ? n_ != 0.0 : !s_.empty()); }
    const std::string& str() const { return s_; }
    std::string repr() const;                       // for messages and JSON-ish dumps
    bool operator==(const Value& o) const;
    bool operator!=(const Value& o) const { return !(*this == o); }
private:
    Type t_;
    double n_ = 0.0;
    bool b_ = false;
    std::string s_;
};

// A full or partial parameter set. Full sets come from Plugin::validate().
class Params : public std::map<std::string, Value> {
public:
    using std::map<std::string, Value>::map;
    double f(const std::string& k) const;           // float / int
    int i(const std::string& k) const;              // int (rounded)
    bool b(const std::string& k) const;             // bool
    const std::string& s(const std::string& k) const;  // enum / name
    double f(const std::string& k, double def) const;
    bool has(const std::string& k) const { return count(k) > 0; }
};

struct Param {
    enum class Kind { Float, Int, Enum, Bool, Name };
    std::string name;
    Kind kind = Kind::Float;
    Value def;
    double lo = 0.0, hi = 1.0;
    std::vector<std::string> options;               // enum
    std::string unit, label, doc;
    bool log = false;
    std::function<std::vector<std::string>()> choices;  // name: what exists right now (samples, fonts...)

    Value coerce(const Value& v) const;             // throws PluginError
    double norm(const Value& v) const;              // 0..1 for a knob
    bool bipolar() const { return (kind == Kind::Float || kind == Kind::Int) && lo < 0 && 0 < hi; }
    std::string fmt(const Value& v) const;
    std::vector<std::string> current() const;       // a name param's choices now
    std::string kind_name() const;
};

// Parameter builders, in the order the Python Param(name, kind, default, lo, hi, ...) took them.
Param P_float(const std::string& name, double def, double lo, double hi, const std::string& unit = "",
              const std::string& label = "", bool log = false, const std::string& doc = "");
Param P_int(const std::string& name, int def, int lo, int hi, const std::string& label = "",
            const std::string& doc = "");
Param P_enum(const std::string& name, const std::string& def, std::vector<std::string> options,
             const std::string& label = "", const std::string& doc = "");
Param P_bool(const std::string& name, bool def, const std::string& label = "", const std::string& doc = "");
Param P_name(const std::string& name, std::function<std::vector<std::string>()> choices,
             const std::string& label = "", const std::string& doc = "");

struct RenderCtx {
    int sr = SR;
    double bpm = 120.0;
    int tonic = 0;
    bool minor = false;
    std::optional<int64_t> seed;
    double t0 = 0.0;                 // seconds from song start of buffer sample 0 (host-synced effects)
    std::string scale;               // the song's scale when the host knows it; "" = major / minor
    double beats_per_bar = 4.0;
    std::string lyrics;              // words a singing instrument (VoxLyra) puts on the notes; "" = none
    Rng rng;

    RenderCtx() : rng(Rng::entropy()) {}
    RenderCtx(double bpm_, int tonic_ = 0, bool minor_ = false, std::optional<int64_t> seed_ = std::nullopt,
              double t0_ = 0.0);
    void reseed(std::optional<int64_t> s);          // rng from the seed (entropy when none)
    double spb() const { return 60.0 / bpm; }
    std::string scale_name() const;
};

// A note in beats: [beat, dur_beats, pitch, velocity]
struct NoteEv {
    double t = 0.0, d = 0.25;
    int pitch = 60, vel = 100;
};
std::vector<NoteEv> clean_notes(const std::vector<NoteEv>& notes);   // clamps; throws past MAX_NOTES / non-finite

enum class Kind { Instrument, Effect, Generator, Meter };
std::string kind_name(Kind k);

using Preset = std::pair<std::string, Params>;      // name -> partial values (insertion order kept)

class Plugin {
public:
    std::string name, label, style, description;
    Kind kind = Kind::Instrument;
    std::vector<std::string> roles;
    std::vector<Param> params;
    std::vector<Preset> presets;
    bool drums = false;              // plays General MIDI drum keys, not pitches
    bool pitched = true;             // false: the output is not the note's pitch (drums, chops)
    std::vector<std::string> unpitched_presets;

    virtual ~Plugin() = default;
    void finalize();                 // after params are set: builds the lookup, checks names are unique
    const Param* param(const std::string& n) const;
    Params defaults() const;
    // values: partial; base: start from (default: defaults()); strict: an unknown param name is an error;
    // exists (default: strict): a name param's file must be there
    Params validate(const Params& values, const Params* base = nullptr, bool strict = true,
                    std::optional<bool> exists = std::nullopt) const;
    virtual std::vector<std::string> preset_names() const;
    virtual std::string find_preset(const std::string& name) const;   // exact (case-insensitive), then substring
    virtual Params preset(const std::string& name) const;             // validated full set
    void set_preset(const std::string& name, const Params& full); // add or replace (user presets)
    virtual std::string status(const Params&) const { return ""; }
    static std::string params_hash(const Params& p);

private:
    std::map<std::string, size_t> pmap_;
};

class Instrument : public Plugin {
public:
    Instrument() { kind = Kind::Instrument; }
    virtual double release_s(const Params& p) const;              // a_r, amp_r, release, else 0.3
    virtual Stereo voice(int pitch, double dur, int vel, const Params& p, RenderCtx& ctx) const = 0;
    virtual Stereo post(Stereo x, const Params&, RenderCtx&) const { return x; }
    // notes in beats -> stereo at ctx.sr; n: output length (default: the last note's end + release + 0.5 s)
    virtual Stereo render_notes(const std::vector<NoteEv>& notes, const Params& params, RenderCtx& ctx,
                                std::optional<size_t> n = std::nullopt) const;
};

// One sounding note of a mono phrase, in seconds: (t_on, t_off, pitch, vel, legato)
struct PhraseNote {
    double on = 0.0, off = 0.0;
    int pitch = 60, vel = 100;
    bool legato = false;
};
using Phrase = std::vector<PhraseNote>;
std::vector<Phrase> mono_phrases(const std::vector<NoteEv>& notes, double spb, double gap = 0.03,
                                 const std::string& priority = "high");
// a phrase's pitch per sample (MIDI as double) and the sample offset where each note starts
Vec pitch_line(const Phrase& ph, int sr, double glide_s, size_t n, std::vector<size_t>* starts = nullptr);

// One voice with glide (a bass, a lead, a talk box): each legato run renders as one continuous sound.
class MonoInstrument : public Instrument {
public:
    std::string priority = "high";
    virtual double glide_s(const Params& p) const { return p.f("glide", 0.0); }
    virtual Stereo phrase(const Phrase& ph, const Params& p, RenderCtx& ctx) const = 0;
    Stereo voice(int pitch, double dur, int vel, const Params& p, RenderCtx& ctx) const override;
    Stereo render_notes(const std::vector<NoteEv>& notes, const Params& params, RenderCtx& ctx,
                        std::optional<size_t> n = std::nullopt) const override;
};

class Effect : public Plugin {
public:
    Effect() { kind = Kind::Effect; }
    virtual Stereo process(const Stereo& x, const Params& p, RenderCtx& ctx) const = 0;
    Stereo run(const Stereo& x, const Params& params, RenderCtx& ctx) const;   // validates, sanitizes
};

struct Song;   // pmg/plugins/patterns.h

// A note writer: reads a song's harmony and writes notes for a part (chords, arpeggios, bass, riffs).
class Generator : public Plugin {
public:
    Generator() { kind = Kind::Generator; }
    std::vector<std::string> writes;   // part roles it writes for
    virtual std::vector<NoteEv> make(const Song& song, const Params& p, RenderCtx& ctx) const = 0;
    std::vector<NoteEv> run(const Song& song, const Params& params, RenderCtx& ctx) const;  // clipped, sorted
};

// ------------------------------------------------------------------------------------------------ registry
class Registry {
public:
    static Registry& instance();                    // built on first use, in the original ALL order
    Plugin& get(const std::string& name);           // aliases resolved; throws PluginError
    Plugin* find(const std::string& name);          // nullptr when unknown
    Instrument& instrument(const std::string& name);
    Effect& effect(const std::string& name);
    Generator& generator(const std::string& name);
    std::vector<Plugin*> all();
    std::vector<Instrument*> instruments();
    std::vector<Effect*> effects();
    std::vector<Generator*> generators();
    const std::map<std::string, std::string>& aliases() const { return aliases_; }

    // user presets: JSON files under presets_dir()/<plugin>/ (validated data, never code)
    std::string save_user_preset(const std::string& plugin, const std::string& name, const Params& params);
    int load_user_presets();

private:
    Registry();
    void add(std::unique_ptr<Plugin> p);
    std::vector<std::unique_ptr<Plugin>> order_;
    std::map<std::string, Plugin*> by_name_;
    std::map<std::string, std::string> aliases_;
};

inline Plugin& get(const std::string& name) { return Registry::instance().get(name); }
std::string presets_dir();                          // $PMG_DSP_PRESETS or <studio home>/dsp_presets
std::string safe_preset_name(const std::string& name);

std::string lower(std::string s);
std::string trim(const std::string& s);

}  // namespace pmg::dsp
