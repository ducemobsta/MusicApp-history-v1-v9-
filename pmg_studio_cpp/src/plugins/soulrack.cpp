// SOULRACK - the soul-sampling rack from the SoulRack DSP app as a compact studio instrument
// (port of pmg_dsp/plugins/soulrack.py).
//
// A record is cut into up to 16 pads (moved and resized with START / END or s01..s16 / e01..e16), gated, looped
// or fired once, varispeed- or length-kept pitched, time-stretched, reversed -- then sculpted: section isolation
// (drum / tonal / vocal, tonal layers guitar / bells / sub bass / strings) as EQ shapes, a 5-band sample EQ,
// warmth, grit, sub weight, string air, bell shimmer, master punch and a sidechain duck. Notes are triggers:
// pads (C3 = pad 1 ... D#4 pad 16), active (the pad in hand) or screw (half-beat windows of the pad in hand).
#include "pmg/json.h"
#include "pmg/plugins/kit.h"
#include "pmg/plugins/shared.h"

#include <cctype>
#include <cstdio>
#include <mutex>

namespace pmg::dsp {
namespace {

#include "data/soulrack_data.inc"

using namespace kit;

constexpr int BASE_KEY = 48;
constexpr int PADS = 16;

const JsonValue& data() {
    static const JsonValue d = JsonValue::parse(join_chunks(SOULRACK_DATA));
    return d;
}
const JsonValue::Object& tracks() { return data()["tracks"].as_object(); }

const std::map<std::string, double> ROOT_HZ = {{"C", 32.70}, {"Cm", 32.70}, {"Dm", 36.71}, {"Em", 41.20},
                                               {"F#m", 46.25}, {"Gm", 49.00}, {"Ab", 51.91}};
const std::vector<std::pair<std::string, double>> STYLE_BIAS = {{"metal", 3.4}, {"grunge", 2.8}, {"rock", 2.1},
                                                                {"twelve_string", 1.4}, {"jazz", 1.15},
                                                                {"acoustic", 1.05}};
std::string focus_of(const std::string& f) { return f == "subBass" ? "sub_bass" : f.empty() ? "all" : f; }
std::string style_of(const std::string& s) { return s == "twelveString" ? "twelve_string" : s; }

std::string norm(const std::string& s) {
    std::string o;
    for (char c : s) {
        const char l = char(std::tolower(uint8_t(c)));
        if ((l >= 'a' && l <= 'z') || (l >= '0' && l <= '9')) o.push_back(l);
    }
    return o;
}

// The catalog entry for a sample: the TRACK param, else the sample's name matched to a catalog song.
const JsonValue* catalog_track(const std::string& sample, const std::string& track) {
    const auto& T = tracks();
    if (!track.empty() && track != "auto") {
        auto it = T.find(track);
        return it == T.end() ? nullptr : &it->second;
    }
    if (sample.empty()) return nullptr;
    const std::string n = norm(sample);
    for (const auto& [tid, t] : T)
        for (const std::string& cand : {tid, t["title"].as_string(std::string())}) {
            const std::string c = norm(cand);
            if (c.empty()) continue;
            if (n.rfind(c.substr(0, 16), 0) == 0 || c.rfind(n.substr(0, 16), 0) == 0) return &t;
        }
    return nullptr;
}

std::string pk(int i, char side) {
    char b[16];   // room for any int: no truncation
    std::snprintf(b, sizeof b, "%c%02d", side, i + 1);
    return b;
}

// A SoulRack preset pack -> this plugin's params.
Params pack(const JsonValue& p) {
    const auto& m = p["macros"];
    const auto& mx = p["mix"];
    return Params{{"section", Value(p["section"].as_string(std::string("pad")))},
                  {"layer", Value(focus_of(p["layer"].as_string(std::string())))},
                  {"guitar_style", Value(style_of(mx["guitarStyle"].as_string(std::string("twelveString"))))},
                  {"pitch", m["chipmunkPitch"].as_number()},
                  {"warmth", m["soulWarmth"].as_number()},
                  {"grit", m["bitGrit"].as_number()},
                  {"gate", m["chopGate"].as_number()},
                  {"sub_weight", m["subWeight"].as_number()},
                  {"air", m["stringAir"].as_number()},
                  {"shimmer", m["bellShimmer"].as_number()},
                  {"punch", m["masterPunch"].as_number()},
                  {"guitar", mx["guitarLevel"].as_number()},
                  {"bells", mx["bellsLevel"].as_number()},
                  {"sub", mx["subBassLevel"].as_number()},
                  {"strings", mx["stringsLevel"].as_number()},
                  {"duck", mx["sidechainDuck"].as_number()},
                  {"loop", Value(p["loop"].as_bool(true))},
                  {"bpm", p["bpm"].as_int(0)}};
}

struct Pad { double a, b; std::string section, focus, label; };
struct Tape { Stereo x; double root = 41.2; };

class SoulRack final : public Instrument {
public:
    SoulRack() {
        name = "soulrack";
        label = "SoulRack";
        style = "soul-sampling chop rack (pads, section isolation EQ, macros: the soul-chop / boom-bap workflow)";
        description = "16-pad soul sample chopper on your own records: pads you move and resize, gate, loop / "
                      "one-shot, varispeed or length-kept pitch, time-stretch, reverse, screw stutter; drum / tonal / "
                      "vocal section isolation and guitar / bells / sub / strings layers; 5-band sample EQ + HP/LP; "
                      "warmth, 12-bit grit, sub weight, string air, bell shimmer delay, master punch, sidechain duck";
        roles = {"comp", "lead", "pad", "drums"};
        pitched = false;
        std::vector<std::string> trk = {"auto", "none"};
        for (const auto& [k, _] : tracks()) trk.push_back(k);
        std::vector<std::string> styles;
        for (const auto& [k, _] : STYLE_BIAS) styles.push_back(k);
        params = {
            P_name("sample", samples::sample_names, "SAMPLE",
                   "a sample from the library (studio sample list / sample add); empty = the built-in soul loop"),
            P_enum("track", "auto", trk, "TRACK",
                   "auto: the catalog song the sample is (its tagged pads, tempo, key); none: even pads"),
            P_enum("section", "pad", {"pad", "all", "drum", "tonal", "vocal"}, "SECTION"),
            P_enum("layer", "all", {"all", "guitar", "bells", "sub_bass", "strings"}, "LAYER"),
            P_enum("guitar_style", "twelve_string", styles, "STYLE"),
            P_int("pad", 1, 1, PADS, "PAD", "the pad in hand (START / END / active / screw)"),
            P_enum("play", "pads", {"pads", "active", "screw"}, "PLAY"),
            P_float("start", 0.0, 0, 600, "s", "START", false, "the pad in hand's start (0 = its own)"),
            P_float("end", 0.0, 0, 600, "s", "END", false, "the pad in hand's end (0 = its own)"),
            P_float("gate", 74.0, 10, 100, "%", "GATE", false, "how much of the pad plays (chop gate)"),
            P_bool("loop", true, "LOOP"),
            P_bool("one_shot", false, "1-SHOT", "the gated pad plays through, whatever the note length"),
            P_float("pitch", 0.0, -12, 12, "st", "PITCH", false, "the chipmunk: varispeed semitones"),
            P_enum("pitch_by", "speed", {"speed", "keep"}, "PITCH BY",
                   "speed: faster and higher together; keep: the length stays"),
            P_float("time", 1.0, 0.5, 2.0, "", "TIME", false, "time-stretch: 2 = twice as long, pitch kept"),
            P_bool("reverse", false, "REV"),
            P_int("bpm", 0, 0, 200, "BPM", "tempo for the delay and screw window (0 = the track's)"),
            P_float("warmth", 50.0, 0, 100, "%", "WARMTH"),
            P_float("grit", 25.0, 0, 100, "%", "GRIT"),
            P_float("sub_weight", 50.0, 0, 100, "%", "SUB"),
            P_float("air", 45.0, 0, 100, "%", "AIR", false, "string air: hall reverb"),
            P_float("shimmer", 40.0, 0, 100, "%", "SHIMMER", false, "bell shimmer: tempo delay"),
            P_float("punch", 60.0, 0, 100, "%", "PUNCH", false, "master punch: glue compressor"),
            P_float("guitar", 65.0, 0, 100, "", "GTR"),
            P_float("bells", 60.0, 0, 100, "", "BELLS"),
            P_float("sub", 60.0, 0, 100, "", "SUB.L"),
            P_float("strings", 65.0, 0, 100, "", "STRS"),
            P_float("duck", 40.0, 0, 100, "", "DUCK", false, "sidechain duck on every loop pass"),
            P_float("eq_60", 0.0, -12, 12, "dB", "60"),
            P_float("eq_250", 0.0, -12, 12, "dB", "250"),
            P_float("eq_1k", 0.0, -12, 12, "dB", "1K"),
            P_float("eq_3k5", 0.0, -12, 12, "dB", "3K5"),
            P_float("eq_10k", 0.0, -12, 12, "dB", "10K"),
            P_float("hp", 26.0, 20, 600, "Hz", "HP", true),
            P_float("lp", 18500.0, 1200, 20000, "Hz", "LP", true),
            P_float("master", -1.5, -24, 6, "dB", "MASTER"),
            P_bool("bypass", false, "BYPASS", "the pads as recorded: no EQ, colour or effects"),
        };
        for (int i = 0; i < PADS; ++i)
            for (char s : {'s', 'e'}) {
                std::string lab = pk(i, s);
                lab[0] = char(std::toupper(uint8_t(lab[0])));
                params.push_back(P_float(pk(i, s), 0.0, 0, 600, "s", lab, false,
                                         "pad " + std::to_string(i + 1) + "'s " + (s == 's' ? "start" : "end") +
                                             " (0 = the pad's own)"));
            }
        for (const auto& pkv : data()["packs"].as_array()) presets.emplace_back(pkv["name"].as_string(), pack(pkv));
        presets.emplace_back("Clean Chop", Params{{"warmth", 10.0}, {"grit", 0.0}, {"sub_weight", 0.0}, {"air", 10.0},
                                                  {"shimmer", 0.0}, {"punch", 20.0}, {"duck", 0.0}, {"gate", 100.0}});
    }

