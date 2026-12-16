// SFPLAYER - plays the studio's own SoundFonts through the plugin chain; KITSMITH - the drum sound editor for a
// SoundFont drum kit (port of pmg_dsp/plugins/sfplayer.py).
//
// SFPlayer lists only its own four presets; any font preset loads by name -- "<font>: <preset>",
// "<font> <bank>:<program>" or a preset name looked up in every font. KitSmith plays a drum part and reshapes the
// kit by group (kick, snare, hats, toms, cymbals, percussion). bake() writes the edits into a COPY of the font.
// With no font found, each plays a plain built-in sound (status() says so), so a part is never silent.
#include "pmg/plugins/kit.h"
#include "pmg/plugins/sf2.h"
#include "pmg/plugins/shared.h"

#include <filesystem>
#include <list>
#include <mutex>
#include <regex>
#include <set>

namespace pmg::dsp {
namespace {

using namespace kit;
namespace fs = std::filesystem;

constexpr size_t MAX_DYNAMIC = 64;   // font presets loaded by name, kept (most recent)

std::mutex g_auto_mu;
std::optional<std::vector<std::pair<std::string, std::string>>> g_auto_key;
std::string g_auto_name;

std::string file_name(const std::string& p) { return fs::path(p).filename().string(); }

}  // namespace

// The font an empty font knob plays: the one with the fullest General MIDI bank (most bank-0 programs, program 0
// present), so a part on SFPlayer sounds like the instrument the score asked for.
std::string sfplayer_auto_font() {
    auto have = sf2::fonts();
    auto key = have;
    std::sort(key.begin(), key.end());
    {
        std::lock_guard<std::mutex> lk(g_auto_mu);
        if (g_auto_key && *g_auto_key == key) return g_auto_name;
    }
    std::string best;
    std::tuple<int, int, std::string> score{-1, -1, ""};
    for (const auto& [name, _] : have) {
        auto f = sf2::find_font(name);
        if (!f) continue;
        std::set<int> progs;
        for (const auto& [b, pg, nm] : f->presets())
            if (b == 0) progs.insert(pg);
        std::tuple<int, int, std::string> sc{int(progs.size()) + (progs.count(0) ? 200 : 0), -int(name.size()), name};
        if (sc > score) { best = name; score = sc; }
    }
    std::lock_guard<std::mutex> lk(g_auto_mu);
    g_auto_key = key;
    g_auto_name = best;
    return best;
}

namespace {

std::shared_ptr<sf2::SoundFont> font_for(const std::string& name) {
    if (name.empty() && sf2::fonts().empty()) return nullptr;
    return sf2::find_font(name.empty() ? sfplayer_auto_font() : name);
}

class SFPlayer final : public Instrument {
public:
    SFPlayer() {
        name = "sfplayer";
        label = "SFPlayer";
        style = "SoundFont (.sf2) loader and player for the studio's own fonts";
        description = "plays a preset of one of your SoundFonts (bank, program) as a plugin part: tune, octave, "
                      "envelope stretch, filter, chorus, width, reverb -- and every other plugin effect after it";
        roles = {"comp", "lead", "pad", "bass"};
        params = {
            P_name("font", sf2::font_names, "SOUNDFONT",
                   "a .sf2 in the studio's SoundFont folders (empty = the one with the fullest GM bank)"),
            P_int("bank", 0, 0, 128, "BANK"),
            P_int("program", 0, 0, 127, "PROGRAM"),
            P_int("octave", 0, -3, 3, "OCT"),
            P_float("tune", 0.0, -100, 100, "ct", "TUNE"),
            P_float("decay", 1.0, 0.25, 4.0, "", "ENV x", true, "stretches the font's decay and release"),
            P_float("cutoff", 16000.0, 200, 16000, "Hz", "CUTOFF", true),
            P_float("reso", 0.0, 0, 1, "", "RESO"),
            P_float("chorus", 0.0, 0, 1, "", "CHORUS"),
            P_float("width", 1.0, 0, 1.5, "", "WIDTH"),
            P_float("reverb", 0.1, 0, 1, "", "REVERB"),
            P_float("vel_sens", 1.0, 0, 1, "", "VEL", false, "1 = the font's own velocity response"),
            P_float("volume", 0.8, 0, 1, "", "VOLUME"),
        };
        presets = {{"First Preset", {}},
                   {"Dark Filtered", {{"cutoff", 1800.0}, {"reso", 0.2}, {"reverb", 0.2}}},
                   {"Wide Chorus", {{"chorus", 0.5}, {"width", 1.4}, {"reverb", 0.25}}},
                   {"Octave Down Bass", {{"octave", -1}, {"reverb", 0.0}, {"cutoff", 5000.0}}}};
    }

