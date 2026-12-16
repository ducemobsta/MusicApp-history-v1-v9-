// Command line for the PMG DSP plugins, headless (port of pmg_dsp/__main__.py + pmg_dsp/voice/cli.py).
//
//   pmg_dsp list
//   pmg_dsp info sylph
//   pmg_dsp schema                                   # OpenAI-style tool list for the model
//   pmg_dsp call '{"tool":"render_notes","args":{"plugin":"nebula","preset":"Arp","notes":[[0,4,60,100]]}}'
//   pmg_dsp call -                                   # one JSON request per stdin line -> one JSON reply per line
//   pmg_dsp demo sylph --preset "Trance Lead" --out demo.wav
//   pmg_dsp pattern groovesmith --preset "Space Funk" --key Fm --progression "i bVI iv V" --synth subforge
//   pmg_dsp mood render.wav "dark tense boss battle" --bpm 150
//   pmg_dsp samples [--find] [--add FILE --name NAME]
//   pmg_dsp soundfonts [--font NAME]
//   pmg_dsp kit-bake --font producer_drums_gm --preset "808 Tuned Low" --name my_kit
// VoxLyra (you type real file paths here; the model-facing JSON tools keep the sandbox rules):
//   pmg_dsp speak "Welcome, traveller!" --preset "Game NPC" --out npc.wav
//   pmg_dsp sing "twin-kle twin-kle lit-tle star" --melody "C4 C4 G4 G4 A4 A4 G4:2" --bpm 96 --out star.wav
//   pmg_dsp listen my_take.wav --mode sing --bpm 100 --key auto --out my_song.wav      (whisper.cpp)
//   pmg_dsp transcribe my_take.wav
//   pmg_dsp profile ./my_vowels/                     (a.wav e.wav i.wav o.wav u.wav -> voice=my_voice)
//   pmg_dsp whisper | phonemes "Zorbax attacks" | lexicon Zorbax "Z AO1 R B AE0 K S"
// Files of the JSON tools go to $PMG_DSP_ROOT (default <studio home>/dsp_out); names are relative to it.
#include "pmg/plugins/all.h"
#include "pmg/plugins/api.h"
#include "pmg/plugins/paths.h"
#include "pmg/plugins/shared.h"
#include "pmg/plugins/voice.h"
#include "pmg/plugins/whisper.h"

#include <filesystem>
#include <fstream>
#include <iostream>
#include <map>
#include <regex>
#include <set>
#include <sstream>
#include <string>
#include <vector>

namespace fs = std::filesystem;
using namespace pmg;
using namespace pmg::dsp;
using J = JsonValue;
using Obj = JsonValue::Object;
using Arr = JsonValue::Array;