    struct Record { Stereo x; samples::Meta meta; const JsonValue* t; };

    Record record(const Params& p) const {
        auto [x, meta] = samples::load(p.s("sample"));
        const JsonValue* t = p.s("track") != "none" ? catalog_track(p.s("sample"), p.s("track")) : nullptr;
        return {std::move(x), std::move(meta), t};
    }

    // the 16 pads with the edits applied
    std::vector<Pad> pads(const Params& p, const Record& r) const {
        const double dur = double(r.x.size()) / SR;
        std::vector<Pad> out;
        if (r.t && r.t->has("pads") && (*r.t)["pads"].is_array())
            for (const auto& d : (*r.t)["pads"].as_array()) {
                if (out.size() >= size_t(PADS)) break;
                out.push_back({d["start"].as_number(), d["end"].as_number(), d["section"].as_string(std::string("all")),
                               focus_of(d["focus"].as_string(std::string())), d["label"].as_string(std::string())});
            }
        if (out.size() < size_t(PADS)) {   // the rest: the record split evenly (or on its hits)
            std::vector<double> ons;
            for (double o : r.meta.onsets)
                if (o >= 0 && o < dur) ons.push_back(o);
            std::sort(ons.begin(), ons.end());
            const size_t k = size_t(PADS) - out.size();
            const double step = dur / double(k);
            for (size_t j = 0; j < k; ++j) {
                double a = double(j) * step;
                if (!ons.empty()) {
                    const double near = *std::min_element(ons.begin(), ons.end(),
                                                          [a](double x, double y) { return std::fabs(x - a) < std::fabs(y - a); });
                    if (std::fabs(near - a) < step * 0.3) a = near;
                }
                out.push_back({a, std::min(dur, a + step), "all", "all", "chop " + std::to_string(out.size() + 1)});
            }
        }
        for (int i = 0; i < PADS; ++i) {
            double s = p.f(pk(i, 's')), e = p.f(pk(i, 'e'));
            if (i == p.i("pad") - 1) {
                if (p.f("start") != 0.0) s = p.f("start");
                if (p.f("end") != 0.0) e = p.f("end");
            }
            Pad& pd = out[size_t(i)];
            if (s != 0.0) pd.a = s;
            if (e != 0.0) pd.b = e;
            pd.a = std::min(std::max(0.0, pd.a), std::max(0.0, dur - 0.15));
            pd.b = std::min(dur, std::max(pd.a + 0.15, pd.b));
        }
        return out;
    }