    // '<font>: <preset name>' / '<font> <bank>:<program>' / '<preset name>' -> (label, values) or nullopt
    static std::optional<std::pair<std::string, Params>> font_preset(const std::string& text) {
        std::string s = trim(text);
        if (s.size() > 64) s = s.substr(0, 64);
        if (s.empty()) return std::nullopt;
        const auto have = sf2::fonts();
        auto known = [&](const std::string& n) {
            return std::any_of(have.begin(), have.end(), [&](const auto& e) { return e.first == n; });
        };
        static const std::regex re(R"(([a-z0-9_]{1,24})\s*(?::\s*|\s+)(\d{1,3}):(\d{1,3}))");
        std::smatch m;
        const std::string ls = lower(s);
        if (std::regex_match(ls, m, re) && known(m[1].str())) {
            auto f = sf2::find_font(m[1].str());
            const int b = std::stoi(m[2].str()), pg = std::stoi(m[3].str());
            if (f && f->has(b, pg)) {
                std::string nm;
                for (const auto& [bb, pp, n] : f->presets())
                    if (bb == b && pp == pg) { nm = n; break; }
                std::string lab = m[1].str() + ": " + (nm.empty() ? std::to_string(b) + ":" + std::to_string(pg) : nm);
                return std::make_pair(lab.substr(0, 48),
                                      Params{{"font", Value(m[1].str())}, {"bank", b}, {"program", pg}});
            }
            return std::nullopt;
        }
        std::string font, want = s;
        const size_t c = s.find(':');
        if (c != std::string::npos) { font = s.substr(0, c); want = s.substr(c + 1); }
        font = lower(trim(font));
        want = lower(trim(want));
        if (!font.empty() && !known(font)) return std::nullopt;
        std::vector<std::string> order;
        if (!font.empty()) order = {font};
        else {
            const std::string af = sfplayer_auto_font();
            order.push_back(af);
            for (const auto& [k, _] : have)
                if (k != af) order.push_back(k);
        }
        for (bool exact : {true, false})
            for (const auto& fn : order) {
                auto f = sf2::find_font(fn);
                if (!f) continue;
                for (const auto& [b, pg, n] : f->presets()) {
                    if (b >= 127) continue;   // kits belong to KitSmith
                    const std::string ln = lower(n);
                    if (exact ? ln == want : (!want.empty() && ln.find(want) != std::string::npos)) {
                        std::string lab = fn + ": " + n;
                        return std::make_pair(lab.substr(0, 48), Params{{"font", Value(fn)}, {"bank", b}, {"program", pg}});
                    }
                }
            }
        return std::nullopt;
    }

    std::vector<std::string> preset_names() const override { return Plugin::preset_names(); }

    std::string find_preset(const std::string& n) const override {
        try {
            return Plugin::find_preset(n);
        } catch (const PluginError&) {
            {
                std::lock_guard<std::mutex> lk(dyn_mu_);
                for (const auto& [k, v] : dyn_)
                    if (k == n) return k;
            }
            auto hit = font_preset(n);
            if (!hit)
                throw PluginError("sfplayer preset '" + n.substr(0, 48) + "' not found: give one of " +
                                  [&] { std::string j; for (const auto& p : presets) j += (j.empty() ? "" : ", ") + p.first; return j; }() +
                                  ", or a font preset as '<font>: <preset>' or '<font> <bank>:<program>' "
                                  "(the soundfonts tool lists every font's presets)");
            std::lock_guard<std::mutex> lk(dyn_mu_);
            dyn_.remove_if([&](const auto& e) { return e.first == hit->first; });
            dyn_.push_back(*hit);
            while (dyn_.size() > MAX_DYNAMIC) dyn_.pop_front();   // keep the newest loaded ones
            return hit->first;
        }
    }

