// JSON tool interface (port of pmg_dsp/api.py + pmg_dsp/voice/tools.py). See include/pmg/plugins/api.h.
#include "pmg/plugins/api.h"

#include "pmg/plugins/mood.h"
#include "pmg/plugins/paths.h"
#include "pmg/plugins/patterns.h"
#include "pmg/plugins/sf2.h"
#include "pmg/plugins/shared.h"
#include "pmg/plugins/voice.h"
#include "pmg/plugins/whisper.h"

#include <algorithm>
#include <cmath>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <functional>
#include <map>
#include <set>
#include <sstream>

namespace fs = std::filesystem;

namespace pmg::dsp::api {
namespace {

using J = JsonValue;
using Obj = JsonValue::Object;
using Arr = JsonValue::Array;

// ---------------------------------------------------------------------------------------------- args access
// const char* key on purpose: a temporary std::string argument makes GCC 13 flag the returned reference
const J& arg(const J& a, const char* k) {
    static const J null_v;
    return a.is_object() && a.has(k) ? a[k] : null_v;
}
const J& arg(const J& a, const std::string& k) = delete;
bool has_arg(const J& a, const std::string& k) { return a.is_object() && a.has(k) && !a[k].is_null(); }
std::string s_arg(const J& a, const std::string& k, const std::string& def = "") {
    const J& v = arg(a, k.c_str());
    if (v.is_null()) return def;
    if (v.is_string()) return v.as_string();
    if (v.is_number()) {
        std::ostringstream os;
        os << v.as_number();
        return os.str();
    }
    throw PluginError(k + " must be text");
}
double n_arg(const J& a, const std::string& k, double def) {
    const J& v = arg(a, k.c_str());
    if (v.is_null()) return def;
    if (v.is_number()) return v.as_number();
    if (v.is_string()) {
        try {
            size_t used = 0;
            const double d = std::stod(v.as_string(), &used);
            if (used == trim(v.as_string()).size() || used == v.as_string().size()) return d;
        } catch (const std::exception&) {
        }
    }
    throw PluginError(k + " must be a number");
}
bool b_arg(const J& a, const std::string& k, bool def) {
    const J& v = arg(a, k.c_str());
    if (v.is_null()) return def;
    if (v.is_bool()) return v.as_bool();
    if (v.is_number()) return v.as_number() != 0.0;
    if (v.is_string()) {
        const std::string s = lower(trim(v.as_string()));
        return s == "1" || s == "true" || s == "yes" || s == "on";
    }
    return def;
}
std::string stem_of(const std::string& path) { return fs::path(path).stem().string(); }

double rnd(double x, int d) {
    const double s = std::pow(10.0, d);
    return std::round(x * s) / s;
}

// ---------------------------------------------------------------------------------------------- audio
J stats(const Stereo& x, int sr) {
    double pk = 0.0, ss = 0.0;
    for (const Vec* c : {&x.l, &x.r})
        for (double v : *c) {
            pk = std::max(pk, std::fabs(v));
            ss += v * v;
        }
    const double rms = x.size() ? std::sqrt(ss / (2.0 * double(x.size()))) : 0.0;
    return J(Obj{{"seconds", rnd(double(x.size()) / sr, 3)},
                 {"peak_db", rnd(20 * std::log10(pk + 1e-12), 1)},
                 {"rms_db", rnd(20 * std::log10(rms + 1e-12), 1)}});
}
J merge(J a, const J& b) {
    for (const auto& [k, v] : b.as_object()) a.as_object_mut()[k] = v;
    return a;
}
Stereo normalize_peak(Stereo x, double ceiling = 0.98) {
    const double pk = x.peak();
    if (pk > ceiling) {
        const double g = ceiling / pk;
        for (Vec* c : {&x.l, &x.r})
            for (auto& v : *c) v *= g;
    }
    return x;
}
std::pair<Stereo, int> read_input_wav(const std::string& path) {
    auto [x, sr] = samples::read_wav(path);
    if (sr <= 0 || double(x.size()) > MAX_INPUT_S * sr)
        throw PluginError("input longer than " + std::to_string(int(MAX_INPUT_S)) + "s");
    return {std::move(x), sr};
}
Vec mono_of(const Stereo& x) {
    Vec m(x.size());
    for (size_t i = 0; i < m.size(); ++i) m[i] = 0.5 * (x.l[i] + x.r[i]);
    return m;
}
void write_text(const std::string& path, const std::string& text) {
    const std::string tmp = path + ".tmp";
    {
        std::ofstream f(tmp, std::ios::binary | std::ios::trunc);
        if (!f) throw PluginError("cannot write " + fs::path(path).filename().string());
        f << text;
    }
    std::error_code ec;
    fs::rename(tmp, path, ec);
    if (ec) throw PluginError("cannot write " + fs::path(path).filename().string());
}

// ---------------------------------------------------------------------------------------------- plugin args
std::pair<Params, std::string> plugin_params(const Plugin& pl, const J& preset, const J& params) {
    const std::string want = preset.is_string() ? preset.as_string() : "";
    const std::string name = want.empty() ? "" : pl.find_preset(want);
    const Params base = name.empty() ? pl.defaults() : pl.preset(name);
    return {pl.validate(params_from_json(params), &base), name};
}

RenderCtx make_ctx(const J& args) {
    const std::string key = trim(s_arg(args, "key", "C"));
    const bool minor = key.size() > 1 && key.back() == 'm';
    const std::string root = minor ? key.substr(0, key.size() - 1) : key;
    auto it = std::find(NOTE_NAMES.begin(), NOTE_NAMES.end(), root);
    if (it == NOTE_NAMES.end()) throw PluginError("key must be like C, F#, Am, D#m; got " + key);
    const double bpm = n_arg(args, "bpm", 120.0);
    if (!(bpm >= 20.0 && bpm <= 400.0)) throw PluginError("bpm must be 20..400");
    std::optional<int64_t> seed;
    if (has_arg(args, "seed")) seed = int64_t(n_arg(args, "seed", 0));
    return RenderCtx(bpm, int(it - NOTE_NAMES.begin()), b_arg(args, "minor", minor), seed);
}

std::vector<NoteEv> notes_from_json(const J& j) {
    if (!j.is_array()) throw PluginError("notes must be [[beat, dur_beats, pitch, velocity], ...]");
    if (j.size() > MAX_NOTES) throw PluginError("too many notes (max " + std::to_string(MAX_NOTES) + ")");
    std::vector<NoteEv> out;
    for (const auto& n : j.as_array()) {
        if (!n.is_array() || n.size() < 3) throw PluginError("each note is [beat, dur_beats, pitch, velocity]");
        for (const auto& v : n.as_array())
            if (!v.is_number()) throw PluginError("note values must be numbers");
        NoteEv e;
        e.t = n[size_t(0)].as_number();
        e.d = n[size_t(1)].as_number();
        e.pitch = int(std::lround(n[size_t(2)].as_number()));
        e.vel = n.size() > 3 ? int(std::lround(n[size_t(3)].as_number())) : 100;
        out.push_back(e);
    }
    return out;
}

std::vector<NoteEv> notes_arg(const J& args) {
    if (has_arg(args, "notes")) return notes_from_json(arg(args, "notes"));
    if (has_arg(args, "notes_file")) {
        const std::string f = safe_in(s_arg(args, "notes_file"));
        std::error_code ec;
        if (fs::file_size(f, ec) > 4'000'000) throw PluginError("notes_file too large");
        std::ifstream in(f, std::ios::binary);
        std::stringstream ss;
        ss << in.rdbuf();
        return notes_from_json(J::parse(ss.str()));
    }
    throw PluginError("give notes [[beat, dur_beats, pitch, velocity], ...] or notes_file");
}

J notes_json(const std::vector<NoteEv>& v, size_t cap = MAX_NOTES) {
    Arr a;
    for (size_t i = 0; i < std::min(cap, v.size()); ++i)
        a.push_back(J(Arr{rnd(v[i].t, 4), rnd(v[i].d, 4), v[i].pitch, v[i].vel}));
    return J(std::move(a));
}

Stereo fx_chain(Stereo x, const J& args, RenderCtx& ctx) {
    const J& fx = arg(args, "effects");
    if (fx.is_null()) return x;
    if (!fx.is_array()) throw PluginError("effects must be a list of {plugin, preset?, params?}");
    if (fx.size() > 16) throw PluginError("at most 16 effects");
    for (const auto& e : fx.as_array()) {
        const std::string name = e.is_string() ? e.as_string() : s_arg(e, "plugin");
        Plugin& p = get(name);
        if (p.kind != Kind::Effect) throw PluginError(p.name + " is not an effect");
        const auto [fp, _] = plugin_params(p, arg(e, "preset"), arg(e, "params"));
        x = static_cast<Effect&>(p).run(x, fp, ctx);
    }
    return x;
}

J write_out(const Stereo& x, int sr, const std::string& file) {
    samples::write_wav(file, normalize_peak(x), sr);
    return merge(J(Obj{{"file", file}}), stats(x, sr));
}

// ---------------------------------------------------------------------------------------------- tools
J t_list_plugins(const J&) {
    auto& R = Registry::instance();
    Arr ins, efx, gen;
    auto names = [](const std::vector<std::string>& v) {
        Arr a;
        for (const auto& s : v) a.push_back(J(s));
        return J(std::move(a));
    };
    for (auto* p : R.instruments())
        ins.push_back(J(Obj{{"name", p->name}, {"label", p->label}, {"style", p->style}, {"roles", names(p->roles)},
                            {"drums", p->drums}, {"presets", names(p->preset_names())}}));
    for (auto* p : R.effects())
        efx.push_back(J(Obj{{"name", p->name}, {"label", p->label}, {"style", p->style},
                            {"presets", names(p->preset_names())}}));
    for (auto* p : R.generators())
        gen.push_back(J(Obj{{"name", p->name}, {"label", p->label}, {"style", p->style}, {"writes", names(p->writes)},
                            {"presets", names(p->preset_names())}}));
    return J(Obj{{"instruments", J(std::move(ins))}, {"effects", J(std::move(efx))}, {"generators", J(std::move(gen))}});
}

J t_plugin_info(const J& a) { return plugin_info(get(s_arg(a, "plugin"))); }

J t_render_notes(const J& a) {
    Plugin& pl = get(s_arg(a, "plugin"));
    if (pl.kind != Kind::Instrument)
        throw PluginError(pl.name + (pl.kind == Kind::Generator ? " is a note writer; use write_pattern"
                                                                : " is an effect; use process_audio"));
    const auto [p, preset] = plugin_params(pl, arg(a, "preset"), arg(a, "params"));
    RenderCtx ctx = make_ctx(a);
    Stereo x = static_cast<Instrument&>(pl).render_notes(notes_arg(a), p, ctx);
    x = fx_chain(std::move(x), a, ctx);
    const std::string out = safe_out(s_arg(a, "out", pl.name + ".wav"), {".wav"});
    return merge(write_out(x, ctx.sr, out), J(Obj{{"plugin", pl.name}, {"preset", preset}}));
}

J t_process_audio(const J& a) {
    Plugin& pl = get(s_arg(a, "plugin"));
    if (pl.kind != Kind::Effect)
        throw PluginError(pl.name + " is not an effect; use render_notes (synths) or write_pattern (note writers)");
    const auto [p, preset] = plugin_params(pl, arg(a, "preset"), arg(a, "params"));
    const std::string src = safe_in(s_arg(a, "input"));
    auto [x, sr] = read_input_wav(src);
    RenderCtx ctx = make_ctx(a);
    ctx.sr = sr;
    const Stereo y = static_cast<Effect&>(pl).run(x, p, ctx);
    const std::string out = safe_out(s_arg(a, "out", stem_of(src) + "_" + pl.name + ".wav"), {".wav"});
    return merge(write_out(y, sr, out), J(Obj{{"plugin", pl.name}, {"preset", preset}}));
}

J t_save_preset(const J& a) {
    Plugin& pl = get(s_arg(a, "plugin"));
    const auto [p, _] = plugin_params(pl, arg(a, "base_preset"), arg(a, "params"));
    return J(Obj{{"file", Registry::instance().save_user_preset(pl.name, s_arg(a, "name"), p)}});
}

Song song_arg(const J& a) {
    const std::string key = trim(s_arg(a, "key", "C")).substr(0, 12);
    const int bars = int(n_arg(a, "bars", 4));
    if (bars < 1 || bars > MAX_BARS) throw PluginError("bars must be 1.." + std::to_string(MAX_BARS));
    const double bpm = n_arg(a, "bpm", 100);
    if (!(bpm >= 30 && bpm <= 300)) throw PluginError("bpm must be 30..300");
    std::string prog = trim(s_arg(a, "progression", "")).substr(0, 400);
    const std::string sig = s_arg(a, "sig", "4/4");
    if (!SIGS.count(sig)) {
        std::string have;
        for (const auto& [k, _] : SIGS) have += (have.empty() ? "" : ", ") + k;
        throw PluginError("sig must be one of " + have);
    }
    const auto [tonic, scale] = parse_key(key);
    if (prog.empty()) prog = scale_minor(scale) ? "i bVI bIII bVII" : "I V vi IV";
    for (const auto& [name, _] : SMITH_PROGRESSIONS)
        if (name == prog) return progression_song(prog, tonic, scale, bpm, bars, sig);
    std::vector<double> kicks;
    const J& k = arg(a, "kicks");
    if (k.is_array())
        for (size_t i = 0; i < std::min<size_t>(4096, k.size()); ++i)
            if (k[i].is_number()) kicks.push_back(k[i].as_number());
    return song_from_progression(prog, key, bpm, bars, sig, k.is_array() ? &kicks : nullptr);
}

J t_write_pattern(const J& a) {
    Plugin& g = get(has_arg(a, "generator") ? s_arg(a, "generator") : s_arg(a, "plugin"));
    if (g.kind != Kind::Generator) {
        std::string have;
        for (auto* p : Registry::instance().generators()) have += (have.empty() ? "" : ", ") + p->name;
        throw PluginError(g.name + " is not a note writer; have: " + have);
    }
    const auto [p, preset] = plugin_params(g, arg(a, "preset"), arg(a, "params"));
    const Song song = song_arg(a);
    const int64_t seed = int64_t(n_arg(a, "seed", 0));
    RenderCtx ctx(song.bpm, song.tonic, scale_minor(song.scale), seed);
    ctx.scale = song.scale;
    ctx.beats_per_bar = song.beats_per_bar;
    const auto notes = static_cast<Generator&>(g).run(song, p, ctx);
    Arr chords;
    for (size_t i = 0; i < std::min<size_t>(64, song.chords.size()); ++i) chords.push_back(J(song.chords[i].name()));
    J res(Obj{{"generator", g.name}, {"preset", preset},
              {"key", NOTE_NAMES[size_t(song.tonic)] + " " + song.scale}, {"bpm", song.bpm}, {"bars", song.bars},
              {"chords", J(std::move(chords))}, {"notes", notes_json(notes)}});
    if (has_arg(a, "synth")) {
        const std::string synth = s_arg(a, "synth");
        Obj r{{"plugin", synth}, {"notes", notes_json(notes)}, {"bpm", song.bpm},
              {"key", NOTE_NAMES[size_t(song.tonic)] + (ctx.minor ? "m" : "")}, {"seed", double(seed)},
              {"out", s_arg(a, "out", g.name + "_" + synth + ".wav")}};
        if (has_arg(a, "synth_preset")) r["preset"] = arg(a, "synth_preset");
        if (has_arg(a, "synth_params")) r["params"] = arg(a, "synth_params");
        if (has_arg(a, "effects")) r["effects"] = arg(a, "effects");
        res.as_object_mut()["render"] = t_render_notes(J(std::move(r)));
    }
    return res;
}

J t_mood_check(const J& a) {
    const std::string src = safe_in(s_arg(a, "input"));
    auto [x, sr] = read_input_wav(src);
    std::optional<double> bpm;
    if (has_arg(a, "bpm") && n_arg(a, "bpm", 0) > 0) bpm = n_arg(a, "bpm", 0);
    const std::string scale = s_arg(a, "scale", "");
    J res = arg(a, "mood").is_object() ? mood::check(x, arg(a, "mood"), sr, bpm, scale)
                                        : mood::check(x, s_arg(a, "mood", ""), sr, bpm, scale);
    res.as_object_mut()["summary"] = mood::summary(res);
    if (!b_arg(a, "features", false)) res.as_object_mut().erase("features");
    return res;
}

J t_moods(const J&) { return mood::moods_json(); }

J t_samples(const J& a) {
    if (has_arg(a, "file"))
        return J::parse(samples::add_sample(s_arg(a, "file"), s_arg(a, "name", ""), n_arg(a, "start", 0),
                                            n_arg(a, "seconds", 0), b_arg(a, "words", true))
                            .to_json());
    Arr list;
    for (const auto& m : samples::list_samples()) list.push_back(J::parse(m.to_json()));
    Obj out{{"samples", J(std::move(list))}};
    if (b_arg(a, "find", false)) {
        Arr found;
        for (const auto& f : paths::find_audio(std::nullopt, 200)) found.push_back(J(f.file));
        out["found"] = J(std::move(found));
    }
    return J(std::move(out));
}

J t_soundfonts(const J& a) {
    Arr dirs, fonts;
    for (const auto& d : paths::soundfont_dirs()) dirs.push_back(J(d));
    const auto names = sf2::font_names();
    for (const auto& n : names) fonts.push_back(J(n));
    Obj out{{"folders", J(std::move(dirs))}, {"fonts", J(std::move(fonts))}};
    if (has_arg(a, "font")) {
        const std::string want = s_arg(a, "font");
        const auto f = sf2::find_font(want);
        if (!f) {
            std::string have;
            for (const auto& n : names) have += (have.empty() ? "" : ", ") + n;
            throw PluginError("no SoundFont '" + want + "'; have: " + (have.empty() ? "none" : have));
        }
        const auto man = sf2::manifest(*f);
        Arr pr;
        for (const auto& [bank, prog, name] : f->presets()) {
            if (pr.size() >= 512) break;
            Obj o{{"bank", bank}, {"program", prog}, {"name", name}};
            auto it = man.find({bank, prog});
            if (it != man.end()) {
                if (!it->second.source.empty()) o["source"] = it->second.source;
                if (!it->second.role.empty()) o["role"] = it->second.role;
                if (!it->second.note.empty()) o["note"] = it->second.note;
            }
            pr.push_back(J(std::move(o)));
        }
        out["presets"] = J(std::move(pr));
        out["manifest"] = !man.empty();
    }
    return J(std::move(out));
}

J t_kit_bake(const J& a) {
    Plugin& pl = get("kitsmith");
    const auto [p, preset] = plugin_params(pl, arg(a, "preset"), arg(a, "params"));
    std::string nm = s_arg(a, "name", "");
    if (nm.empty()) nm = preset.empty() ? "edited_kit" : preset;
    const std::string name = paths::slug(nm, 24);
    const auto dirs = paths::soundfont_dirs();
    const fs::path d = dirs.empty() ? fs::path(paths::home()) / "soundfonts" : fs::path(dirs.front());
    std::error_code ec;
    fs::create_directories(d, ec);
    const fs::path dst = d / (name + ".sf2");
    if (fs::exists(dst, ec) && !b_arg(a, "replace", false))
        throw PluginError(dst.filename().string() + " exists; give another name or replace=true");
    const auto r = kitsmith::bake(p, dst.string(), s_arg(a, "font", ""));
    Arr groups;
    for (const auto& g : r.groups) groups.push_back(J(g));
    return J(Obj{{"file", r.out}, {"font", r.font}, {"kit", r.kit}, {"samples", double(r.samples)},
                 {"edited", double(r.edited)}, {"bytes", double(r.bytes)}, {"groups", J(std::move(groups))}});
}

// ---------------------------------------------------------------------------------------------- voice tools
const std::map<std::string, double>& grids() {
    static const std::map<std::string, double> G = {{"1/4", 1.0}, {"1/8", 0.5}, {"1/16", 0.25}, {"1/8t", 1.0 / 3},
                                                    {"1/2", 2.0}, {"off", 0.0}};
    return G;
}

std::string lyrics_arg(const J& a) {
    const J& v = arg(a, "lyrics");
    if (v.is_null()) return "";
    if (!v.is_string()) throw PluginError("lyrics must be a string");
    if (v.as_string().size() > 20000) throw PluginError("lyrics too long (20000 chars max)");
    return v.as_string();
}

J t_sing(const J& a) {
    Plugin& pl = get("voxlyra");
    const auto [p, preset] = plugin_params(pl, arg(a, "preset"), arg(a, "params"));
    RenderCtx ctx = make_ctx(a);
    ctx.lyrics = lyrics_arg(a);
    Stereo x = static_cast<Instrument&>(pl).render_notes(notes_arg(a), p, ctx);
    x = fx_chain(std::move(x), a, ctx);
    const std::string out = safe_out(s_arg(a, "out", "voxlyra_sing.wav"), {".wav"});
    return merge(write_out(x, ctx.sr, out), J(Obj{{"plugin", pl.name}, {"preset", preset}}));
}

J t_speak(const J& a) {
    const J& t = arg(a, "text");
    if (!t.is_string() || trim(t.as_string()).empty()) throw PluginError("give text to speak");
    if (t.as_string().size() > 20000) throw PluginError("text too long (20000 chars max)");
    Plugin& pl = get("voxlyra");
    const auto [p, preset] = plugin_params(pl, arg(a, "preset"), arg(a, "params"));
    RenderCtx ctx = make_ctx(a);
    Stereo x = voxlyra_speak(t.as_string(), p, ctx);
    x = fx_chain(std::move(x), a, ctx);
    const std::string out = safe_out(s_arg(a, "out", "voxlyra_speak.wav"), {".wav"});
    return merge(write_out(x, ctx.sr, out),
                 J(Obj{{"preset", preset}, {"phonemes", voice::to_arpabet(t.as_string()).substr(0, 400)}}));
}

J words_json(const std::vector<voice::TimedWord>& w, size_t cap = 400) {
    Arr a;
    for (size_t i = 0; i < std::min(cap, w.size()); ++i) a.push_back(J(Arr{w[i].text, rnd(w[i].t0, 3), rnd(w[i].t1, 3)}));
    return J(std::move(a));
}

J t_transcribe(const J& a) {
    const std::string src = safe_in(s_arg(a, "input"));
    auto [x, sr] = read_input_wav(src);
    try {
        const auto tr = whisper::transcribe(mono_of(x), sr, s_arg(a, "language", "en"));
        return J(Obj{{"text", tr.text}, {"words", words_json(tr.words, size_t(-1))}, {"model", tr.model}});
    } catch (const whisper::WhisperError& e) {
        throw PluginError(e.what());
    }
}

J melody_notes_json(const std::vector<voice::MelodyNote>& v, size_t cap = MAX_NOTES) {
    Arr a;
    for (size_t i = 0; i < std::min(cap, v.size()); ++i)
        a.push_back(J(Arr{rnd(v[i].t, 4), rnd(v[i].d, 4), v[i].pitch, v[i].vel}));
    return J(std::move(a));
}

J t_voice_to_song(const J& a) {
    Plugin& pl = get("voxlyra");
    auto [p, preset] = plugin_params(pl, arg(a, "preset"), arg(a, "params"));
    const std::string src = safe_in(s_arg(a, "input"));
    auto [x, sr] = read_input_wav(src);
    VoxSongOpts o;
    o.mode = lower(s_arg(a, "mode", "sing"));
    o.bpm = n_arg(a, "bpm", 100.0);
    o.key = s_arg(a, "key", "auto");
    o.scale = s_arg(a, "scale", "");
    o.grid = s_arg(a, "grid", "1/8");
    o.lyrics = lyrics_arg(a);
    o.language = s_arg(a, "language", "en");
    o.quantize = b_arg(a, "quantize", true);
    o.use_whisper = b_arg(a, "whisper", true);
    o.transpose = int(n_arg(a, "transpose", 0));
    o.keep_pitch = n_arg(a, "keep_pitch", 0.0);
    Obj cargs{{"key", "C"}};
    if (has_arg(a, "bpm")) cargs["bpm"] = arg(a, "bpm");
    if (has_arg(a, "seed")) cargs["seed"] = arg(a, "seed");
    RenderCtx ctx = make_ctx(J(std::move(cargs)));
    std::string stem = s_arg(a, "out", stem_of(src) + "_vox.wav");
    if (stem.size() < 4 || lower(stem.substr(stem.size() - 4)) != ".wav") throw PluginError("out must end with .wav");
    const std::string base = stem.substr(0, stem.size() - 4);
    VoxSong res = song_from_recording(x, sr, p, ctx, o);
    Obj files;
    if (res.sing) {
        const Stereo y = fx_chain(std::move(*res.sing), a, ctx);
        const std::string f = safe_out(o.mode == "both" ? base + "_sing.wav" : stem, {".wav"});
        samples::write_wav(f, normalize_peak(y), ctx.sr);
        files["sing"] = f;
        const std::string fj = safe_out(base + "_notes.json", {".json"});
        write_text(fj, J(Obj{{"bpm", ctx.bpm}, {"key", res.key}, {"lyrics", res.lyrics},
                             {"notes", melody_notes_json(res.notes)}, {"plugin", "voxlyra"}, {"preset", preset}})
                           .dump(1));
        files["notes"] = fj;
        const std::string fm = safe_out(base + ".mid", {".mid"});
        voice::write_midi(fm, res.notes, ctx.bpm, res.per_note);
        files["midi"] = fm;
    }
    if (res.talk) {
        const std::string f = safe_out(o.mode == "both" ? base + "_talk.wav" : stem, {".wav"});
        samples::write_wav(f, normalize_peak(*res.talk), ctx.sr);
        files["talk"] = f;
    }
    std::string text;
    for (const auto& w : res.words) text += (text.empty() ? "" : " ") + w.text;
    Obj o2{{"files", J(std::move(files))}, {"words", words_json(res.words)}, {"text", text},
           {"lyrics", res.sing_mode ? J(res.lyrics) : J(nullptr)}, {"key", res.sing_mode ? J(res.key) : J(nullptr)},
           {"notes", melody_notes_json(res.notes, 400)}, {"used_whisper", res.used_whisper}, {"note", res.note},
           {"preset", preset}};
    if (res.octave_shift) o2["octave_shift"] = res.octave_shift;
    if (!res.model.empty()) o2["model"] = res.model;
    return J(std::move(o2));
}

J t_voice_status(const J&) {
    Obj voices;
    for (const auto& [k, v] : voice::VOICES) voices[k] = v.label;
    const std::string prof = voice::user_profile_path();
    std::error_code ec;
    Arr presets;
    for (const auto& n : get("voxlyra").preset_names()) presets.push_back(J(n));
    return J(Obj{{"whisper", whisper::status()}, {"voices", J(std::move(voices))},
                 {"my_voice_profile", fs::is_regular_file(prof, ec) ? J(prof) : J(nullptr)},
                 {"presets", J(std::move(presets))}});
}

J t_voice_profile(const J& a) {
    const J& in = arg(a, "inputs");
    if (!in.is_object() || in.size() == 0)
        throw PluginError("inputs: {'a': 'a.wav', 'e': 'e.wav', ...} (any of a e i o u, sung 2+ seconds each)");
    std::map<char, voice::Measured> meas;
    size_t used = 0;
    for (const auto& [k, v] : in.as_object()) {
        if (used++ >= 5) break;
        const std::string key = lower(trim(k));
        const char vw = key.empty() ? '?' : key[0];
        if (std::string("aeiou").find(vw) == std::string::npos)
            throw PluginError("vowel keys are a e i o u, got '" + k + "'");
        if (!v.is_string()) throw PluginError("inputs values are wav file names");
        auto [x, sr] = read_input_wav(safe_in(v.as_string()));
        meas[vw] = voice::measure_vowel(mono_of(x), sr);
    }
    const voice::Profile prof = voice::build_profile(meas, s_arg(a, "name", "my voice"));
    const std::string path = voice::save_user(prof);
    Arr vowels;
    for (const auto& s : prof.vowels) vowels.push_back(J(s));
    return J(Obj{{"file", path}, {"fscale", prof.fscale}, {"f0_median", prof.f0_median}, {"vowels", J(std::move(vowels))},
                 {"use", "set voice=my_voice (preset 'My Voice')"}});
}

J t_add_word(const J& a) { return J(Obj{{"file", voice::add_word(s_arg(a, "word", ""), s_arg(a, "phones", ""))}}); }

using Handler = std::function<J(const J&)>;
const std::vector<std::pair<std::string, Handler>>& handlers() {
    static const std::vector<std::pair<std::string, Handler>> H = {
        {"write_pattern", t_write_pattern}, {"mood_check", t_mood_check}, {"moods", t_moods},
        {"samples", t_samples}, {"soundfonts", t_soundfonts}, {"kit_bake", t_kit_bake},
        {"list_plugins", t_list_plugins}, {"plugin_info", t_plugin_info}, {"render_notes", t_render_notes},
        {"process_audio", t_process_audio}, {"save_preset", t_save_preset}, {"sing", t_sing}, {"speak", t_speak},
        {"transcribe", t_transcribe}, {"voice_to_song", t_voice_to_song}, {"voice_status", t_voice_status},
        {"voice_profile", t_voice_profile}, {"add_word", t_add_word}};
    return H;
}

// ---------------------------------------------------------------------------------------------- schema
J S() { return J(Obj{{"type", "string"}}); }
J N() { return J(Obj{{"type", "number"}}); }
J B() { return J(Obj{{"type", "boolean"}}); }
J O() { return J(Obj{{"type", "object"}}); }
J SD(const std::string& d) { return J(Obj{{"type", "string"}, {"description", d}}); }
J ARR(J items, const std::string& d = "") {
    Obj o{{"type", "array"}, {"items", std::move(items)}};
    if (!d.empty()) o["description"] = d;
    return J(std::move(o));
}
J fn(const std::string& name, const std::string& desc, Obj props, std::vector<std::string> required = {}) {
    Obj params{{"type", "object"}, {"properties", J(std::move(props))}};
    if (!required.empty()) {
        Arr r;
        for (auto& s : required) r.push_back(J(s));
        params["required"] = J(std::move(r));
    }
    return J(Obj{{"type", "function"},
                 {"function", J(Obj{{"name", name}, {"description", desc}, {"parameters", J(std::move(params))}})}});
}

}  // namespace

// ---------------------------------------------------------------------------------------------- paths
std::string out_root() {
    const char* e = std::getenv("PMG_DSP_ROOT");
    fs::path r = (e && *e) ? fs::path(paths::expand_user(e)) : fs::path(paths::home()) / "dsp_out";
    std::error_code ec;
    fs::create_directories(r, ec);
    const fs::path c = fs::weakly_canonical(fs::absolute(r, ec), ec);
    return (ec ? r : c).string();
}

std::vector<std::string> input_roots() {
    std::vector<std::string> out = {out_root()};
    const char* e = std::getenv("PMG_DSP_INPUTS");
    if (e && *e) {
        std::stringstream ss(e);
        for (std::string part; std::getline(ss, part, ':');) {
            if (part.empty()) continue;
            std::error_code ec;
            const fs::path c = fs::weakly_canonical(fs::absolute(paths::expand_user(part), ec), ec);
            if (!ec) out.push_back(c.string());
        }
    }
    return out;
}

namespace {
bool inside(const fs::path& full, const fs::path& root) {   // full == root or below it (both canonical)
    auto r = root.begin(), f = full.begin();
    for (; r != root.end(); ++r, ++f)
        if (f == full.end() || *f != *r) return false;
    return true;
}
}  // namespace

std::string safe_out(const std::string& name_in, const std::vector<std::string>& suffixes) {
    const std::string name = trim(name_in);
    if (name.empty() || name.find('\0') != std::string::npos) throw PluginError("out: give a file name");
    const fs::path p(name);
    if (p.is_absolute() || name[0] == '~')
        throw PluginError("out must be a relative name inside the output folder (no '..', no absolute paths)");
    for (const auto& part : p)
        if (part == "..") throw PluginError("out must be a relative name inside the output folder (no '..', no absolute paths)");
    const std::string ext = lower(p.extension().string());
    if (std::find(suffixes.begin(), suffixes.end(), ext) == suffixes.end()) {
        std::string want;
        for (const auto& s : suffixes) want += (want.empty() ? "" : " or ") + s;
        throw PluginError("out must end with " + want);
    }
    const fs::path root(out_root());
    std::error_code ec;
    const fs::path full = fs::weakly_canonical(root / p, ec);   // symlinks in existing parts are resolved
    if (ec || !inside(full, root) || full == root) throw PluginError("out escapes the output folder");
    if (fs::exists(full, ec) && !fs::is_regular_file(full, ec)) throw PluginError("out exists and is not a file");
    fs::create_directories(full.parent_path(), ec);
    if (ec) throw PluginError("cannot make the folder for " + name);
    // the parent may have been a symlink created just now by someone else: check again after mkdir
    const fs::path parent = fs::weakly_canonical(full.parent_path(), ec);
    if (ec || !inside(parent, root)) throw PluginError("out escapes the output folder");
    return full.string();
}

std::string safe_in(const std::string& name) {
    const std::string s = paths::expand_user(name);
    if (s.empty() || s.find('\0') != std::string::npos)
        throw PluginError("input must be an existing .wav inside the output folder (or PMG_DSP_INPUTS)");
    const fs::path p(s);
    const auto roots = input_roots();
    std::vector<fs::path> cands;
    std::error_code ec;
    if (p.is_absolute()) cands.push_back(fs::weakly_canonical(p, ec));
    else
        for (const auto& r : roots) cands.push_back(fs::weakly_canonical(fs::path(r) / p, ec));
    for (const auto& full : cands) {
        bool ok = false;
        for (const auto& r : roots) ok = ok || inside(full, fs::path(r));
        std::error_code e2;
        if (ok && fs::is_regular_file(full, e2)) {
            if (fs::file_size(full, e2) > MAX_INPUT_BYTES) throw PluginError("input file too large");
            return full.string();
        }
    }
    throw PluginError("input must be an existing .wav inside the output folder (or PMG_DSP_INPUTS)");
}

VoxSong song_from_recording(const Stereo& x, int sr, const Params& p, RenderCtx& ctx, const VoxSongOpts& o) {
    if (double(x.size()) > MAX_RENDER_S * sr) throw PluginError("recording longer than 600 s");
    if (o.mode != "sing" && o.mode != "talk" && o.mode != "both") throw PluginError("mode: sing | talk | both");
    VoxSong res;
    const Vec m = mono_of(x);
    const voice::Analysis ana = voice::analyze(m, sr);
    if (o.use_whisper && o.lyrics.empty()) {
        try {
            auto tr = whisper::transcribe(m, sr, o.language);
            res.words = std::move(tr.words);
            res.used_whisper = true;
            res.model = tr.model;
        } catch (const whisper::WhisperError& e) {
            res.note = std::string(e.what()) + " -> melody from pitch only (scat syllables)";
        }
    }
    auto git = grids().find(o.grid);
    const double gb = git == grids().end() ? 0.5 : git->second;
    const bool q = o.quantize && gb > 0;
    ctx.bpm = o.bpm;
    if (o.mode == "sing" || o.mode == "both") {
        res.sing_mode = true;
        voice::Melody mel;
        if (!o.lyrics.empty()) {
            int want = 0;
            for (const auto& t : voice::text_syllables(o.lyrics)) want += t.kind == voice::LyricTok::SYL;
            mel = voice::melody_from_pitch(ana, o.bpm, o.key, o.scale, gb, q, o.transpose, want);
            res.lyrics = fit_lyrics(o.lyrics, mel.notes.size());
        } else if (!res.words.empty()) {
            mel = voice::melody_from_words(res.words, ana, o.bpm, o.key, o.scale, gb, q, o.transpose);
            res.lyrics = mel.lyrics;
            res.per_note = mel.per_note;
        } else {
            mel = voice::melody_from_pitch(ana, o.bpm, o.key, o.scale, gb, q, o.transpose);
        }
        if (mel.notes.empty()) throw PluginError("no singable sound found in the recording");
        if (o.fit_range && o.transpose == 0) {   // move the tune by octaves into the voice's comfortable range
            const double mid = voice::voice_def(p.s("voice")).sing_mid - 12.0 * p.i("octave");
            Vec ps;
            for (const auto& n : mel.notes) ps.push_back(n.pitch);
            res.octave_shift = 12 * int(std::lround((mid - median(ps)) / 12.0));
            if (res.octave_shift)
                for (auto& n : mel.notes) n.pitch = std::min(108, std::max(24, n.pitch + res.octave_shift));
        }
        res.notes = mel.notes;
        res.key = mel.key();
        std::vector<NoteEv> nev;
        for (const auto& n : mel.notes) nev.push_back(NoteEv{n.t, n.d, n.pitch, n.vel});
        ctx.lyrics = res.lyrics;
        res.sing = Registry::instance().instrument("voxlyra").render_notes(nev, p, ctx);
    }
    if (o.mode == "talk" || o.mode == "both") {
        if (res.words.empty())
            throw PluginError("talk mode needs words: whisper.cpp was not available or heard none" +
                              (res.note.empty() ? std::string() : " (" + res.note + ")"));
        const Params pv = Registry::instance().instrument("voxlyra").validate(p);
        const voice::VoiceCfg cfg = voice::voice_cfg(pv);
        const double base_hz = voice::voice_def(pv.s("voice")).speak_hz * std::pow(2.0, 0.5 * pv.i("octave"));
        const voice::Score sc =
            voice::speech_from_words(res.words, &ana.hz, &ana.energy, pv, base_hz, ana.dur, o.keep_pitch, ctx.rng);
        const Vec y = voice::render(sc, cfg, ctx.sr, ctx.rng, pv.f("formant"));
        Params qp = pv;
        qp["chorus"] = 0.0;
        qp["reverb"] = pv.f("reverb") * 0.6;
        res.talk = voxlyra_finish(Stereo(y, y), qp, ctx);
    }
    return res;
}

// ---------------------------------------------------------------------------------------------- public helpers
Params params_from_json(const JsonValue& j) {
    Params p;
    if (j.is_null()) return p;
    if (!j.is_object()) throw PluginError("params must be an object {name: value}");
    for (const auto& [k, v] : j.as_object()) {
        if (v.is_bool()) p[k] = Value(v.as_bool());
        else if (v.is_number()) p[k] = Value(v.as_number());
        else if (v.is_string()) p[k] = Value(v.as_string());
        else throw PluginError("param " + k + ": give a number, true/false or text");
    }
    return p;
}

JsonValue plugin_info(const Plugin& pl) {
    Arr params, roles, presets;
    for (const auto& prm : pl.params) {
        Obj d{{"name", prm.name}, {"type", prm.kind_name()}};
        const Value& dv = prm.def;
        d["default"] = dv.is_bool() ? J(dv.flag()) : dv.is_str() ? J(dv.str()) : J(dv.num());
        if (prm.kind == Param::Kind::Name || prm.kind == Param::Kind::Enum) {
            Arr opts;
            for (const auto& o : prm.kind == Param::Kind::Name ? prm.current() : prm.options) opts.push_back(J(o));
            d["options"] = J(std::move(opts));
        } else if (prm.kind == Param::Kind::Float || prm.kind == Param::Kind::Int) {
            d["min"] = prm.lo;
            d["max"] = prm.hi;
        }
        if (!prm.unit.empty()) d["unit"] = prm.unit;
        if (!prm.doc.empty()) d["doc"] = prm.doc;
        params.push_back(J(std::move(d)));
    }
    for (const auto& r : pl.roles) roles.push_back(J(r));
    for (const auto& n : pl.preset_names()) presets.push_back(J(n));
    return J(Obj{{"name", pl.name}, {"label", pl.label}, {"kind", kind_name(pl.kind)}, {"style", pl.style},
                 {"description", pl.description}, {"roles", J(std::move(roles))}, {"presets", J(std::move(presets))},
                 {"params", J(std::move(params))}});
}

std::string fit_lyrics(const std::string& lyrics, size_t n_notes) {
    static const std::set<std::string> PUNCT = {".", ",", "!", "?", ";", ":", "\n"};
    std::vector<std::string> words;
    for (const auto& w : voice::tokenize(lyrics))
        if (!PUNCT.count(w)) words.push_back(w);
    std::vector<size_t> counts;
    size_t total = 0;
    for (const auto& w : words) {
        size_t c = 1;
        if (w != "~" && w != "-" && w != "_") {
            c = 0;
            for (const auto& t : voice::text_syllables(w)) c += t.kind == voice::LyricTok::SYL;
        }
        counts.push_back(c);
        total += c;
    }
    if (!total || n_notes <= total) return lyrics;
    const size_t spare = n_notes - total;
    std::string out;
    long given = 0;
    size_t run = 0;
    for (size_t i = 0; i < words.size(); ++i) {
        run += counts[i];
        const long share = long(std::nearbyint(double(spare) * double(run) / double(total))) - given;
        given += share;
        std::string w = words[i];
        for (long k = 0; k < share; ++k) w += " ~";
        out += (out.empty() ? "" : " ") + w;
    }
    return out;
}

std::vector<std::string> tool_names() {
    std::vector<std::string> v;
    for (const auto& [k, _] : handlers()) v.push_back(k);
    return v;
}

JsonValue call(const JsonValue& request) {
    try {
        if (!request.is_object()) throw PluginError("request must be an object");
        const std::string name = request.has("tool") ? s_arg(request, "tool") : s_arg(request, "name", "");
        J args = request.has("args") ? request["args"] : request.has("arguments") ? request["arguments"] : J(Obj{});
        if (args.is_string()) {
            if (args.as_string().size() > MAX_REQUEST_BYTES) throw PluginError("request too large");
            args = J::parse(args.as_string());
        }
        if (args.is_null()) args = J(Obj{});
        if (!args.is_object()) throw PluginError("args must be an object");
        for (const auto& [k, h] : handlers())
            if (k == name) return J(Obj{{"ok", true}, {"result", h(args)}});
        std::string have;
        for (const auto& n : tool_names()) have += (have.empty() ? "" : ", ") + n;
        throw PluginError("unknown tool '" + name + "'; have: " + have);
    } catch (const PluginError& e) {
        return J(Obj{{"ok", false}, {"error", std::string("PluginError: ") + e.what()}});
    } catch (const std::exception& e) {   // bad JSON, file system, ... : reported, never fatal
        return J(Obj{{"ok", false}, {"error", std::string("Error: ") + e.what()}});
    }
}

JsonValue call(const std::string& request_json) {
    if (request_json.size() > MAX_REQUEST_BYTES)
        return J(Obj{{"ok", false}, {"error", "PluginError: request too large"}});
    try {
        return call(J::parse(request_json));
    } catch (const std::exception& e) {
        return J(Obj{{"ok", false}, {"error", std::string("Error: ") + e.what()}});
    }
}

JsonValue tools() {
    const J notes = ARR(ARR(N()), "[beat, dur_beats, midi_pitch, velocity]");
    const J fxlist = ARR(O(), "[{plugin, preset?, params?}]");
    Arr t;
    t.push_back(fn("list_plugins", "list DSP synths and effects with presets", {}));
    t.push_back(fn("plugin_info", "params (ranges/options) and presets of a plugin", {{"plugin", S()}}, {"plugin"}));
    t.push_back(fn("render_notes", "render notes with a DSP synth to a wav (optionally through DSP effects)",
                   {{"plugin", S()}, {"preset", S()}, {"params", O()}, {"notes", notes}, {"bpm", N()},
                    {"key", SD("C, F#, Am...")}, {"effects", fxlist}, {"out", SD("file name ending .wav")}},
                   {"plugin", "notes"}));
    t.push_back(fn("process_audio", "run a wav through a DSP effect (e.g. tunesmith pitch correction)",
                   {{"plugin", S()}, {"preset", S()}, {"params", O()}, {"input", S()}, {"out", S()}, {"bpm", N()},
                    {"key", S()}},
                   {"plugin", "input"}));
    t.push_back(fn("save_preset", "save params as a named user preset",
                   {{"plugin", S()}, {"name", S()}, {"base_preset", S()}, {"params", O()}}, {"plugin", "name"}));
    t.push_back(fn("write_pattern",
                   "write notes with a note writer (chordsmith, arpsmith, groovesmith, riffsmith) over a progression; "
                   "optionally render them with a synth",
                   {{"generator", S()}, {"preset", S()}, {"params", O()}, {"key", SD("C, Am, F# dorian")},
                    {"progression", SD("roman numerals (i bVI bIII bVII), chord names (Am F C G) or a named one (pop, "
                                       "soul, neo_soul, gospel, trap, latin, sad, epic, horror, funk)")},
                    {"bpm", N()}, {"bars", J(Obj{{"type", "integer"}})}, {"sig", SD("4/4, 3/4, 6/8, 5/4, 7/8")},
                    {"kicks", ARR(N(), "beats where the kick lands (groove lock)")}, {"seed", J(Obj{{"type", "integer"}})},
                    {"synth", S()}, {"synth_preset", S()}, {"synth_params", O()}, {"effects", ARR(O())}, {"out", S()}},
                   {"generator"}));
    t.push_back(fn("mood_check",
                   "check a rendered wav against a requested mood/atmosphere ('dark tense boss battle'); returns fit "
                   "0-1, pass, and what to change",
                   {{"input", S()}, {"mood", S()}, {"bpm", N()}, {"scale", S()}, {"features", B()}}, {"input", "mood"}));
    t.push_back(fn("moods", "the mood words and their target ranges", {}));
    t.push_back(fn("samples", "the sampler library; give file to import an mp3/wav from Downloads or Music",
                   {{"file", S()}, {"name", S()}, {"start", N()}, {"seconds", N()}, {"find", B()}}));
    t.push_back(fn("soundfonts", "the studio's SoundFonts; with font: its presets", {{"font", S()}}));
    t.push_back(fn("kit_bake", "save a KitSmith drum edit of a SoundFont kit as a new .sf2",
                   {{"font", S()}, {"preset", S()}, {"params", O()}, {"name", S()}, {"replace", B()}}));
    t.push_back(fn("sing",
                   "sing lyrics on notes with the VoxLyra voice synth (one syllable per note; '~' holds the vowel over "
                   "the next note, '_' rests) -> wav",
                   {{"lyrics", S()}, {"notes", notes}, {"preset", S()}, {"params", O()}, {"bpm", N()}, {"key", S()},
                    {"effects", ARR(O())}, {"out", S()}},
                   {"lyrics", "notes"}));
    t.push_back(fn("speak", "speak text with the VoxLyra voice (NPC dialogue, narration) -> wav",
                   {{"text", S()}, {"preset", S()}, {"params", O()}, {"effects", ARR(O())}, {"out", S()}}, {"text"}));
    Arr grid_enum;
    for (const auto& [g, _] : grids()) grid_enum.push_back(J(g));
    t.push_back(fn("voice_to_song",
                   "turn a voice recording (wav) into singing (mode sing) or re-voiced talking (mode talk); words come "
                   "from whisper.cpp, melody from your pitch snapped to the key; also writes notes JSON + MIDI with "
                   "lyrics",
                   {{"input", S()}, {"mode", J(Obj{{"type", "string"}, {"enum", J(Arr{"sing", "talk", "both"})}})},
                    {"preset", S()}, {"params", O()}, {"bpm", N()}, {"key", SD("auto, C, F#, Am...")},
                    {"grid", J(Obj{{"type", "string"}, {"enum", J(std::move(grid_enum))}})},
                    {"lyrics", SD("optional: sing these words on your melody")}, {"transpose", N()},
                    {"language", S()}, {"out", S()}},
                   {"input"}));
    t.push_back(fn("transcribe", "words with timestamps from a wav (whisper.cpp)", {{"input", S()}, {"language", S()}},
                   {"input"}));
    t.push_back(fn("voice_status", "whisper.cpp readiness, VoxLyra voices, presets and profile", {}));
    t.push_back(fn("voice_profile", "measure your sung vowels (a e i o u wavs) into the my_voice profile",
                   {{"inputs", J(Obj{{"type", "object"}, {"description", "{'a': 'a.wav', 'e': 'e.wav', ...}"}})},
                    {"name", S()}},
                   {"inputs"}));
    t.push_back(fn("add_word", "teach VoxLyra how to pronounce a word (ARPAbet, e.g. 'Z EH1 L D AH0')",
                   {{"word", S()}, {"phones", S()}}, {"word", "phones"}));
    return J(std::move(t));
}

}  // namespace pmg::dsp::api