    double bpm_of(const Params& p, const Record& r, const RenderCtx* ctx) const {
        if (p.i("bpm")) return double(p.i("bpm"));
        if (r.t) return (*r.t)["bpm"].as_number(92.0);
        if (r.meta.bpm > 0) return r.meta.bpm;
        return ctx && ctx->bpm > 0 ? ctx->bpm : 92.0;
    }

    std::vector<Band> bands(const Params& p, const std::string& sec, const std::string& lay) const {
        const std::string st = p.s("guitar_style");
        double hp = 26.0, lp = 18500.0;
        double low = (p.f("sub_weight") - 50) * 0.16;
        double m1f = 950.0, m1g = (p.f("guitar") - 65) * 0.12;
        double m2f = 2200.0, m2g = (p.f("strings") - 65) * 0.12 + (p.f("air") - 50) * 0.06;
        double bell = (p.f("bells") - 60) * 0.14 + (p.f("shimmer") - 50) * 0.1;
        if (sec == "drum") {
            hp = 32.0; low += 4.5; m1f = 420.0; m1g = -5.5; m2f = 3100.0; m2g = 4.2; lp = 16000.0;
        } else if (sec == "vocal") {
            hp = 190.0; low = -8.0; m1f = 1350.0; m1g = 5.5; m2f = 3200.0; m2g = 4.5; lp = 12500.0;
        } else if (sec == "tonal") {
            if (lay == "guitar") {
                hp = 135.0; low = -5.0; m1g = 6.0; m2g = 3.5; lp = 11000.0;
                m1f = (st == "metal" || st == "grunge") ? 1450.0 : 880.0;
                m2f = (st == "twelve_string" || st == "acoustic") ? 3800.0 : 2500.0;
            } else if (lay == "bells") {
                hp = 750.0; low = -10.0; m1g = -3.0; bell += 7.5; lp = 18500.0;
            } else if (lay == "sub_bass") {
                hp = 22.0; low = 11.0; m1g = -9.0; m2g = -10.0; bell = -12.0; lp = 220.0;
            } else if (lay == "strings") {
                hp = 180.0; low = -4.0; m1f = 580.0; m1g = 3.2; m2f = 2100.0; m2g = 6.2; lp = 10500.0;
            }
        }
        hp = std::max(hp, p.f("hp"));
        lp = std::min(lp, p.f("lp"));
        return {Band{"hp", hp, 2}, Band{"loshelf", 115.0, low}, Band{"peak", m1f, m1g, 1.1}, Band{"peak", m2f, m2g, 1.2},
                Band{"peak", 4800.0, bell, 1.6}, Band{"lp", lp, 2}, Band{"loshelf", 60.0, p.f("eq_60")},
                Band{"peak", 250.0, p.f("eq_250"), 1.0}, Band{"peak", 1000.0, p.f("eq_1k"), 1.0},
                Band{"peak", 3500.0, p.f("eq_3k5"), 1.0}, Band{"hishelf", 10000.0, p.f("eq_10k")}};
    }