    Params preset(const std::string& n) const override {
        const std::string k = find_preset(n);
        for (const auto& p : presets)
            if (p.first == k) return validate(p.second);
        std::lock_guard<std::mutex> lk(dyn_mu_);
        for (const auto& [kk, v] : dyn_)
            if (kk == k) return validate(v);
        return defaults();
    }

    // (font, bank, program) that will really play, or (nullptr, 0, 0)
    std::tuple<std::shared_ptr<sf2::SoundFont>, int, int> resolve(const Params& p) const {
        auto font = font_for(p.s("font"));
        if (!font) return {nullptr, 0, 0};
        int bank = p.i("bank"), prog = p.i("program");
        if (!font->has(bank, prog)) {   // the same program in another bank, else the nearest one
            auto all = font->presets();
            std::vector<std::tuple<int, int, std::string>> rows;
            for (const auto& r : all)
                if (std::get<0>(r) < 127) rows.push_back(r);
            if (rows.empty()) rows = all;
            std::vector<std::tuple<int, int, std::string>> same;
            for (const auto& r : rows)
                if (std::get<1>(r) == prog) same.push_back(r);
            if (!same.empty()) {
                bank = std::get<0>(same[0]);
                prog = std::get<1>(same[0]);
            } else if (!rows.empty()) {
                auto best = std::min_element(rows.begin(), rows.end(), [&](const auto& a, const auto& b) {
                    auto ka = std::make_tuple(std::get<0>(a) != bank, std::abs(std::get<1>(a) - prog), std::get<0>(a));
                    auto kb = std::make_tuple(std::get<0>(b) != bank, std::abs(std::get<1>(b) - prog), std::get<0>(b));
                    return ka < kb;
                });
                bank = std::get<0>(*best);
                prog = std::get<1>(*best);
            }
        }
        return {font, bank, prog};
    }

    std::string status(const Params& params) const override {
        const Params p = validate(params, nullptr, true, false);
        auto [font, bank, prog] = resolve(p);
        if (!font)
            return "no SoundFont" + (p.s("font").empty() ? std::string() : " named '" + p.s("font") + "'") +
                   " in the SoundFont folders: a plain tone plays";
        if (bank != p.i("bank") || prog != p.i("program"))
            return file_name(font->path) + " has no preset " + std::to_string(p.i("bank")) + ":" +
                   std::to_string(p.i("program")) + ": " + std::to_string(bank) + ":" + std::to_string(prog) + " plays";
        const auto man = sf2::manifest(*font);
        auto it = man.find({bank, prog});
        if (it != man.end() && lower(it->second.note).find("approx") != std::string::npos)
            return (file_name(font->path) + " " + std::to_string(bank) + ":" + std::to_string(prog) +
                    " is a stand-in: " + it->second.note).substr(0, 200);
        return "";
    }

    double release_s(const Params& p) const override { return std::min(6.0, 1.5 * p.f("decay")); }

    Stereo voice(int pitch, double dur, int vel, const Params& p, RenderCtx& ctx) const override {
        const int sr = ctx.sr;
        auto [font, bank, prog] = resolve(p);
        const int key = std::clamp(pitch + 12 * p.i("octave"), 0, 127);
        const int v = int(std::lround(127 - (127 - vel) * p.f("vel_sens")));
        Stereo w;
        if (!font) {   // no font: a plain soft tone, so the part is heard
            const size_t n = size_t((dur + 0.3) * sr);
            const double f = midi_hz(key) * std::pow(2.0, p.f("tune") / 1200.0);
            const Vec env = adsr(n, size_t(dur * sr), 0.004, 2.0, 0.6, 0.25, sr);
            const double g = std::pow(v / 127.0, 2) * 0.4;
            const Vec x = gen(n, [&](size_t i) {
                const double t = double(i) / sr;
                return (std::sin(TWO_PI * f * t) + 0.3 * std::sin(TWO_PI * 2 * f * t)) * std::exp(-t / 1.2) * env[i] * g;
            });
            w = Stereo(x, x);
        } else {
            w = font->render(bank, prog, key, std::max(1, v), dur, sr, p.f("tune"), p.f("decay"));
        }
        if (p.f("cutoff") < 15500.0 && w.size() > 64) w = static_filter(w, p.f("cutoff"), p.f("reso"), "lp12", sr);
        return scaled(w, p.f("volume") * 1.6);
    }

