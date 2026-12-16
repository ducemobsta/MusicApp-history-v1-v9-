// The plugin registry, aliases and user presets (port of pmg_dsp/__init__.py).
#include "pmg/json.h"
#include "pmg/plugins/all.h"
#include "pmg/plugins/paths.h"
#include "pmg/plugins/plugin.h"

#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <mutex>
#include <regex>

namespace fs = std::filesystem;

namespace pmg::dsp {

namespace {
// what people (and small models) call these plugin families -> our plugin
const std::map<std::string, std::string> ALIASES = {
    {"nexus", "nebula"}, {"rompler", "nebula"}, {"albino", "albedo"}, {"va", "albedo"}, {"sylenth", "sylph"},
    {"sylenth1", "sylph"}, {"supersaw", "sylph"}, {"autotune", "tunesmith"}, {"auto-tune", "tunesmith"},
    {"antares", "tunesmith"}, {"pitchcorrect", "tunesmith"}, {"lazysnake", "coilsnake"}, {"lazy snake", "coilsnake"},
    {"ep", "coilsnake"}, {"rhodes", "coilsnake"}, {"epiano", "coilsnake"}, {"organ", "wheelhouse"},
    {"b3", "wheelhouse"}, {"hammond", "wheelhouse"}, {"leslie", "rotary"}, {"guitar", "pluckstring"},
    {"karplus", "pluckstring"}, {"pluck", "pluckstring"}, {"808", "boom808"}, {"sub", "boom808"},
    {"wah", "autowah"}, {"gate", "trancegate"},
    {"piano", "soulgrand"}, {"grand", "soulgrand"}, {"soul piano", "soulgrand"}, {"alicia keys", "soulgrand"},
    {"john legend", "soulgrand"}, {"keys", "soulgrand"}, {"fm sub", "subforge"}, {"fm bass", "subforge"},
    {"warbler", "subforge"}, {"wobble", "subforge"}, {"kick layer", "traplayer"}, {"trap layer", "traplayer"},
    {"hybrid 808", "traplayer"}, {"trap kick", "traplayer"}, {"santana", "cantador"}, {"lead guitar", "cantador"},
    {"latin guitar", "cantador"}, {"talkbox", "funktalk"}, {"talk box", "funktalk"}, {"troutman", "funktalk"},
    {"roger troutman", "funktalk"}, {"zapp", "funktalk"}, {"cameo", "voxcoder"}, {"vocoder", "voxcoder"},
    {"amp", "ampstack"}, {"guitar amp", "ampstack"}, {"amp sim", "ampstack"}, {"pedalboard", "ampstack"},
    {"tremolo", "tremolab"}, {"trem", "tremolab"}, {"wah engine", "wahlab"}, {"wah pedal", "wahlab"},
    {"cry wah", "wahlab"}, {"purity", "verity"}, {"workstation", "verity"}, {"applesta", "verity"},
    {"celesta", "verity"}, {"sytrus", "citrine"}, {"fm", "citrine"}, {"fm synth", "citrine"}, {"dx7", "citrine"},
    {"sampler", "soulchop"}, {"chop", "soulchop"}, {"soul sample", "soulchop"}, {"soul sampler", "soulchop"},
    {"mpc", "soulchop"}, {"soundfont", "sfplayer"}, {"sf2", "sfplayer"}, {"sf2 player", "sfplayer"},
    {"drum editor", "kitsmith"}, {"kit editor", "kitsmith"}, {"drum kit", "kitsmith"}, {"drums", "kitsmith"},
    {"chords", "chordsmith"}, {"chord generator", "chordsmith"}, {"chord tool", "chordsmith"},
    {"progression", "chordsmith"}, {"arp", "arpsmith"}, {"arpeggio", "arpsmith"}, {"arpeggiator", "arpsmith"},
    {"bass groove", "groovesmith"}, {"groove", "groovesmith"}, {"bassline", "groovesmith"},
    {"timbaland", "groovesmith"}, {"pharrell", "groovesmith"}, {"neptunes", "groovesmith"},
    {"riff", "riffsmith"}, {"riffs", "riffsmith"}, {"guitar riff", "riffsmith"}, {"lick", "riffsmith"},
    {"vocaloid", "voxlyra"}, {"voice", "voxlyra"}, {"vocal", "voxlyra"}, {"vocals", "voxlyra"}, {"singer", "voxlyra"},
    {"choir", "voxlyra"}, {"tts", "voxlyra"}, {"sing", "voxlyra"}, {"vox", "voxlyra"}, {"voice synth", "voxlyra"},
    {"omnisphere", "aether"}, {"hybrid synth", "aether"}, {"cinematic synth", "aether"}, {"atmosphere", "aether"},
    {"vanguard", "valence"}, {"trance synth", "valence"}, {"virtual analog", "valence"},
    {"trancegate synth", "valence"},
    {"soul rack", "soulrack"}, {"chop rack", "soulrack"}, {"sample rack", "soulrack"}, {"soul pads", "soulrack"},
    {"pad sampler", "soulrack"}, {"stem isolation", "soulrack"},
    {"string-a-ling", "stringaling"}, {"string a ling", "stringaling"}, {"guitar rig", "stringaling"},
    {"guitar synth", "stringaling"}, {"electric guitar", "stringaling"}, {"rig", "stringaling"},
    {"riff studio", "riffstudio"}, {"riff generator", "riffstudio"}, {"guitar riffs", "riffstudio"}};

std::mutex g_reg_mu;   // guards preset tables while user presets are saved / loaded
}  // namespace

std::string presets_dir() {
    const char* e = std::getenv("PMG_DSP_PRESETS");
    if (e && *e) return paths::expand_user(e);
    return (fs::path(paths::home()) / "dsp_presets").string();
}

std::string safe_preset_name(const std::string& name) {
    static const std::regex re("^[A-Za-z0-9 _:\\-]{1,48}$");
    const std::string s = trim(name);
    if (!std::regex_match(s, re)) throw PluginError("preset name: 1-48 chars of letters, digits, space, _ - :");
    return s;
}

Registry& Registry::instance() {
    static Registry r;
    return r;
}

Registry::Registry() : aliases_(ALIASES) {
    for (auto& p : make_all()) add(std::move(p));
    load_user_presets();
}

void Registry::add(std::unique_ptr<Plugin> p) {
    p->finalize();
    if (!by_name_.emplace(p->name, p.get()).second) throw std::logic_error("duplicate plugin " + p->name);
    order_.push_back(std::move(p));
}

Plugin* Registry::find(const std::string& name) {
    std::string k = lower(trim(name));
    auto a = aliases_.find(k);
    if (a != aliases_.end()) k = a->second;
    auto it = by_name_.find(k);
    return it == by_name_.end() ? nullptr : it->second;
}

Plugin& Registry::get(const std::string& name) {
    Plugin* p = find(name);
    if (!p) {
        std::string have;
        for (auto& q : order_) have += (have.empty() ? "" : ", ") + q->name;
        throw PluginError("unknown plugin '" + name + "'; have: " + have);
    }
    return *p;
}

Instrument& Registry::instrument(const std::string& name) {
    auto* p = dynamic_cast<Instrument*>(&get(name));
    if (!p) throw PluginError(name + " is not an instrument");
    return *p;
}
Effect& Registry::effect(const std::string& name) {
    auto* p = dynamic_cast<Effect*>(&get(name));
    if (!p) throw PluginError(name + " is not an effect");
    return *p;
}
Generator& Registry::generator(const std::string& name) {
    auto* p = dynamic_cast<Generator*>(&get(name));
    if (!p) throw PluginError(name + " is not a note writer");
    return *p;
}

std::vector<Plugin*> Registry::all() {
    std::vector<Plugin*> v;
    for (auto& p : order_) v.push_back(p.get());
    return v;
}
std::vector<Instrument*> Registry::instruments() {
    std::vector<Instrument*> v;
    for (auto& p : order_)
        if (auto* i = dynamic_cast<Instrument*>(p.get()); i && p->kind == Kind::Instrument) v.push_back(i);
    return v;
}
std::vector<Effect*> Registry::effects() {
    std::vector<Effect*> v;
    for (auto& p : order_)
        if (auto* i = dynamic_cast<Effect*>(p.get())) v.push_back(i);
    return v;
}
std::vector<Generator*> Registry::generators() {
    std::vector<Generator*> v;
    for (auto& p : order_)
        if (auto* i = dynamic_cast<Generator*>(p.get())) v.push_back(i);
    return v;
}

static JsonValue value_json(const Value& v) {
    if (v.is_bool()) return JsonValue(v.flag());
    if (v.is_str()) return JsonValue(v.str());
    return JsonValue(v.num());
}

static Value json_value(const JsonValue& j) {
    if (j.is_bool()) return Value(j.as_bool());
    if (j.is_number()) return Value(j.as_number());
    if (j.is_string()) return Value(j.as_string());
    throw PluginError("a param value must be a number, a flag or text");
}

std::string Registry::save_user_preset(const std::string& plugin, const std::string& name, const Params& params) {
    Plugin& pl = get(plugin);
    const std::string nm = safe_preset_name(name);
    const Params full = pl.validate(params);
    const fs::path d = fs::path(presets_dir()) / pl.name;
    std::error_code ec;
    fs::create_directories(d, ec);
    if (ec) throw PluginError("cannot make " + d.string() + ": " + ec.message());
    std::string file;
    bool us = false;
    for (char c : nm) {
        const bool ok = std::isalnum(static_cast<unsigned char>(c)) || c == '_' || c == '-';
        if (ok) { file += c; us = false; }
        else if (!us) { file += '_'; us = true; }
    }
    const fs::path path = d / (file + ".json");
    JsonValue::Object po;
    for (const auto& [k, v] : full) po[k] = value_json(v);
    JsonValue::Object root{{"name", JsonValue(nm)}, {"plugin", JsonValue(pl.name)}, {"params", JsonValue(po)}};
    const fs::path tmp = path.string() + ".tmp";
    {
        std::ofstream f(tmp, std::ios::binary | std::ios::trunc);
        if (!f) throw PluginError("cannot write " + path.string());
        f << JsonValue(root).dump(1);
        if (!f) throw PluginError("cannot write " + path.string());
    }
    fs::rename(tmp, path, ec);
    if (ec) throw PluginError("cannot write " + path.string() + ": " + ec.message());
    std::lock_guard<std::mutex> lk(g_reg_mu);
    pl.set_preset(nm, full);
    return path.string();
}

int Registry::load_user_presets() {
    const fs::path root = presets_dir();
    std::error_code ec;
    if (!fs::is_directory(root, ec)) return 0;
    int count = 0;
    std::lock_guard<std::mutex> lk(g_reg_mu);
    for (auto& pl : order_) {
        const fs::path d = root / pl->name;
        if (!fs::is_directory(d, ec)) continue;
        std::vector<fs::path> files;
        for (fs::directory_iterator it(d, ec), end; !ec && it != end; it.increment(ec))
            if (it->path().extension() == ".json") files.push_back(it->path());
        std::sort(files.begin(), files.end());
        if (files.size() > 500) files.resize(500);
        for (const auto& f : files) {
            try {
                if (!fs::is_regular_file(f, ec) || fs::file_size(f, ec) > 64000 || ec) continue;
                const JsonValue data = JsonValue::parse_file(f.string());
                if (!data.is_object()) continue;
                const std::string nm = safe_preset_name(
                    data.has("name") && data["name"].is_string() ? data["name"].as_string() : f.stem().string());
                Params vals;
                if (data.has("params") && data["params"].is_object())
                    for (const auto& [k, v] : data["params"].as_object()) {
                        try { vals[k] = json_value(v); } catch (const PluginError&) {}
                    }
                pl->set_preset(nm, pl->validate(vals, nullptr, false));
                ++count;
            } catch (const std::exception&) {   // a bad file is skipped
                continue;
            }
        }
    }
    return count;
}

}  // namespace pmg::dsp