    std::pair<std::string, std::string> section_of(const Params& p, const std::string& psec, const std::string& pfoc) const {
        if (p.s("section") != "pad") return {p.s("section"), p.s("layer")};
        if (psec == "drum" || psec == "tonal" || psec == "vocal") return {psec, psec == "tonal" ? pfoc : "all"};
        return {"all", "all"};
    }

    Stereo colour(Stereo y, const Params& p) const {
        const double warmth = p.f("warmth") / 100.0, grit = p.f("grit") / 100.0;
        if (warmth > 0.01) {   // the guitar-style waveshaper, then tape
            double bias = 1.4;
            for (const auto& [k, v] : STYLE_BIAS)
                if (k == p.s("guitar_style")) bias = v;
            const double k = 1.0 + warmth * 14.0 * bias, c = 20.0 * PI / 180.0;
            y = shaper(y, [k, c](double v) {
                v = clip(v, -1.0, 1.0);
                return (3.0 + k) * v * c / (PI + k * std::fabs(v));
            }, 2);
            const double drive = 1.0 + warmth * 2.8, td = std::tanh(drive);
            for (Vec* ch : {&y.l, &y.r})
                for (auto& v : *ch) v = std::tanh(v * drive) / td;
        }
        if (grit > 0.02) y = crush(y, 16.0 - grit * 9.5, int(std::lround(1.0 + grit * 5.0)));   // 16 -> ~6.5 bits
        return y;
    }