    Stereo post(Stereo x, const Params& p, RenderCtx& ctx) const override {
        if (std::fabs(p.f("width") - 1.0) > 1e-3) {
            const double w = p.f("width");
            for (size_t i = 0; i < x.size(); ++i) {
                const double m = 0.5 * (x.l[i] + x.r[i]);
                x.l[i] = m + (x.l[i] - m) * w;
                x.r[i] = m + (x.r[i] - m) * w;
            }
        }
        x = chorus(x, 0.6, 3.0, 12.0, p.f("chorus") * 0.7, ctx.sr);
        return reverb(x, 0.55, p.f("reverb") * 0.55, 0.45, ctx.sr);
    }

private:
    mutable std::mutex dyn_mu_;
    mutable std::list<std::pair<std::string, Params>> dyn_;
};

// ============================================================================ the drum editor
const std::vector<std::string> GROUPS = {"kick", "snare", "hat", "tom", "cym", "perc"};
const std::vector<std::pair<std::string, std::vector<int>>> GROUP_KEYS = {
    {"kick", {35, 36}}, {"snare", {37, 38, 39, 40}}, {"hat", {42, 44, 46}}, {"tom", {41, 43, 45, 47, 48, 50}},
    {"cym", {49, 51, 52, 53, 55, 57, 59}}};
const std::map<std::string, std::string> GROUP_LABEL = {{"kick", "KICK"}, {"snare", "SNARE"}, {"hat", "HATS"},
                                                        {"tom", "TOMS"}, {"cym", "CYMBALS"}, {"perc", "PERC"}};

std::string group_of(int key) {
    for (const auto& [g, keys] : GROUP_KEYS)
        if (std::find(keys.begin(), keys.end(), key) != keys.end()) return g;
    return "perc";
}

// A plain synthesized kit (no SoundFont found) -> mono.
Vec synth_drum(int key, int vel, int sr, Rng& rng) {
    const double v = vel / 127.0;
    const std::string g = group_of(key);
    auto sweep = [&](size_t n, auto freq_of_t) {   // sin(2 pi cumsum(f) / sr)
        Vec y(n);
        double acc = 0.0;
        for (size_t i = 0; i < n; ++i) {
            acc += freq_of_t(double(i) / sr);
            y[i] = std::sin(TWO_PI * acc / sr);
        }
        return y;
    };
    if (g == "kick") {
        const size_t n = size_t(0.35 * sr);
        Vec y = sweep(n, [](double t) { return 48.0 + 130.0 * std::exp(-t / 0.02); });
        for (size_t i = 0; i < n; ++i) y[i] *= std::exp(-double(i) / sr / 0.11) * v;
        return y;
    }
    if (g == "snare") {
        const size_t n = size_t(0.25 * sr);
        const Vec noise = static_filter(rng.normal_vec(n), 1800.0, 0.2, "hp12", sr);
        const double nd = key == 37 ? 0.02 : 0.07;
        return gen(n, [&](size_t i) {
            const double t = double(i) / sr;
            return (std::sin(TWO_PI * 190.0 * t) * std::exp(-t / 0.05) * 0.6 + noise[i] * std::exp(-t / nd) * 0.5) * v;
        });
    }
    if (g == "hat" || g == "cym") {
        const double len = key == 42 ? 0.06 : key == 44 ? 0.05 : key == 46 ? 0.35 : 1.2;
        const size_t n = size_t(len * sr);
        Vec x(n, 0.0);
        for (double f : {3400.0, 4100.0, 5300.0, 6800.0, 8100.0}) axpy(x, osc("square", f, n, sr, 0.5, rng, 0.0), 0.2);
        axpy(x, rng.normal_vec(n), 0.5);
        x = static_filter(x, g == "hat" ? 6000.0 : 4000.0, 0.1, "hp12", sr);
        const double tau = double(n) / sr / 4.0;
        for (size_t i = 0; i < n; ++i) x[i] *= std::exp(-double(i) / sr / tau) * v * 0.5;
        return x;
    }
    if (g == "tom") {
        const size_t n = size_t(0.4 * sr);
        const double f = 80.0 + (key - 41) * 14.0;
        Vec y = sweep(n, [f](double t) { return f * (1 + 0.5 * std::exp(-t / 0.03)); });
        for (size_t i = 0; i < n; ++i) y[i] *= std::exp(-double(i) / sr / 0.14) * v;
        return y;
    }
    const size_t n = size_t(0.12 * sr);
    const Vec nz = rng.normal_vec(n);
    return gen(n, [&](size_t i) {
        const double t = double(i) / sr;
        return (std::sin(TWO_PI * (500.0 + key * 8.0) * t) * 0.5 + nz[i] * 0.3) * std::exp(-t / 0.03) * v;
    });
}

// One drum hit reshaped: punch (the first 12 ms up or down), tone (tilt), drive, decay < 1 (a shortening fade).
Vec shape_hit_ch(Vec y, int sr, double punch, double tone, double decay) {
    const size_t n = y.size();
    if (decay < 0.999) {
        const double tau = std::max(0.01, double(n) / sr * decay * 0.35);
        for (size_t i = 0; i < n; ++i) y[i] *= std::exp(-double(i) / sr / tau);
    }
    if (std::fabs(punch) > 1e-3)
        for (size_t i = 0; i < n; ++i) {
            const double t = double(i) / sr;
            y[i] *= punch > 0 ? 1.0 + punch * 1.5 * std::exp(-t / 0.012) : 1.0 + punch * 0.85 * std::exp(-t / 0.02);
        }
    if (std::fabs(tone) > 1e-3) {
        const std::vector<Band> bands = {Band{"hishelf", 3500.0, tone * 10.0}, Band{"loshelf", 180.0, -tone * 4.0}};
        y = static_filter(y, [&bands](double f) { return eq_curve(f, bands); }, sr);
    }
    return y;
}

void drive_hit(std::vector<Vec*> chans, double drive) {
    if (drive <= 0) return;
    double pk = 0.0;
    for (Vec* c : chans) pk = std::max(pk, maxabs(*c));
    pk += 1e-9;
    const double k = (1.0 + 5.0 * drive), out = pk / std::tanh(1.0 + 2.0 * drive) * 0.9;
    for (Vec* c : chans)
        for (auto& v : *c) v = tube_norm(v / pk * k, 0.0, 0.1) * out;
}

Vec shape_hit(Vec x, int sr, double punch, double tone, double drive, double decay) {
    if (x.size() < 16) return x;
    x = shape_hit_ch(std::move(x), sr, punch, tone, decay);
    drive_hit({&x}, drive);
    return x;
}
Stereo shape_hit(Stereo x, int sr, double punch, double tone, double drive, double decay) {
    if (x.size() < 16) return x;
    x.l = shape_hit_ch(std::move(x.l), sr, punch, tone, decay);
    x.r = shape_hit_ch(std::move(x.r), sr, punch, tone, decay);
    drive_hit({&x.l, &x.r}, drive);
    return x;
}

std::vector<Param> group_params() {
    std::vector<Param> out;
    for (const auto& g : GROUPS) {
        const std::string L = GROUP_LABEL.at(g);
        out.push_back(P_float(g + "_tune", 0.0, -12, 12, "st", "TUNE"));
        out.push_back(P_float(g + "_decay", 1.0, 0.1, 2.0, "", "DECAY", false, L + ": shorter (< 1) or longer tails"));
        out.push_back(P_float(g + "_punch", 0.0, -1, 1, "", "PUNCH"));
        out.push_back(P_float(g + "_tone", 0.0, -1, 1, "", "TONE"));
        out.push_back(P_float(g + "_drive", 0.0, 0, 1, "", "DRIVE"));
        out.push_back(P_float(g + "_level", 0.0, -24, 12, "dB", "LEVEL"));
    }
    return out;
}

class KitSmith final : public Instrument {
public:
    KitSmith() {
        name = "kitsmith";
        label = "KitSmith";
        style = "drum sound editor for a SoundFont kit (Producer GM Drums)";
        description = "plays the drum part from a SoundFont kit and edits it by group (kick, snare, hats, toms, "
                      "cymbals, perc): tune, decay, punch, tone, drive, level; a tuned sub under the kick, hat choke, "
                      "bus compression, room. Bakes the edits into a copy of the font";
        roles = {"drums"};
        drums = true;
        pitched = false;
        params = {P_name("font", sf2::font_names, "SOUNDFONT",
                         "the kit's .sf2 (empty = a font with 'drum' in its name, else the first with a kit)"),
                  P_int("kit", 0, 0, 127, "KIT", "the kit's program number in bank 128")};
        for (auto& gp : group_params()) params.push_back(gp);
        for (auto& gp : std::vector<Param>{
                 P_float("kick_sub", 0.0, 0, 1, "", "SUB", false, "a tuned sine under the kick"),
                 P_float("kick_sub_hz", 50.0, 30, 80, "Hz", "SUB HZ"),
                 P_bool("hat_choke", true, "CHOKE", "a closed hat cuts the open hat"),
                 P_float("comp", 0.2, 0, 1, "", "BUS COMP"),
                 P_float("room", 0.08, 0, 1, "", "ROOM"),
                 P_float("volume", 0.8, 0, 1, "", "VOLUME")})
            params.push_back(gp);
        presets = {
            {"Kit As Recorded", {}},
            {"Tight Trap", {{"kick_punch", 0.5}, {"kick_decay", 0.8}, {"kick_sub", 0.5}, {"snare_punch", 0.4},
                            {"snare_tone", 0.3}, {"hat_decay", 0.6}, {"hat_tone", 0.3}, {"comp", 0.35},
                            {"room", 0.03}}},
            {"Boom Bap Dust", {{"kick_tune", -2.0}, {"kick_drive", 0.4}, {"snare_tune", -1.0}, {"snare_drive", 0.35},
                               {"hat_tone", -0.4}, {"cym_tone", -0.5}, {"comp", 0.5}, {"room", 0.12}}},
            {"Big Room Rock", {{"kick_punch", 0.3}, {"snare_decay", 1.5}, {"tom_decay", 1.4}, {"room", 0.4},
                               {"comp", 0.4}}},
            {"Lo-fi Soft", {{"kick_tone", -0.6}, {"snare_tone", -0.5}, {"hat_tone", -0.7}, {"hat_level", -4.0},
                            {"kick_punch", -0.4}, {"snare_punch", -0.4}, {"cym_level", -5.0}, {"room", 0.15}}},
            {"808 Tuned Low", {{"kick_tune", -4.0}, {"kick_decay", 1.6}, {"kick_sub", 0.8}, {"kick_sub_hz", 44.0},
                               {"snare_tune", 2.0}, {"hat_decay", 0.5}, {"comp", 0.25}}},
            {"Crispy Pop", {{"snare_tone", 0.5}, {"hat_tone", 0.5}, {"kick_punch", 0.4}, {"kick_tone", 0.2},
                            {"comp", 0.4}}},
            {"Gated 80s", {{"snare_decay", 0.45}, {"snare_drive", 0.2}, {"tom_decay", 0.5}, {"room", 0.3},
                           {"kick_decay", 0.6}, {"comp", 0.5}}},
        };
    }

