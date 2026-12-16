// Renders every preset of every instrument / effect / writer to WAV and checks the output is finite and not silent.
#include "pmg/plugins/all.h"
#include "pmg/plugins/patterns.h"
#include "pmg/wav_io.h"

#include <chrono>
#include <cstdio>
#include <filesystem>

using namespace pmg::dsp;

int main(int argc, char** argv) {
    const std::string only = argc > 1 ? argv[1] : "";
    const std::string outdir = argc > 2 ? argv[2] : "";
    auto& reg = Registry::instance();
    int fails = 0;
    std::vector<NoteEv> notes = {{0, 1, 60, 100}, {1, 1, 64, 90}, {2, 1, 67, 110}, {3, 1.5, 72, 100}};
    std::vector<NoteEv> drums = {{0, .5, 36, 110}, {1, .5, 38, 100}, {.5, .25, 42, 80}, {1.5, .25, 42, 80}};
    for (Plugin* pl : reg.all()) {
        if (!only.empty() && pl->name != only) continue;
        for (const auto& pname : pl->preset_names().empty() ? std::vector<std::string>{""} : pl->preset_names()) {
            const auto t0 = std::chrono::steady_clock::now();
            Params p = pname.empty() ? pl->defaults() : pl->preset(pname);
            RenderCtx ctx(120.0, 0, false, 1);
            Stereo y;
            std::string what;
            try {
                if (auto* ins = dynamic_cast<Instrument*>(pl)) {
                    y = ins->render_notes(pl->drums ? drums : notes, p, ctx);
                } else if (auto* fx = dynamic_cast<Effect*>(pl)) {
                    Rng r(3);
                    Stereo x(SR * 2);
                    for (size_t i = 0; i < x.size(); ++i) {
                        const double s = 0.4 * std::sin(TWO_PI * 220.0 * i / SR) * (i % 22050 < 11025 ? 1 : 0.3);
                        x.l[i] = s; x.r[i] = s;
                    }
                    y = fx->run(x, p, ctx);
                } else if (auto* g = dynamic_cast<Generator*>(pl)) {
                    Song s = song_from_progression("i VI III VII", "A minor", 120, 4, "4/4");
                    auto ns = g->run(s, p, ctx);
                    what = std::to_string(ns.size()) + " notes";
                    if (ns.empty()) { ++fails; what += " EMPTY"; }
                } else {
                    continue;
                }
            } catch (const std::exception& e) {
                std::printf("FAIL %-12s %-28s %s\n", pl->name.c_str(), pname.c_str(), e.what());
                ++fails;
                continue;
            }
            const double ms = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count();
            if (what.empty()) {
                const double pk = y.peak();
                const bool bad = !(pk > 1e-4) || !std::isfinite(pk) || pk > 50;
                char b[96];
                std::snprintf(b, sizeof b, "%.2fs peak %.3f rms %.4f", double(y.size()) / SR, pk, rms(y));
                what = b;
                if (bad) { ++fails; what += " BAD"; }
                if (!outdir.empty()) {
                    std::filesystem::create_directories(outdir);
                    std::string fn = pl->name + "_" + (pname.empty() ? "default" : pname);
                    for (auto& c : fn) if (!std::isalnum((unsigned char)c) && c != '_') c = '_';
                    std::vector<float> il(y.size() * 2);
                    for (size_t i = 0; i < y.size(); ++i) { il[2*i] = float(y.l[i]); il[2*i+1] = float(y.r[i]); }
                    pmg::wav_write_raw(outdir + "/" + fn + ".wav", il.data(), y.size(), 2, SR, 16);
                }
            }
            std::printf("%-4s %-12s %-28s %s  %.0f ms\n", what.find("BAD") != std::string::npos || what.find("EMPTY") != std::string::npos ? "FAIL" : "ok",
                        pl->name.c_str(), pname.c_str(), what.c_str(), ms);
        }
    }
    std::printf("%d failures\n", fails);
    return fails ? 1 : 0;
}