namespace {

struct Args {
    std::vector<std::string> pos;
    std::map<std::string, std::string> opt;
    std::vector<std::string> sets;   // --set k=v (repeatable)
    std::set<std::string> flags;
    std::string get(const std::string& k, const std::string& def = "") const {
        auto it = opt.find(k);
        return it == opt.end() ? def : it->second;
    }
    double num(const std::string& k, double def) const {
        auto it = opt.find(k);
        if (it == opt.end()) return def;
        try {
            return std::stod(it->second);
        } catch (const std::exception&) {
            throw PluginError("--" + k + " must be a number");
        }
    }
    bool flag(const std::string& k) const { return flags.count(k) > 0; }
};

const std::set<std::string> FLAGS = {"find", "no-whisper", "json", "features"};

Args parse(int argc, char** argv, int from) {
    Args a;
    for (int i = from; i < argc; ++i) {
        const std::string s = argv[i];
        if (s.size() > 2 && s.rfind("--", 0) == 0) {
            const std::string k = s.substr(2);
            if (FLAGS.count(k)) {
                a.flags.insert(k);
                continue;
            }
            if (i + 1 >= argc) throw PluginError("--" + k + " needs a value");
            if (k == "set") a.sets.push_back(argv[++i]);
            else a.opt[k] = argv[++i];
        } else {
            a.pos.push_back(s);
        }
    }
    return a;
}

void print(const J& j) { std::cout << j.dump(1) << "\n"; }
int reply(const J& res) {
    print(res);
    return res["ok"].as_bool() ? 0 : 1;
}
const std::string& need(const Args& a, size_t i, const char* what) {
    if (a.pos.size() <= i) throw PluginError(std::string("give ") + what);
    return a.pos[i];
}

const std::map<std::string, std::string> DEMO = {
    {"lead", "[[0,0.5,72,100],[0.5,0.5,74,90],[1,1,76,105],[2,0.5,79,95],[2.5,0.5,76,90],[3,1,74,100]]"},
    {"bass", "[[0,1.5,36,110],[1.5,0.5,36,90],[2,1.5,41,110],[3.5,0.5,43,95]]"},
    {"chords", "[[0,2,60,90],[0,2,64,85],[0,2,67,85],[2,2,62,90],[2,2,65,85],[2,2,69,85]]"}};

// 'C4 D4 E4:2 R F#4:0.5' -> notes (':n' = beats, R = rest)
std::vector<NoteEv> parse_melody(const std::string& s) {
    static const std::regex re("^([A-Ga-g])([#b]?)(-?\\d)(?::([\\d.]+))?$");
    std::vector<NoteEv> out;
    double beat = 0.0;
    std::istringstream is(s);
    for (std::string tok; is >> tok;) {
        if (std::toupper(static_cast<unsigned char>(tok[0])) == 'R') {
            const size_t c = tok.find(':');
            beat += c == std::string::npos ? 1.0 : std::stod(tok.substr(c + 1));
            continue;
        }
        std::smatch m;
        if (!std::regex_match(tok, m, re)) throw PluginError("bad note '" + tok + "' (use like C4, F#3:2, Bb4:0.5, R)");
        int pc = int(std::string("C D EF G A B").find(char(std::toupper(static_cast<unsigned char>(m[1].str()[0])))));
        pc += m[2] == "#" ? 1 : m[2] == "b" ? -1 : 0;
        const double d = m[4].matched ? std::stod(m[4]) : 1.0;
        out.push_back(NoteEv{beat, d * 0.95, 12 * (std::stoi(m[3]) + 1) + pc, 100});
        beat += d;
    }
    return out;
}

Params vox_params(const std::string& preset, const std::vector<std::string>& sets) {
    Plugin& pl = get("voxlyra");
    const Params base = preset.empty() ? pl.defaults() : pl.preset(pl.find_preset(preset));
    Params vals;
    for (const auto& s : sets) {
        const size_t eq = s.find('=');
        if (eq == std::string::npos) throw PluginError("--set wants param=value, got " + s);
        vals[trim(s.substr(0, eq))] = Value(trim(s.substr(eq + 1)));
    }
    return pl.validate(vals, &base);
}

std::string write_user_wav(const std::string& path_in, const Stereo& x, int sr) {
    const fs::path p = paths::expand_user(path_in);
    if (lower(p.extension().string()) != ".wav") throw PluginError("--out must end with .wav");
    std::error_code ec;
    if (p.has_parent_path()) fs::create_directories(p.parent_path(), ec);
    Stereo y = x;
    const double pk = y.peak();
    if (pk > 0.98)
        for (Vec* c : {&y.l, &y.r})
            for (auto& v : *c) v *= 0.98 / pk;
    samples::write_wav(p.string(), y, sr);
    return p.string();
}

// Builds an object field by field. GCC 13 reports false -Wmaybe-uninitialized /
// -Warray-bounds on nested JsonValue initializer lists, so voice_cmd avoids them.
class ObjB {
public:
    ObjB& set(const char* k, J v) {
        o_[k] = std::move(v);
        return *this;
    }
    J done() { return J(std::move(o_)); }

private:
    Obj o_;
};

J melody_json(const std::vector<voice::MelodyNote>& v) {
    Arr a;
    for (const auto& n : v) {
        Arr row;
        row.emplace_back(n.t);
        row.emplace_back(n.d);
        row.emplace_back(n.pitch);
        row.emplace_back(n.vel);
        a.emplace_back(std::move(row));
    }
    return J(std::move(a));
}

int voice_cmd(const std::string& cmd, const Args& a) {
    J out;
    if (cmd == "speak") {
        const Params p = vox_params(a.get("preset", "Game NPC"), a.sets);
        RenderCtx ctx(120.0, 0, false, 1);
        const Stereo x = voxlyra_speak(need(a, 0, "the text"), p, ctx);
        out = ObjB().set("file", write_user_wav(a.get("out", "voxlyra_speak.wav"), x, ctx.sr))
                  .set("seconds", double(x.size()) / ctx.sr).done();
    } else if (cmd == "sing") {
        const std::string lyrics = need(a, 0, "the lyrics");
        const Params p = vox_params(a.get("preset", "Pop Lead"), a.sets);
        std::vector<NoteEv> notes;
        if (!a.get("notes").empty()) {
            std::ifstream f(paths::expand_user(a.get("notes")), std::ios::binary);
            if (!f) throw PluginError("cannot read " + a.get("notes"));
            std::stringstream ss;
            ss << f.rdbuf();
            J d = J::parse(ss.str());
            const J& arr = d.is_object() ? d["notes"] : d;
            for (const auto& n : arr.as_array()) {
                if (!n.is_array() || n.size() < 3) throw PluginError("notes are [beat, dur, midi, vel]");
                notes.push_back(NoteEv{n[size_t(0)].as_number(), n[size_t(1)].as_number(),
                                       int(n[size_t(2)].as_number()), n.size() > 3 ? int(n[size_t(3)].as_number()) : 100});
            }
        } else if (!a.get("melody").empty()) {
            notes = parse_melody(a.get("melody"));
        } else {   // one note per syllable on a little scale figure
            int n = 0;
            for (const auto& t : voice::text_syllables(lyrics)) n += t.kind == voice::LyricTok::SYL;
            static const int fig[8] = {0, 2, 4, 5, 7, 5, 4, 2};
            for (int i = 0; i < std::max(1, n); ++i) notes.push_back(NoteEv{double(i), 0.95, 60 + fig[i % 8], 100});
        }
        RenderCtx ctx(a.num("bpm", 100), 0, false, 1);
        ctx.lyrics = lyrics;
        const Stereo x = Registry::instance().instrument("voxlyra").render_notes(notes, p, ctx);
        out = ObjB().set("file", write_user_wav(a.get("out", "voxlyra_sing.wav"), x, ctx.sr))
                  .set("notes", int(notes.size())).done();
    } else if (cmd == "listen") {
        const std::string in = paths::expand_user(need(a, 0, "the recording (wav)"));
        const Params p = vox_params(a.get("preset", "Pop Lead"), a.sets);
        auto [x, sr] = samples::read_wav(in);
        api::VoxSongOpts o;
        o.mode = a.get("mode", "sing");
        o.bpm = a.num("bpm", 100);
        o.key = a.get("key", "auto");
        o.grid = a.get("grid", "1/8");
        o.lyrics = a.get("lyrics");
        o.language = a.get("language", "en");
        o.transpose = int(a.num("transpose", 0));
        o.keep_pitch = a.num("keep-pitch", 0.0);
        o.use_whisper = !a.flag("no-whisper");
        RenderCtx ctx(o.bpm, 0, false, 1);
        const api::VoxSong res = api::song_from_recording(x, sr, p, ctx, o);
        const std::string ao = a.get("out");
        const std::string base = lower(ao).size() > 4 && lower(ao).substr(ao.size() - 4) == ".wav"
                                     ? ao.substr(0, ao.size() - 4)
                                     : (ao.empty() ? (fs::path(in).parent_path() / fs::path(in).stem()).string() + "_vox" : ao);
        Obj files;
        if (res.sing) {
            files["sing"] = write_user_wav(base + (o.mode == "both" ? "_sing.wav" : ".wav"), *res.sing, ctx.sr);
            std::ofstream(base + "_notes.json")
                << ObjB().set("bpm", o.bpm).set("key", res.key).set("lyrics", res.lyrics)
                       .set("notes", melody_json(res.notes)).done().dump(1);
            voice::write_midi(base + ".mid", res.notes, o.bpm, res.per_note);
            files["notes"] = base + "_notes.json";
            files["midi"] = base + ".mid";
        }
        if (res.talk) files["talk"] = write_user_wav(base + (o.mode == "both" ? "_talk.wav" : ".wav"), *res.talk, ctx.sr);
        std::string heard;
        for (const auto& w : res.words) heard += (heard.empty() ? "" : " ") + w.text;
        out = ObjB().set("files", J(std::move(files))).set("heard", heard).set("key", res.key)
                  .set("notes", int(res.notes.size())).set("note", res.note).done();
    } else if (cmd == "transcribe") {
        auto [x, sr] = samples::read_wav(paths::expand_user(need(a, 0, "the recording (wav)")));
        Vec m(x.size());
        for (size_t i = 0; i < m.size(); ++i) m[i] = 0.5 * (x.l[i] + x.r[i]);
        const auto tr = whisper::transcribe(m, sr, a.get("language", "en"));
        Arr w;
        for (const auto& t : tr.words) {
            Arr row;
            row.emplace_back(t.text);
            row.emplace_back(t.t0);
            row.emplace_back(t.t1);
            w.emplace_back(std::move(row));
        }
        out = ObjB().set("text", tr.text).set("words", J(std::move(w))).set("model", tr.model)
                  .set("binary", tr.binary).done();
    } else if (cmd == "profile") {
        const fs::path dir = paths::expand_user(need(a, 0, "the folder with a.wav e.wav i.wav o.wav u.wav"));
        static const std::regex re("^(?:vowel[_-]?)?([aeiou])(?:[_-].*)?$");
        std::map<char, std::string> files;
        std::vector<fs::path> wavs;
        std::error_code ec;
        for (fs::directory_iterator it(dir, ec), end; !ec && it != end; it.increment(ec))
            if (lower(it->path().extension().string()) == ".wav") wavs.push_back(it->path());
        std::sort(wavs.begin(), wavs.end());
        for (const auto& f : wavs) {
            std::smatch m;
            const std::string stem = lower(f.stem().string());
            if (std::regex_match(stem, m, re) && !files.count(m[1].str()[0])) files[m[1].str()[0]] = f.string();
        }
        if (files.empty()) throw PluginError("no a.wav / e.wav / i.wav / o.wav / u.wav in that folder");
        std::map<char, voice::Measured> meas;
        for (const auto& [v, f] : files) {
            auto [x, sr] = samples::read_wav(f);
            Vec m(x.size());
            for (size_t i = 0; i < m.size(); ++i) m[i] = 0.5 * (x.l[i] + x.r[i]);
            meas[v] = voice::measure_vowel(m, sr);
        }
        const voice::Profile prof = voice::build_profile(meas, a.get("name", "my voice"));
        Arr vw;
        for (const auto& s : prof.vowels) vw.push_back(J(s));
        out = ObjB().set("file", voice::save_user(prof)).set("vowels", J(std::move(vw)))
                  .set("fscale", prof.fscale).set("use", "--preset 'My Voice'  or  --set voice=my_voice").done();
    } else if (cmd == "whisper") {
        out = whisper::status();
    } else if (cmd == "phonemes") {
        out = ObjB().set("phonemes", voice::to_arpabet(need(a, 0, "the text"))).done();
    } else if (cmd == "lexicon") {
        out = ObjB().set("file", voice::add_word(need(a, 0, "the word"), need(a, 1, "the ARPAbet phones"))).done();
    }
    print(out);
    return 0;
}

const std::set<std::string> VOICE_CMDS = {"speak", "sing", "listen", "transcribe", "profile", "whisper", "phonemes",
                                          "lexicon"};

int usage() {
    std::cerr << "usage: pmg_dsp <list | schema | info P | call JSON|- | demo P | pattern G | mood WAV MOOD | samples |"
                 " soundfonts | kit-bake | speak | sing | listen | transcribe | profile | whisper | phonemes |"
                 " lexicon> [options]\n";
    return 2;
}

int run(int argc, char** argv) {
    if (argc < 2) return usage();
    const std::string cmd = argv[1];
    const Args a = parse(argc, argv, 2);
    if (VOICE_CMDS.count(cmd)) return voice_cmd(cmd, a);
    if (cmd == "list") return reply(api::call(J(Obj{{"tool", "list_plugins"}})));
    if (cmd == "schema") {
        print(api::tools());
        return 0;
    }
    if (cmd == "info") return reply(api::call(J(Obj{{"tool", "plugin_info"}, {"args", J(Obj{{"plugin", need(a, 0, "a plugin")}})}})));
    if (cmd == "call") {
        const std::string req = need(a, 0, "a JSON request or -");
        if (req != "-") return reply(api::call(req));
        for (std::string line; std::getline(std::cin, line);)
            if (!trim(line).empty()) std::cout << api::call(line).dump() << std::endl;
        return 0;
    }
    if (cmd == "demo") {
        Plugin& pl = get(need(a, 0, "a plugin"));
        if (pl.kind == Kind::Effect) {
            std::cerr << "demo needs a synth; use 'call' with process_audio for effects\n";
            return 2;
        }
        Obj args{{"preset", a.get("preset")}, {"bpm", a.num("bpm", 120)}};
        if (pl.kind == Kind::Generator) {
            args["generator"] = pl.name;
            return reply(api::call(J(Obj{{"tool", "write_pattern"}, {"args", J(std::move(args))}})));
        }
        const std::string r0 = pl.roles.empty() ? "lead" : pl.roles.front();
        std::string phrase = a.get("phrase");
        if (phrase.empty()) phrase = r0 == "bass" ? "bass" : (r0 == "comp" || r0 == "pad") ? "chords" : "lead";
        if (!DEMO.count(phrase)) throw PluginError("--phrase: lead | bass | chords");
        args["plugin"] = pl.name;
        args["notes"] = J::parse(DEMO.at(phrase));
        args["out"] = a.get("out", pl.name + "_demo.wav");
        return reply(api::call(J(Obj{{"tool", "render_notes"}, {"args", J(std::move(args))}})));
    }
    Obj args;
    std::string tool;
    if (cmd == "pattern") {
        tool = "write_pattern";
        args = {{"generator", need(a, 0, "a note writer")}, {"preset", a.get("preset")}, {"key", a.get("key", "C")},
                {"bpm", a.num("bpm", 100)}, {"bars", a.num("bars", 4)}, {"sig", a.get("sig", "4/4")},
                {"seed", a.num("seed", 0)}, {"progression", a.get("progression")}};
        if (!a.get("synth").empty()) {
            args["synth"] = a.get("synth");
            args["synth_preset"] = a.get("synth-preset");
        }
        if (!a.get("out").empty()) args["out"] = a.get("out");
    } else if (cmd == "mood") {
        tool = "mood_check";
        args = {{"input", need(a, 0, "a wav")}, {"mood", need(a, 1, "a mood (\"dark tense boss battle\")")},
                {"features", a.flag("features")}};
        if (a.num("bpm", 0) > 0) args["bpm"] = a.num("bpm", 0);
        if (!a.get("scale").empty()) args["scale"] = a.get("scale");
    } else if (cmd == "samples") {
        tool = "samples";
        args = {{"find", a.flag("find")}};
        if (!a.get("add").empty()) {
            args["file"] = a.get("add");
            args["name"] = a.get("name");
            args["start"] = a.num("start", 0);
            args["seconds"] = a.num("seconds", 0);
        }
    } else if (cmd == "soundfonts") {
        tool = "soundfonts";
        if (!a.get("font").empty()) args["font"] = a.get("font");
    } else if (cmd == "kit-bake") {
        tool = "kit_bake";
        args = {{"font", a.get("font")}, {"preset", a.get("preset")}, {"name", a.get("name")}};
    } else {
        return usage();
    }
    return reply(api::call(J(Obj{{"tool", tool}, {"args", J(std::move(args))}})));
}

}  // namespace

int main(int argc, char** argv) {
    try {
        return run(argc, argv);
    } catch (const std::exception& e) {
        std::cerr << J(Obj{{"ok", false}, {"error", std::string(e.what())}}).dump() << "\n";
        return 1;
    }
}