    double release_s(const Params&) const override { return 0.5; }

    // (font, program) of the kit, or (nullptr, 0)
    std::pair<std::shared_ptr<sf2::SoundFont>, int> kit(const Params& p) const {
        std::vector<std::shared_ptr<sf2::SoundFont>> fonts;
        if (!p.s("font").empty()) {
            if (auto f = sf2::find_font(p.s("font"))) fonts.push_back(f);
        } else {
            std::vector<std::string> order;
            for (const auto& [k, _] : sf2::fonts()) order.push_back(k);
            std::stable_sort(order.begin(), order.end(), [](const std::string& a, const std::string& b) {
                const int da = a.find("drum") != std::string::npos ? 0 : 1, db = b.find("drum") != std::string::npos ? 0 : 1;
                return da != db ? da < db : a < b;
            });
            for (const auto& k : order)
                if (auto f = sf2::find_font(k)) fonts.push_back(f);
        }
        for (const auto& f : fonts) {
            std::vector<int> kits;
            for (const auto& [b, pg, _] : f->presets())
                if (b == 128) kits.push_back(pg);
            if (!kits.empty())
                return {f, std::find(kits.begin(), kits.end(), p.i("kit")) != kits.end() ? p.i("kit") : kits[0]};
        }
        return {nullptr, 0};
    }

