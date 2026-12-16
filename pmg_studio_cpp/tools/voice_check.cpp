// voice_check: VoxLyra QA. Prints g2p output, sings a lyric line on a known melody and checks each note's sung pitch
// against the score (YIN), speaks a sentence, round-trips a voice profile through JSON, and writes a MIDI file.
// usage: voice_check [OUT_DIR]     exit status 1 when a check fails
#include "pmg/plugins/all.h"
#include "pmg/plugins/shared.h"
#include "pmg/plugins/voice.h"

#include <cmath>
#include <cstdio>
#include <filesystem>

using namespace pmg::dsp;
namespace V = pmg::dsp::voice;

int main(int argc, char** argv) {
    const std::string out = argc > 1 ? argv[1] : "";
    int fails = 0;
    auto check = [&fails](bool ok, const std::string& what) {
        std::printf("%s %s\n", ok ? "ok  " : "FAIL", what.c_str());
        if (!ok) ++fails;
    };

    // g2p: dictionary words, a number, an unknown word (letter rules), a possessive
    const std::string arp = V::to_arpabet("Hello world, 42 zorblax dog's");
    std::printf("arpabet: %s\n", arp.c_str());
    check(arp.rfind("HH AH0 L OW1 | W ER1 L D | F AO1 R T IY0 | T UW1", 0) == 0, "g2p dictionary + numbers");
    check(arp.find("Z") != std::string::npos && arp.find("D AO1 G Z") != std::string::npos, "g2p letter rules + possessive");
    const auto syl = V::text_syllables("hel-lo ~ _ world");
    check(syl.size() == 5 && syl[2].kind == V::LyricTok::HOLD && syl[3].kind == V::LyricTok::REST, "lyric marks");

    // sing: C4 D4 E4 G4 at 100 bpm, steady (no vibrato / jitter / scoop) so the pitch is measurable
    auto* vox = &Registry::instance().instrument("voxlyra");
    check(vox != nullptr, "voxlyra registered");
    if (!vox) return 1;
    Params p = vox->preset("Pop Lead");
    p["vibrato"] = 0.0;
    p["jitter"] = 0.0;
    p["scoop"] = 0.0;
    p["reverb"] = 0.0;
    p["glide"] = 0.0;
    RenderCtx ctx(100.0, 0, false, 7);
    ctx.lyrics = "sing a hap-py song";
    const std::vector<NoteEv> notes = {{0, 1, 60, 100}, {1, 1, 62, 100}, {2, 1, 64, 100}, {3, 1, 67, 100}, {4, 2, 72, 100}};
    const Stereo y = vox->render_notes(notes, p, ctx);
    const Vec m = analysis::mono(y);
    const double spb = 60.0 / 100.0;
    for (const auto& nt : notes) {   // middle half of each note
        const size_t a = size_t((nt.t + nt.d * 0.25) * spb * SR), b = size_t((nt.t + nt.d * 0.75) * spb * SR);
        const Vec seg(m.begin() + long(a), m.begin() + long(std::min(b, m.size())));
        const auto [hz, conf] = analysis::median_pitch(seg, SR, 80.0, 1000.0);
        const double cents = hz > 0 ? 1200.0 * std::log2(hz / midi_hz(nt.pitch)) : 9999.0;
        char buf[128];
        std::snprintf(buf, sizeof buf, "sung pitch MIDI %d: %.1f Hz (%+.0f cents, conf %.2f)", nt.pitch, hz, cents, conf);
        check(std::fabs(cents) < 30.0, buf);
    }
    double pk = 0.0;
    for (double v : m) pk = std::max(pk, std::fabs(v));
    check(pk > 0.05 && pk < 1.5, "sung level");

    // speak
    RenderCtx c2(120.0, 0, false, 3);
    const Stereo talk = voxlyra_speak("Welcome back, traveller. Are you ready?", vox->preset("Game NPC"), c2);
    const double secs = double(talk.size()) / SR;
    check(secs > 1.5 && secs < 6.0, "speech length " + std::to_string(secs) + " s");
    check(rms(talk) > 0.01, "speech level");

    // profile round trip (JSON only)
    auto prof = V::load_profile("studio");
    check(prof && prof->corr_mean.size() == V::GRID_N, "studio profile loads");
    const V::Profile back = V::profile_from_json(prof->to_json());
    check(std::fabs(back.fscale - prof->fscale) < 1e-9 && back.corr[0].size() == V::GRID_N, "profile JSON round trip");
    bool refused = false;
    try {
        V::profile_from_json(R"({"fscale": 9, "corr_mean": [], "corr": {}})");
    } catch (const PluginError&) {
        refused = true;
    }
    check(refused, "invalid profile refused");

    // listen: the sung line back to a melody
    const V::Analysis ana = V::analyze(m, SR);
    const V::Melody mel = V::melody_from_pitch(ana, 100.0, "C", "", 0.5, true);
    std::string got;
    for (const auto& n : mel.notes) got += std::to_string(n.pitch) + " ";
    std::printf("heard notes: %s\n", got.c_str());
    check(mel.notes.size() >= 4, "melody from pitch");

    if (!out.empty()) {
        std::filesystem::create_directories(out);
        samples::write_wav(out + "/voxlyra_sing.wav", y);
        samples::write_wav(out + "/voxlyra_speak.wav", talk);
        V::write_midi(out + "/voxlyra_heard.mid", mel.notes, 100.0, {"sing", "a", "hap", "py", "song"});
        std::printf("wrote %s/voxlyra_{sing,speak}.wav voxlyra_heard.mid\n", out.c_str());
    }
    std::printf("%d failures\n", fails);
    return fails ? 1 : 0;
}