    Stereo segment(const Stereo& x, const Pad& pad, const Params& p, int sr) const {
        const size_t a = std::min(x.size(), size_t(pad.a * sr)), b = std::min(x.size(), size_t(pad.b * sr));
        const size_t gated = std::max(size_t(0.18 * sr), size_t(double(b > a ? b - a : 0) * p.f("gate") / 100.0));
        Stereo seg = x.slice(a, std::min(x.size(), a + gated));
        if (p.b("reverse")) {
            std::reverse(seg.l.begin(), seg.l.end());
            std::reverse(seg.r.begin(), seg.r.end());
        }
        if (std::fabs(p.f("time") - 1.0) > 1e-3) seg = time_stretch(seg, 1.0 / p.f("time"), sr);
        if (std::fabs(p.f("pitch")) > 1e-3)
            seg = p.s("pitch_by") == "speed" ? resample(seg, std::pow(2.0, p.f("pitch") / 12.0))
                                             : pitch_shift_keep(seg, p.f("pitch"), sr);
        return seg;
    }

    std::shared_ptr<Tape> tape(const Params& p, int pad_i, std::optional<int> window, const RenderCtx* ctx) const {
        std::string key = std::to_string(pad_i) + "|" + (window ? std::to_string(*window) : "-");
        for (const auto& [k, v] : p) key += "|" + v.repr();
        {
            std::lock_guard<std::mutex> lk(mu_);
            auto it = tapes_.find(key);
            if (it != tapes_.end()) return it->second;
        }
        const int sr = SR;
        const Record r = record(p);
        const auto ps = pads(p, r);
        Pad pad = ps[size_t(pad_i)];
        if (window) {   // screw: a half-beat window inside the pad
            const double half = 30.0 / bpm_of(p, r, ctx);
            double a = pad.a + *window * half;
            if (a + half > pad.b) a = pad.a + std::fmod(*window * half, std::max(half, pad.b - pad.a - half));
            pad.a = a;
            pad.b = std::min(pad.b, a + half);
        }
        auto t = std::make_shared<Tape>();
        t->x = segment(r.x, pad, p, sr);
        if (!p.b("bypass")) {
            const auto [sec, lay] = section_of(p, pad.section, pad.focus);
            t->x = colour(eq(t->x, bands(p, sec, lay), sr), p);
        }
        const std::string troot = r.t ? (*r.t)["root"].as_string(std::string()) : "";
        auto it = ROOT_HZ.find(troot);
        if (it != ROOT_HZ.end()) t->root = it->second;
        else {
            auto it2 = ROOT_HZ.find(r.meta.key);
            t->root = it2 != ROOT_HZ.end() ? it2->second : 41.2;
        }
        std::lock_guard<std::mutex> lk(mu_);
        if (tapes_.size() > 48) tapes_.clear();
        tapes_[key] = t;
        return t;
    }

    double release_s(const Params&) const override { return 0.03; }