    std::string status(const Params& params) const override {
        const Params p = validate(params, nullptr, true, false);
        auto [font, k] = kit(p);
        if (!font) return "no SoundFont with a drum kit (bank 128) in the SoundFont folders: a plain synth kit plays";
        return k == p.i("kit") ? "" : file_name(font->path) + " has no kit " + std::to_string(p.i("kit")) + ": kit " +
                                          std::to_string(k) + " plays";
    }

    Stereo edit(Stereo w, int key, const Params& p, int sr) const {
        const std::string g = group_of(key);
        w = shape_hit(std::move(w), sr, p.f(g + "_punch"), p.f(g + "_tone"), p.f(g + "_drive"),
                      std::min(1.0, p.f(g + "_decay")));
        return scaled(w, from_db(p.f(g + "_level")));
    }

    Stereo voice(int pitch, double dur, int vel, const Params& p, RenderCtx& ctx) const override {
        const int sr = ctx.sr;
        const std::string g = group_of(pitch);
        auto [font, k] = kit(p);
        Stereo w;
        if (font) {
            w = font->render(128, k, pitch, vel, std::max(dur, 0.05), sr, p.f(g + "_tune") * 100.0,
                             std::max(1.0, p.f(g + "_decay")));
            if (w.size() < 8) w = Stereo();
        }
        if (w.empty()) {
            Vec x = synth_drum(pitch, vel, sr, ctx.rng);
            if (p.f(g + "_tune") != 0.0) x = resample(x, std::pow(2.0, p.f(g + "_tune") / 12.0));
            w = Stereo(scaled(x, 0.5), scaled(x, 0.5));
        }
        w = edit(std::move(w), pitch, p, sr);
        if (g == "kick" && p.f("kick_sub") > 0) {
            const size_t n = std::max(w.size(), size_t(0.5 * sr));
            const double hz = p.f("kick_sub_hz");
            const double amp = p.f("kick_sub") * std::pow(vel / 127.0, 2) * 0.5 *
                               (std::max(maxabs(w.l), maxabs(w.r)) * 2.5 + 0.1);
            w.resize(n);
            double acc = 0.0;
            for (size_t i = 0; i < n; ++i) {
                const double t = double(i) / sr;
                acc += hz * (1.0 + 1.2 * std::exp(-t / 0.012));
                const double s = std::sin(TWO_PI * acc / sr) * std::exp(-t / 0.16) * amp;
                w.l[i] += s;
                w.r[i] += s;
            }
        }
        return w;
    }

