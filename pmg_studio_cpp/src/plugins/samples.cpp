// The sample library SoulChop / SoulRack play from, and reading audio files (port of pmg_dsp/samples.py).
//
// A file is decoded by ffmpeg run with an argument list (never a shell), -nostdin and a file-only protocol list,
// and only from a path paths::safe_input() accepts; WAV files are read directly. whisper.cpp is optional
// ($PMG_DSP_WHISPER + $PMG_DSP_WHISPER_MODEL, or whisper-cli on PATH and ~/whisper.cpp/models/ggml-*.bin).
#include "pmg/json.h"
#include "pmg/plugins/kit.h"
#include "pmg/plugins/paths.h"
#include "pmg/plugins/proc.h"
#include "pmg/plugins/shared.h"

#include <cstdio>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <list>
#include <mutex>
#include <sstream>
#include <unistd.h>

namespace fs = std::filesystem;

namespace pmg::dsp::samples {
namespace {

using namespace kit;

double rnd(double v, int d) {
    const double k = std::pow(10.0, d);
    return std::round(v * k) / k;
}

std::string base_name(const std::string& p) { return fs::path(p).filename().string(); }

std::string read_file(const std::string& path, size_t max_bytes) {
    std::ifstream f(path, std::ios::binary);
    if (!f) throw PluginError(base_name(path) + ": cannot be read");
    f.seekg(0, std::ios::end);
    const auto sz = f.tellg();
    if (sz < 0 || size_t(sz) > max_bytes) throw PluginError(base_name(path) + ": too large");
    f.seekg(0);
    std::string data(size_t(sz), '\0');
    f.read(data.data(), sz);
    return data;
}

void atomic_write(const std::string& path, const std::string& data) {
    const std::string tmp = path + ".tmp" + std::to_string(::getpid());
    {
        std::ofstream f(tmp, std::ios::binary | std::ios::trunc);
        if (!f) throw PluginError("cannot write " + base_name(path));
        f.write(data.data(), std::streamsize(data.size()));
        if (!f) throw PluginError("cannot write " + base_name(path));
    }
    std::error_code ec;
    fs::rename(tmp, path, ec);
    if (ec) {
        fs::remove(tmp, ec);
        throw PluginError("cannot write " + base_name(path));
    }
}

uint32_t u32(const std::string& d, size_t p) {
    return uint32_t(uint8_t(d[p])) | uint32_t(uint8_t(d[p + 1])) << 8 | uint32_t(uint8_t(d[p + 2])) << 16 |
           uint32_t(uint8_t(d[p + 3])) << 24;
}
uint16_t u16(const std::string& d, size_t p) { return uint16_t(uint8_t(d[p]) | uint8_t(d[p + 1]) << 8); }

std::mutex g_mu;                                   // guards the caches below
std::list<std::tuple<std::string, std::string, Stereo, Meta>> g_cache;   // (name, stat key, audio, meta), LRU
std::optional<std::pair<Stereo, Meta>> g_builtin;

}  // namespace

// ------------------------------------------------------------------------------------------------ meta JSON
std::string Meta::to_json() const {
    JsonValue::Object o;
    o["name"] = name;
    if (!source.empty()) o["source"] = source;
    o["start"] = rnd(start, 3);
    o["seconds"] = rnd(seconds, 3);
    o["peak"] = rnd(peak, 4);
    o["bpm"] = rnd(bpm, 1);
    o["bpm_clarity"] = rnd(bpm_clarity, 2);
    o["key"] = key;
    o["key_clarity"] = rnd(key_clarity, 2);
    JsonValue::Array on;
    for (double v : onsets) on.emplace_back(rnd(v, 3));
    o["onsets"] = on;
    if (!words.empty()) {
        JsonValue::Array ws;
        for (const auto& w : words) {
            JsonValue::Object e;
            e["t"] = rnd(w.t, 3);
            e["e"] = rnd(w.e, 3);
            e["w"] = w.w;
            ws.emplace_back(e);
        }
        o["words"] = ws;
    }
    if (!missing.empty()) o["missing"] = missing;
    return JsonValue(o).dump(1);
}

Meta Meta::from_json(const std::string& text) {
    Meta m;
    const JsonValue j = JsonValue::parse(text);
    if (!j.is_object()) return m;
    auto str = [&](const char* k, std::string& dst, size_t cap) {
        if (j.has(k) && j[k].is_string()) dst = j[k].as_string().substr(0, cap);
    };
    auto num = [&](const char* k, double& dst) {
        if (j.has(k) && j[k].is_number() && std::isfinite(j[k].as_number())) dst = j[k].as_number();
    };
    str("name", m.name, 64);
    str("source", m.source, 256);
    str("key", m.key, 8);
    num("start", m.start);
    num("seconds", m.seconds);
    num("peak", m.peak);
    num("bpm", m.bpm);
    num("bpm_clarity", m.bpm_clarity);
    num("key_clarity", m.key_clarity);
    if (j.has("onsets") && j["onsets"].is_array())
        for (const auto& v : j["onsets"].as_array()) {
            if (m.onsets.size() >= 4000) break;
            if (v.is_number() && std::isfinite(v.as_number())) m.onsets.push_back(v.as_number());
        }
    if (j.has("words") && j["words"].is_array())
        for (const auto& v : j["words"].as_array()) {
            if (m.words.size() >= 4000) break;
            if (!v.is_object() || !v.has("t") || !v["t"].is_number()) continue;
            Word w;
            w.t = v["t"].as_number();
            w.e = v.has("e") && v["e"].is_number() ? v["e"].as_number() : w.t;
            if (v.has("w") && v["w"].is_string()) w.w = v["w"].as_string().substr(0, 32);
            if (std::isfinite(w.t) && std::isfinite(w.e)) m.words.push_back(w);
        }
    return m;
}

// ------------------------------------------------------------------------------------------------ WAV / audio
std::pair<Stereo, int> read_wav(const std::string& path) {
    const std::string nm = base_name(path);
    const std::string data = read_file(path, size_t(paths::MAX_AUDIO_BYTES));
    if (data.size() < 12 || data.compare(0, 4, "RIFF") != 0 || data.compare(8, 4, "WAVE") != 0)
        throw PluginError(nm + ": not a WAV file");
    size_t pos = 12;
    bool have_fmt = false, have_data = false;
    uint16_t tag = 0, ch = 0, bits = 0;
    uint32_t rate = 0;
    size_t raw0 = 0, rawn = 0;
    while (pos + 8 <= data.size()) {
        const std::string cid = data.substr(pos, 4);
        const uint64_t sz = u32(data, pos + 4);
        const size_t body = pos + 8;
        if (cid == "fmt " && body + 16 <= data.size()) {
            tag = u16(data, body);
            ch = u16(data, body + 2);
            rate = u32(data, body + 4);
            bits = u16(data, body + 14);
            have_fmt = true;
        } else if (cid == "data") {
            raw0 = body;
            rawn = size_t(std::min<uint64_t>(sz, data.size() - std::min(body, data.size())));
            have_data = true;
        }
        pos = size_t(std::min<uint64_t>(uint64_t(body) + sz + (sz & 1), data.size() + 1));
    }
    if (!have_fmt || !have_data) throw PluginError(nm + ": an incomplete WAV file");
    if (rate < 1000 || rate > 384000) throw PluginError(nm + ": an odd sample rate");
    const size_t C = std::max<size_t>(1, ch);
    size_t width;
    if ((tag == 3 && bits == 32) || bits == 16 || bits == 8 || bits == 24 || bits == 32) width = bits / 8;
    else throw PluginError(nm + ": " + std::to_string(bits) + "-bit WAV is not supported");
    const size_t frames = rawn / width / C;
    Stereo x(frames);
    const unsigned char* r = reinterpret_cast<const unsigned char*>(data.data()) + raw0;
    auto sample = [&](size_t idx) -> double {
        const unsigned char* b = r + idx * width;
        if (tag == 3 && bits == 32) {
            float f;
            uint32_t u = uint32_t(b[0]) | uint32_t(b[1]) << 8 | uint32_t(b[2]) << 16 | uint32_t(b[3]) << 24;
            std::memcpy(&f, &u, 4);
            return std::isfinite(f) ? double(f) : 0.0;
        }
        if (bits == 16) return double(int16_t(uint16_t(b[0] | b[1] << 8))) / 32768.0;
        if (bits == 8) return (double(b[0]) - 128.0) / 128.0;
        if (bits == 24) {
            int32_t v = int32_t(b[0] | b[1] << 8 | b[2] << 16);
            if (v >= (1 << 23)) v -= (1 << 24);
            return double(v) / double(1 << 23);
        }
        const int32_t v = int32_t(uint32_t(b[0]) | uint32_t(b[1]) << 8 | uint32_t(b[2]) << 16 | uint32_t(b[3]) << 24);
        return double(v) / 2147483648.0;
    };
    for (size_t i = 0; i < frames; ++i) {
        x.l[i] = sample(i * C);
        x.r[i] = sample(i * C + (C > 1 ? 1 : 0));
    }
    return {std::move(x), int(rate)};
}

void write_wav(const std::string& path, const Stereo& x, int sr) {
    const size_t n = x.size();
    const uint64_t bytes = uint64_t(n) * 4;
    if (bytes > 0xFFFFFFF0ull - 36) throw PluginError("too long for a WAV file");
    std::string d;
    d.reserve(44 + bytes);
    auto put32 = [&](uint32_t v) { for (int k = 0; k < 4; ++k) d.push_back(char((v >> (8 * k)) & 0xFF)); };
    auto put16 = [&](uint16_t v) { d.push_back(char(v & 0xFF)); d.push_back(char(v >> 8)); };
    d += "RIFF";
    put32(uint32_t(36 + bytes));
    d += "WAVEfmt ";
    put32(16);
    put16(1);
    put16(2);
    put32(uint32_t(sr));
    put32(uint32_t(sr) * 4);
    put16(4);
    put16(16);
    d += "data";
    put32(uint32_t(bytes));
    for (size_t i = 0; i < n; ++i)
        for (const Vec* c : {&x.l, &x.r}) {
            const double v = std::isfinite((*c)[i]) ? clip((*c)[i], -1.0, 1.0) : 0.0;
            put16(uint16_t(int16_t(std::lround(v * 32767.0))));
        }
    atomic_write(path, d);
}

Stereo read_audio(const std::string& path, double max_s, double start_s) {
    const fs::path pth(path);
    std::string ext = lower(pth.extension().string());
    if (ext == ".wav") {
        try {
            auto [x, rate] = read_wav(path);
            const size_t a = std::min(x.size(), size_t(std::max(0.0, start_s) * rate));
            const size_t b = std::min(x.size(), a + size_t(max_s * rate));
            Stereo y = x.slice(a, b);
            return rate == SR ? y : resample(y, double(rate) / SR);
        } catch (const PluginError&) {
            // an odd WAV: let ffmpeg try
        }
    }
    const std::string ff = proc::which("ffmpeg");
    if (ff.empty()) throw PluginError("reading " + ext + " needs ffmpeg (Termux: pkg install ffmpeg)");
    char ss[32], tt[32];
    std::snprintf(ss, sizeof ss, "%.3f", std::max(0.0, start_s));
    std::snprintf(tt, sizeof tt, "%.3f", max_s);
    // "file:" prefix: a name that starts with '-' or looks like a URL is still only a local file
    const std::string in = "file:" + fs::absolute(pth).string();
    const auto r = proc::run({ff, "-nostdin", "-v", "error", "-protocol_whitelist", "file", "-ss", ss, "-t", tt, "-i",
                              in, "-vn", "-ac", "2", "-ar", std::to_string(SR), "-f", "s16le", "-"},
                             300.0, size_t(max_s * SR * 4) + 4096);
    if (r.timed_out) throw PluginError("ffmpeg could not read " + base_name(path) + ": timed out");
    if (r.code != 0 || r.out.size() < 4) {
        std::string e = r.err.size() > 120 ? r.err.substr(r.err.size() - 120) : r.err;
        throw PluginError("ffmpeg could not read " + base_name(path) + ": " + trim(e));
    }
    const size_t frames = r.out.size() / 4;
    Stereo x(frames);
    const unsigned char* b = reinterpret_cast<const unsigned char*>(r.out.data());
    for (size_t i = 0; i < frames; ++i) {
        x.l[i] = double(int16_t(uint16_t(b[4 * i] | b[4 * i + 1] << 8))) / 32768.0;
        x.r[i] = double(int16_t(uint16_t(b[4 * i + 2] | b[4 * i + 3] << 8))) / 32768.0;
    }
    return x;
}

// ------------------------------------------------------------------------------------------------ whisper.cpp
std::pair<std::string, std::string> whisper_paths() {
    std::string exe;
    if (const char* e = std::getenv("PMG_DSP_WHISPER")) exe = e;
    for (const char* nm : {"whisper-cli", "whisper-cpp", "whisper"})
        if (exe.empty()) exe = proc::which(nm);
    const std::string home = paths::expand_user("~");
    if (exe.empty())
        for (const auto& c : {home + "/whisper.cpp/build/bin/whisper-cli", home + "/whisper.cpp/main"})
            if (proc::is_exec(c)) { exe = c; break; }
    std::string model;
    if (const char* m = std::getenv("PMG_DSP_WHISPER_MODEL")) model = m;
    if (model.empty())
        for (const auto& d : {home + "/whisper.cpp/models", home + "/.cache/whisper", paths::home() + "/models"}) {
            std::error_code ec;
            if (!fs::is_directory(d, ec)) continue;
            std::vector<std::string> hits;
            for (const auto& e : fs::directory_iterator(d, ec)) {
                const std::string fn = e.path().filename().string();
                if (fn.rfind("ggml-", 0) == 0 && fn.size() > 4 && fn.compare(fn.size() - 4, 4, ".bin") == 0)
                    hits.push_back(e.path().string());
            }
            std::sort(hits.begin(), hits.end());
            if (!hits.empty()) { model = hits[0]; break; }
        }
    std::error_code ec;
    if (!exe.empty() && !model.empty() && fs::is_regular_file(exe, ec) && fs::is_regular_file(model, ec))
        return {exe, model};
    return {"", ""};
}

std::vector<Word> transcribe(const std::string& wav_path, double max_s) {
    const auto [exe, model] = whisper_paths();
    if (exe.empty()) return {};
    std::error_code ec;
    char tmpl[] = "/tmp/pmg_whisper_XXXXXX";
    std::string td;
    if (const char* t = std::getenv("TMPDIR")) {
        std::string s = std::string(t) + "/pmg_whisper_XXXXXX";
        std::vector<char> buf(s.begin(), s.end());
        buf.push_back('\0');
        if (::mkdtemp(buf.data())) td = buf.data();
    }
    if (td.empty() && ::mkdtemp(tmpl)) td = tmpl;
    if (td.empty()) return {};
    std::vector<Word> words;
    try {
        auto [x, rate] = read_wav(wav_path);
        x.resize(std::min(x.size(), size_t(max_s * rate)));
        Vec m = resample(x.mid(), double(rate) / 16000.0);   // whisper wants 16 kHz mono
        // a mono 16 kHz WAV
        Stereo mm(m, m);
        const std::string src = td + "/in.wav";
        {
            std::string d;
            const uint32_t bytes = uint32_t(m.size() * 2);
            auto put32 = [&](uint32_t v) { for (int k = 0; k < 4; ++k) d.push_back(char((v >> (8 * k)) & 0xFF)); };
            auto put16 = [&](uint16_t v) { d.push_back(char(v & 0xFF)); d.push_back(char(v >> 8)); };
            d += "RIFF"; put32(36 + bytes); d += "WAVEfmt "; put32(16); put16(1); put16(1); put32(16000);
            put32(32000); put16(2); put16(16); d += "data"; put32(bytes);
            for (double v : m) put16(uint16_t(int16_t(std::lround(clip(v, -1.0, 1.0) * 32767.0))));
            atomic_write(src, d);
        }
        const auto r = proc::run({exe, "-m", model, "-f", src, "-oj", "-of", td + "/out", "-ml", "1", "-sow", "-np"},
                                 600.0, size_t(1) << 20);
        if (r.code == 0) {
            const JsonValue j = JsonValue::parse(read_file(td + "/out.json", size_t(32) << 20));
            if (j.is_object() && j.has("transcription") && j["transcription"].is_array()) {
                size_t k = 0;
                for (const auto& seg : j["transcription"].as_array()) {
                    if (++k > 4000) break;
                    if (!seg.is_object()) continue;
                    const std::string text = seg.has("text") && seg["text"].is_string()
                                                 ? trim(seg["text"].as_string()) : "";
                    if (text.empty() || text[0] == '[' || !seg.has("offsets") || !seg["offsets"].is_object()) continue;
                    const auto& off = seg["offsets"];
                    if (!off.has("from") || !off["from"].is_number()) continue;
                    const double f = off["from"].as_number();
                    const double to = off.has("to") && off["to"].is_number() ? off["to"].as_number() : f;
                    words.push_back({rnd(f / 1000.0, 3), rnd(to / 1000.0, 3), text.substr(0, 32)});
                }
            }
        }
    } catch (const std::exception&) {
        words.clear();   // a convenience, never needed
    }
    fs::remove_all(td, ec);
    return words;
}

// ------------------------------------------------------------------------------------------------ library
Meta describe(const Stereo& x, int sr) {
    const Vec m = x.mid();
    const auto [env, hop_s] = analysis::onset_env(m, sr);
    const auto on = analysis::pick_onsets(env, hop_s, 0.5, 0.09);
    const auto [bpm, clear] = analysis::tempo(env, hop_s);
    const auto k = analysis::estimate_key(analysis::chroma(m, sr));
    Meta meta;
    meta.seconds = rnd(double(x.size()) / sr, 3);
    meta.peak = rnd(std::max(maxabs(x.l), maxabs(x.r)), 4);
    meta.bpm = rnd(bpm, 1);
    meta.bpm_clarity = rnd(clear, 2);
    meta.key = NOTE_NAMES[size_t(k.tonic) % 12] + (k.mode == "minor" ? "m" : "");
    meta.key_clarity = rnd(k.clarity, 2);
    for (size_t i = 0; i < on.size() && i < 400; ++i) meta.onsets.push_back(rnd(on[i] * hop_s, 3));
    return meta;
}

Meta add_sample(const std::string& file, const std::string& name, double start, double seconds, bool words) {
    const std::string src = paths::safe_input(file);
    const fs::path sp(src);
    const std::string sl = paths::slug(name.empty() ? sp.stem().string() : name, 24);
    if (!std::isfinite(start) || !std::isfinite(seconds)) throw PluginError("start / seconds must be numbers");
    Stereo x = read_audio(src, std::min(MAX_SAMPLE_S, seconds > 0 ? seconds : MAX_SAMPLE_S), std::max(0.0, start));
    if (x.size() < size_t(SR / 10)) throw PluginError(sp.filename().string() + ": less than a tenth of a second of audio");
    const double pk = std::max(maxabs(x.l), maxabs(x.r));
    if (pk > 1e-6) x *= 0.89 / pk;
    const std::string d = paths::samples_dir();
    fs::create_directories(d);
    const std::string wav = d + "/" + sl + ".wav";
    write_wav(wav, x);
    Meta meta = describe(x);
    meta.name = sl;
    meta.source = sp.filename().string();
    meta.start = rnd(start, 3);
    if (words) meta.words = transcribe(wav);
    atomic_write(d + "/" + sl + ".json", meta.to_json());
    std::lock_guard<std::mutex> lk(g_mu);
    g_cache.remove_if([&](const auto& e) { return std::get<0>(e) == sl; });
    return meta;
}

std::vector<std::string> sample_names() {
    std::vector<std::string> out;
    std::error_code ec;
    const std::string d = paths::samples_dir();
    if (!fs::is_directory(d, ec)) return out;
    for (const auto& e : fs::directory_iterator(d, ec)) {
        if (e.path().extension() != ".wav") continue;
        const std::string stem = e.path().stem().string();
        if (paths::slug(stem, 24) == stem) out.push_back(stem);
    }
    std::sort(out.begin(), out.end());
    if (out.size() > 400) out.resize(400);
    return out;
}

std::vector<Meta> list_samples() {
    std::vector<Meta> rows;
    for (const auto& n : sample_names()) {
        Meta m;
        try {
            m = Meta::from_json(read_file(paths::samples_dir() + "/" + n + ".json", size_t(4) << 20));
        } catch (const std::exception&) {
            m = Meta{};
        }
        m.name = n;
        rows.push_back(std::move(m));
    }
    return rows;
}

// The built-in source (no file needed): four bars of soul at 90 bpm in A minor -- electric piano chords, a string
// pad and a sung-like 'ooh' phrase -- made with this package's own instruments.
std::pair<Stereo, Meta> builtin() {
    std::lock_guard<std::mutex> lk(g_mu);
    if (g_builtin) return *g_builtin;
    RenderCtx ctx(90.0, 0, false, 41);
    const int chords[4][5] = {{57, 60, 64, 67, 71}, {50, 57, 60, 65, 64}, {55, 59, 62, 65, 69}, {48, 55, 59, 64, 62}};
    std::vector<NoteEv> notes, pad_notes;
    for (int b = 0; b < 4; ++b) {
        for (double o : {0.0, 2.5})
            for (int nn : chords[b]) notes.push_back({b * 4 + o, o == 0 ? 1.6 : 1.2, nn, 86 - (o > 0 ? 8 : 0)});
        for (int j = 1; j < 4; ++j) pad_notes.push_back({b * 4.0, 4.0, chords[b][j] + 12, 60});
    }
    auto& cs = Registry::instance().instrument("coilsnake");
    Stereo ep = cs.render_notes(notes, cs.preset("Lazy Suitcase"), ctx);
    const size_t n = ep.size();
    auto& neb = Registry::instance().instrument("nebula");
    Stereo pad = neb.render_notes(pad_notes, neb.preset(neb.preset_names().at(0)), ctx, n);
    const int sr = SR;
    struct M { double t0, d; int p; };
    const M mel[] = {{0, 1.5, 69}, {2, 1, 72}, {3, 1, 71}, {4, 2, 69}, {6.5, 1.5, 65}, {8, 1.5, 67}, {10, 1, 71},
                     {11, 1, 69}, {12, 3, 64}};
    Vec ooh(n, 0.0);
    for (const auto& e : mel) {
        const size_t a = size_t(e.t0 * ctx.spb() * sr);
        if (a >= n) continue;
        size_t m = size_t(e.d * ctx.spb() * sr);
        if (a + m > n) m = n - a;
        const Vec tt = tvec(m, sr);
        const Vec f = map(tt, [&](double t) {
            return midi_hz(e.p + 0.3 * std::sin(TWO_PI * 5.3 * t) * clip(t / 0.3, 0.0, 1.0));
        });
        const Vec src = osc("saw", f, m, sr, 0.5, ctx.rng, 0.0);
        const auto tr = vocode::vowel_track(e.p < 70 ? "ooh" : "aah", m, sr);
        const Vec y = vocode::formant_filter(src, tr, sr, 1.0);
        const double len = e.d * ctx.spb();
        for (size_t i = 0; i < m; ++i)
            ooh[a + i] += y[i] * clip(tt[i] / 0.05, 0.0, 1.0) * clip((len - tt[i]) / 0.08, 0.0, 1.0);
    }
    Stereo x = scaled(ep, 0.9);
    axpy(x, pad, 0.5);
    axpy(x, Stereo(ooh, ooh), 0.5);
    x = reverb(x, 0.5, 0.18, 0.5, sr);
    x *= 0.8 / (std::max(maxabs(x.l), maxabs(x.r)) + 1e-9);
    Meta meta = describe(x);
    meta.name = "";
    meta.source = "built-in soul loop";
    meta.bpm = 90.0;
    meta.key = "Am";
    g_builtin = std::make_pair(x, meta);
    return *g_builtin;
}

std::pair<Stereo, Meta> load(const std::string& name) {
    if (name.empty()) return builtin();
    if (paths::slug(name, 24) != name) {   // never a path: only library names
        auto [x, meta] = builtin();
        meta.missing = name;
        return {x, meta};
    }
    const std::string f = paths::samples_dir() + "/" + name + ".wav";
    std::error_code ec;
    const auto sz = fs::file_size(f, ec);
    if (ec) {
        auto [x, meta] = builtin();
        meta.missing = name;
        return {x, meta};
    }
    const auto mt = fs::last_write_time(f, ec).time_since_epoch().count();
    const std::string key = std::to_string(sz) + ":" + std::to_string(mt);
    {
        std::lock_guard<std::mutex> lk(g_mu);
        for (auto it = g_cache.begin(); it != g_cache.end(); ++it)
            if (std::get<0>(*it) == name && std::get<1>(*it) == key) {
                g_cache.splice(g_cache.end(), g_cache, it);
                return {std::get<2>(g_cache.back()), std::get<3>(g_cache.back())};
            }
    }
    auto [x, rate] = read_wav(f);
    if (rate != SR) x = resample(x, double(rate) / SR);
    Meta meta;
    try {
        meta = Meta::from_json(read_file(paths::samples_dir() + "/" + name + ".json", size_t(4) << 20));
    } catch (const std::exception&) {
        meta = describe(x);
    }
    meta.name = name;
    std::lock_guard<std::mutex> lk(g_mu);
    g_cache.remove_if([&](const auto& e) { return std::get<0>(e) == name; });
    g_cache.emplace_back(name, key, x, meta);
    while (g_cache.size() > 3) g_cache.pop_front();
    return {x, meta};
}

}  // namespace pmg::dsp::samples