    Stereo voice(int pitch, double dur, int vel, const Params& p, RenderCtx& ctx) const override {
        const int sr = ctx.sr;
        const int rel = ((pitch - BASE_KEY) % PADS + PADS) % PADS;
        std::shared_ptr<Tape> tp;
        if (p.s("play") == "pads") tp = tape(p, rel, std::nullopt, &ctx);
        else if (p.s("play") == "active") tp = tape(p, p.i("pad") - 1, std::nullopt, &ctx);
        else tp = tape(p, p.i("pad") - 1, ((pitch - BASE_KEY) % 32 + 32) % 32, &ctx);
        const Stereo& seg = tp->x;
        if (seg.empty()) return Stereo(1);
        const size_t n_note = std::max<size_t>(1, size_t(dur * sr));
        const bool looping = (p.b("loop") || p.s("play") == "screw") && !p.b("one_shot");
        Stereo y;
        if (p.b("one_shot")) y = seg;
        else if (looping) {
            y = Stereo(n_note);
            for (size_t i = 0; i < n_note; ++i) {
                y.l[i] = seg.l[i % seg.size()];
                y.r[i] = seg.r[i % seg.size()];
            }
        } else y = seg.slice(0, std::min(n_note, seg.size()));
        const size_t n = y.size();
        Vec g(n, 1.0);
        const size_t fi = std::min(n, size_t(0.008 * sr));
        if (fi) {
            const Vec l = linspace(0.0, 1.0, fi);
            for (size_t i = 0; i < fi; ++i) g[i] = l[i];
        }
        const size_t fo = std::min(n, size_t(0.02 * sr));
        const Vec lo = linspace(1.0, 0.0, fo);
        for (size_t i = 0; i < fo; ++i) g[n - fo + i] *= lo[i];
        const std::string sec = section_of(p, p.s("section"), p.s("layer")).first;
        if (p.f("duck") > 5 && sec != "drum" && looping && !p.b("bypass")) {
            const double depth = p.f("duck") / 100.0 * 0.45;
            for (size_t i = 0; i < n; ++i) {
                const double t = double(i % seg.size()) / sr;
                g[i] *= 1.0 - depth * clip((t - 0.015) / 0.02, 0.0, 1.0) * std::exp(-std::max(0.0, t - 0.14) / 0.06);
            }
        }
        const double vg = vel_gain(vel, 0.3);
        mul(y, scaled(g, vg));
        const double sub_mix = p.f("sub_weight") / 100.0 * p.f("sub") / 100.0 * 0.24;
        if (sub_mix > 0.005 && !p.b("bypass")) {
            const double rate = p.s("pitch_by") == "speed" ? std::pow(2.0, p.f("pitch") / 12.0) : 1.0;
            const double hz = std::min(95.0, std::max(28.0, tp->root * rate));
            for (size_t i = 0; i < n; ++i) {
                const double s = std::sin(TWO_PI * hz * double(i) / sr) * sub_mix * g[i];
                y.l[i] += s;
                y.r[i] += s;
            }
        }
        return y;
    }

    Stereo post(Stereo x, const Params& p, RenderCtx& ctx) const override {
        if (p.b("bypass")) return scaled(x, from_db(p.f("master")));
        const int sr = ctx.sr;
        const Record r = record(p);
        const double beat = 60.0 / std::max(60.0, bpm_of(p, r, &ctx));
        x = delay(x, std::min(1.5, beat * 0.75), 0.28, p.f("shimmer") / 100.0 * 0.34, true, sr, 0.35);
        x = reverb(x, 0.62, p.f("air") / 100.0 * 0.42, 0.5, sr);
        const double punch = p.f("punch") / 100.0;
        x = compress(x, -8.0 - punch * 18.0, 2.0 + punch * 6.0, sr, 8.0, 140.0);
        return limit(scaled(x, from_db(p.f("master"))), 0.97);
    }

private:
    mutable std::mutex mu_;
    mutable std::map<std::string, std::shared_ptr<Tape>> tapes_;
};

}  // namespace

PMG_PLUGIN_FACTORY(SoulRack, make_soulrack)

}  // namespace pmg::dsp