    Stereo render_notes(const std::vector<NoteEv>& in, const Params& params, RenderCtx& ctx,
                        std::optional<size_t> n_opt = std::nullopt) const override {
        const Params p = validate(params, nullptr, true, false);
        auto notes = clean_notes(in);
        std::stable_sort(notes.begin(), notes.end(), [](const NoteEv& a, const NoteEv& b) { return a.t < b.t; });
        const int sr = ctx.sr;
        const double spb = ctx.spb();
        size_t n;
        if (!n_opt) {
            double end = 0.0;
            for (const auto& e : notes) end = std::max(end, (e.t + e.d) * spb);
            n = size_t(std::min(MAX_RENDER_S, end + 3.0) * sr);
        } else {
            n = std::min(*n_opt, size_t(MAX_RENDER_S * sr));
        }
        Stereo out(n);
        std::vector<double> closed;
        for (const auto& e : notes)
            if (e.pitch == 42 || e.pitch == 44) closed.push_back(e.t * spb);
        std::sort(closed.begin(), closed.end());
        std::map<std::tuple<int, int, double>, Stereo> cache;
        for (const auto& e : notes) {
            const size_t s0 = size_t(std::llround(e.t * spb * sr));
            if (s0 >= n) continue;
            const auto ck = std::make_tuple(e.pitch, e.vel / 8, std::round(e.d * spb * 100.0) / 100.0);
            auto it = cache.find(ck);
            if (it == cache.end()) it = cache.emplace(ck, voice(e.pitch, e.d * spb, e.vel, p, ctx)).first;
            const Stereo* w = &it->second;
            Stereo cut;
            if (e.pitch == 46 && p.b("hat_choke")) {   // the next closed hat stops the open one
                auto nx = std::upper_bound(closed.begin(), closed.end(), e.t * spb + 0.01);
                if (nx != closed.end()) {
                    const size_t m = size_t((*nx - e.t * spb) * sr);
                    if (m < w->size()) {
                        const size_t f = std::min(m, size_t(0.012 * sr));
                        cut = w->slice(0, m);
                        const Vec fl = linspace(1.0, 0.0, f);
                        for (size_t k = 0; k < f; ++k) {
                            cut.l[m - f + k] *= fl[k];
                            cut.r[m - f + k] *= fl[k];
                        }
                        w = &cut;
                    }
                }
            }
            out.add_at(*w, s0);
        }
        out = post(std::move(out), p, ctx);
        out.sanitize();
        return out;
    }

    Stereo post(Stereo x, const Params& p, RenderCtx& ctx) const override {
        if (p.f("comp") > 0) x = compress(x, -22.0, 1.0 + 4.0 * p.f("comp"), ctx.sr, 6.0, 110.0);
        x = reverb(x, 0.35, p.f("room") * 0.5, 0.55, ctx.sr);
        return limit(scaled(x, p.f("volume") * 1.25));
    }

    // Write the kit's edits into a COPY of the SoundFont at dst (the original is never changed).
    kitsmith::BakeResult bake(const Params& params, const std::string& dst, const std::string& font_name) const {
        Params in = params;
        if (!font_name.empty()) in["font"] = Value(font_name);
        const Params p = validate(in, nullptr, false);
        auto [font, k] = kit(p);
        if (!font) throw PluginError("no SoundFont with a drum kit to bake");
        std::map<int, sf2::SampleEdit> edits;
        std::map<int, std::string> done;
        for (const auto& row : font->kit_notes(128, k)) {
            const std::string g = group_of(row.key);
            for (int si : row.samples) {
                if (done.count(si)) continue;
                done[si] = g;
                const double tune = p.f(g + "_tune"), dec = p.f(g + "_decay");
                if (!(tune != 0.0 || dec < 0.999 || p.f(g + "_punch") != 0.0 || p.f(g + "_tone") != 0.0 ||
                      p.f(g + "_drive") != 0.0 || p.f(g + "_level") != 0.0))
                    continue;
                const auto& sh = font->sample_headers()[size_t(si)];
                Vec x = font->pcm(sh.start, sh.end);
                const int rate = sh.rate ? int(std::min<uint32_t>(sh.rate, 192000)) : 44100;
                if (tune != 0.0) x = resample(x, std::pow(2.0, tune / 12.0));
                x = shape_hit(std::move(x), rate, p.f(g + "_punch"), p.f(g + "_tone"), p.f(g + "_drive"), std::min(1.0, dec));
                const double lv = from_db(p.f(g + "_level"));
                for (auto& v : x) v = clip(v * lv, -1.0, 1.0);
                edits[si] = {std::move(x), std::nullopt};
            }
        }
        const auto res = sf2::rewrite_samples(font->path, dst, edits);
        std::set<std::string> groups;
        for (const auto& [_, g] : done) groups.insert(g);
        return {res.samples, res.edited, res.bytes, file_name(font->path), k, dst,
                std::vector<std::string>(groups.begin(), groups.end())};
    }
};

}  // namespace

kitsmith::BakeResult kitsmith::bake(const Params& params, const std::string& dst, const std::string& font_name) {
    auto* ks = dynamic_cast<KitSmith*>(&Registry::instance().instrument("kitsmith"));
    if (!ks) throw PluginError("kitsmith is not registered");
    return ks->bake(params, dst, font_name);
}

PMG_PLUGIN_FACTORY(SFPlayer, make_sfplayer)
PMG_PLUGIN_FACTORY(KitSmith, make_kitsmith)

}  // namespace pmg::dsp
