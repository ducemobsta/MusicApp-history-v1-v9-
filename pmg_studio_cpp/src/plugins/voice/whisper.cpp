// whisper.cpp bridge (port of pmg_dsp/voice/whisper.py). See include/pmg/plugins/whisper.h.
#include "pmg/plugins/whisper.h"

#include "pmg/plugins/proc.h"

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <map>
#include <mutex>
#include <regex>
#include <set>
#include <sstream>
#include <thread>
#include <unistd.h>

namespace fs = std::filesystem;

namespace pmg::dsp::whisper {
namespace {

const std::vector<std::string> BIN_NAMES = {"whisper-cli", "whisper-cpp", "whisper.cpp", "whisper-main"};
const std::vector<std::string> MODEL_PREF = {"small.en", "base.en",  "small",          "base",     "medium.en", "medium",
                                             "tiny.en",  "tiny",     "large-v3-turbo", "large-v3", "large-v2",  "large"};
const std::set<std::string> DTW_PRESETS = {"tiny",   "tiny.en",   "base",     "base.en",  "small",    "small.en",
                                           "medium", "medium.en", "large.v1", "large.v2", "large.v3", "large.v3.turbo"};
constexpr uintmax_t MIN_MODEL_BYTES = 10'000'000;
constexpr uintmax_t MAX_JSON_BYTES = 64u << 20;

std::string env(const char* k) {
    const char* v = std::getenv(k);
    return v ? std::string(v) : std::string();
}

fs::path home() {
    const std::string h = env("HOME");
    return h.empty() ? fs::path(".") : fs::path(h);
}

fs::path expand(const std::string& p) {
    if (!p.empty() && p[0] == '~') return home() / p.substr(p.size() > 1 && p[1] == '/' ? 2 : 1);
    return fs::path(p);
}

std::vector<fs::path> home_dirs() {
    const fs::path h = home();
    std::vector<fs::path> out = {h / "whisper.cpp", h / "src" / "whisper.cpp", h / "git" / "whisper.cpp",
                                 h / "projects" / "whisper.cpp", h / "storage" / "shared" / "whisper.cpp",
                                 "/opt/whisper.cpp", "/usr/local/share/whisper.cpp"};
    const std::string pre = env("PREFIX");   // Termux
    if (!pre.empty()) {
        out.push_back(fs::path(pre) / "share" / "whisper.cpp");
        out.push_back(fs::path(pre) / "opt" / "whisper.cpp");
    }
    return out;
}

bool is_file(const fs::path& p) {
    std::error_code ec;
    return fs::is_regular_file(p, ec);
}

std::string model_tag(const std::string& filename) {
    static const std::regex re("^ggml-(.+?)(?:-q\\d.*)?\\.bin$");
    std::smatch m;
    return std::regex_match(filename, m, re) ? m[1].str() : "";
}

std::pair<size_t, std::string> model_rank(const fs::path& p) {
    const std::string name = p.filename().string(), tag = model_tag(name);
    auto it = std::find(MODEL_PREF.begin(), MODEL_PREF.end(), tag.empty() ? name : tag);
    return {size_t(it - MODEL_PREF.begin()), name};
}

const std::string& help_text(const std::string& binary) {   // lru_cache in the original
    static std::mutex mu;
    static std::map<std::string, std::string> cache;
    std::lock_guard<std::mutex> lk(mu);
    auto it = cache.find(binary);
    if (it != cache.end()) return it->second;
    const proc::Result r = proc::run({binary, "--help"}, 20.0, 1 << 20);
    return cache[binary] = r.out + r.err;
}

bool has(const std::string& hay, const std::string& needle) { return hay.find(needle) != std::string::npos; }

std::optional<double> ts_seconds(const std::string& s) {
    static const std::regex re("(\\d+):(\\d+):(\\d+)[.,](\\d+)");
    std::smatch m;
    if (s.empty() || !std::regex_search(s, m, re)) return std::nullopt;
    return std::stoi(m[1]) * 3600.0 + std::stoi(m[2]) * 60.0 + std::stoi(m[3]) + std::stoi(m[4]) / 1000.0;
}

std::vector<std::string> split_ws(const std::string& s) {
    std::istringstream is(s);
    std::vector<std::string> out;
    for (std::string w; is >> w;) out.push_back(w);
    return out;
}

std::string trim(const std::string& s) {
    const size_t a = s.find_first_not_of(" \t\r\n"), b = s.find_last_not_of(" \t\r\n");
    return a == std::string::npos ? "" : s.substr(a, b - a + 1);
}

// a private temp folder, removed on scope exit
class TempDir {
public:
    TempDir() {
        std::string base = env("TMPDIR");
        if (base.empty()) base = fs::temp_directory_path().string();
        std::string tmpl = (fs::path(base) / "voxlyra_wh_XXXXXX").string();
        std::vector<char> buf(tmpl.begin(), tmpl.end());
        buf.push_back('\0');
        if (!::mkdtemp(buf.data())) throw WhisperError("could not make a temp folder");
        path_ = buf.data();
    }
    ~TempDir() {
        std::error_code ec;
        fs::remove_all(path_, ec);
    }
    TempDir(const TempDir&) = delete;
    TempDir& operator=(const TempDir&) = delete;
    const fs::path& path() const { return path_; }

private:
    fs::path path_;
};

std::string join_words(const std::vector<voice::TimedWord>& w) {
    std::string s;
    for (const auto& x : w) s += (s.empty() ? "" : " ") + x.text;
    return s;
}

}  // namespace

std::string find_binary() {
    const std::string e = env("PMG_WHISPER_BIN");
    if (!e.empty()) {
        const fs::path p = expand(e);
        return is_file(p) && proc::is_exec(p.string()) ? p.string() : "";
    }
    for (const auto& n : BIN_NAMES) {
        const std::string w = proc::which(n);
        if (!w.empty()) return w;
    }
    for (const auto& d : home_dirs())
        for (const char* rel : {"build/bin/whisper-cli", "build/bin/main", "bin/whisper-cli", "whisper-cli", "main",
                                "build/bin/Release/whisper-cli.exe", "build/bin/whisper-cli.exe"}) {
            const fs::path p = d / rel;
            if (is_file(p) && proc::is_exec(p.string())) return p.string();
        }
    return "";
}

std::string find_model(const std::string& binary, const std::string& language) {
    const std::string e = env("PMG_WHISPER_MODEL");
    if (!e.empty()) {
        const fs::path p = expand(e);
        return is_file(p) ? p.string() : "";
    }
    std::vector<fs::path> dirs;
    for (const auto& d : home_dirs()) dirs.push_back(d / "models");
    dirs.push_back(home() / "models");
    dirs.push_back(home() / ".cache" / "whisper");
    dirs.push_back(home() / ".local" / "share" / "whisper");
    if (!binary.empty()) {
        std::error_code ec;
        const fs::path b = fs::weakly_canonical(binary, ec);
        dirs.push_back(b.parent_path() / "models");
        dirs.push_back(b.parent_path().parent_path() / "models");
        dirs.push_back(b.parent_path().parent_path().parent_path() / "models");
    }
    std::set<fs::path> cands;
    for (const auto& d : dirs) {
        std::error_code ec;
        if (!fs::is_directory(d, ec)) continue;
        for (fs::directory_iterator it(d, ec), end; !ec && it != end; it.increment(ec)) {
            const std::string name = it->path().filename().string();
            if (name.rfind("ggml-", 0) != 0 || name.size() < 4 || name.substr(name.size() - 4) != ".bin") continue;
            if (has(name, "silero") || has(name, "vad")) continue;
            std::error_code e2;
            if (!it->is_regular_file(e2) || it->file_size(e2) <= MIN_MODEL_BYTES) continue;
            cands.insert(it->path());
        }
    }
    std::vector<fs::path> v(cands.begin(), cands.end());
    if (language != "en" && language != "english") {
        std::vector<fs::path> multi;
        for (const auto& p : v)
            if (!has(p.filename().string(), ".en")) multi.push_back(p);
        if (!multi.empty()) v = multi;
    }
    if (v.empty()) return "";
    std::sort(v.begin(), v.end(), [](const fs::path& a, const fs::path& b) { return model_rank(a) < model_rank(b); });
    return v.front().string();
}

JsonValue status() {
    const std::string b = find_binary(), m = find_model(b);
    const bool ready = !b.empty() && !m.empty();
    JsonValue::Object o;
    o["binary"] = b.empty() ? JsonValue(nullptr) : JsonValue(b);
    o["model"] = m.empty() ? JsonValue(nullptr) : JsonValue(m);
    o["ready"] = ready;
    o["hint"] = ready ? JsonValue(nullptr)
                      : JsonValue("set PMG_WHISPER_BIN to whisper-cli and PMG_WHISPER_MODEL to a ggml-*.bin model "
                                  "(e.g. ggml-base.en.bin)");
    return JsonValue(std::move(o));
}

void write_16k(const Vec& mono, int sr, const std::string& path) {
    Vec m = mono;
    if (sr != 16000 && !m.empty()) {
        if (sr > 16000) {
            const int k = std::max(1, int(std::lround(double(sr) / 16000.0)));
            if (k > 1) {   // np.convolve(m, ones(k)/k, "same")
                const size_t n = m.size(), off = size_t(k - 1) / 2;
                Vec pre(n + 1, 0.0), y(n);
                for (size_t i = 0; i < n; ++i) pre[i + 1] = pre[i] + m[i];
                for (size_t i = 0; i < n; ++i) {
                    const long hi = long(i + off), lo = hi - k + 1;
                    const size_t a = size_t(std::max(0L, lo)), b = size_t(std::min(long(n) - 1, hi)) + 1;
                    y[i] = (pre[b] - pre[a]) / k;
                }
                m.swap(y);
            }
        }
        const size_t nn = size_t(double(m.size()) * 16000.0 / sr);
        Vec r(nn);
        const double step = double(sr) / 16000.0;
        for (size_t i = 0; i < nn; ++i) {
            const double t = double(i) * step;
            const size_t a = std::min(m.size() - 1, size_t(t));
            const size_t b = std::min(m.size() - 1, a + 1);
            const double f = t - double(a);
            r[i] = m[a] + (m[b] - m[a]) * f;
        }
        m.swap(r);
    }
    double pk = 0.0;
    for (double v : m) pk = std::max(pk, std::fabs(v));
    std::ofstream f(path, std::ios::binary);
    if (!f) throw WhisperError("could not write " + path);
    auto u32 = [&](uint32_t v) { for (int i = 0; i < 4; ++i) f.put(char((v >> (8 * i)) & 0xFF)); };
    auto u16 = [&](uint16_t v) { f.put(char(v & 0xFF)); f.put(char(v >> 8)); };
    const uint32_t data = uint32_t(m.size() * 2);
    f.write("RIFF", 4); u32(36 + data); f.write("WAVEfmt ", 8); u32(16); u16(1); u16(1); u32(16000); u32(32000);
    u16(2); u16(16); f.write("data", 4); u32(data);
    for (double v : m) {
        const double s = pk > 0 ? v / pk * 0.9 : 0.0;
        u16(uint16_t(int16_t(std::lround(clip(s, -1.0, 1.0) * 32767.0))));
    }
}

std::vector<voice::TimedWord> parse_json(const JsonValue& data) {
    static const std::regex noise("^[\\[\\(].*[\\]\\)]$|^\\W*$");
    std::vector<voice::TimedWord> out;
    if (!data.is_object() || !data.has("transcription") || !data["transcription"].is_array()) return out;
    for (const auto& seg : data["transcription"].as_array()) {
        if (!seg.is_object()) continue;
        const std::string txt = trim(seg.has("text") && seg["text"].is_string() ? seg["text"].as_string() : "");
        std::optional<double> t0, t1;
        if (seg.has("offsets") && seg["offsets"].is_object() && seg["offsets"].has("from") &&
            seg["offsets"]["from"].is_number()) {
            t0 = seg["offsets"]["from"].as_number() / 1000.0;
            if (seg["offsets"].has("to") && seg["offsets"]["to"].is_number()) t1 = seg["offsets"]["to"].as_number() / 1000.0;
        } else if (seg.has("timestamps") && seg["timestamps"].is_object()) {
            const auto& ts = seg["timestamps"];
            t0 = ts_seconds(ts.has("from") && ts["from"].is_string() ? ts["from"].as_string() : "");
            t1 = ts_seconds(ts.has("to") && ts["to"].is_string() ? ts["to"].as_string() : "");
        }
        if (txt.empty() || std::regex_match(txt, noise) || !t0 || !t1) continue;
        const auto words = split_ws(txt);
        if (words.size() == 1) {
            out.push_back({words[0], *t0, std::max(*t1, *t0 + 0.05)});
        } else {   // a multi-word segment: share its span by letter count
            size_t tot = 0;
            for (const auto& w : words) tot += w.size();
            tot = std::max<size_t>(1, tot);
            double t = *t0;
            for (const auto& w : words) {
                const double d = (*t1 - *t0) * double(w.size()) / double(tot);
                out.push_back({w, t, t + d});
                t += d;
            }
        }
    }
    return out;
}

std::vector<voice::TimedWord> parse_stdout(const std::string& text) {
    static const std::regex line_re("\\[(\\d+:\\d+:\\d+[.,]\\d+)\\s*-->\\s*(\\d+:\\d+:\\d+[.,]\\d+)\\]\\s*(.*)");
    JsonValue::Array segs;
    std::istringstream is(text);
    for (std::string line; std::getline(is, line);) {
        std::smatch m;
        if (!std::regex_search(line, m, line_re)) continue;
        JsonValue::Object ts, seg;   // assignments, not nested initializer lists (GCC 13 variant false positive)
        ts["from"] = m[1].str();
        ts["to"] = m[2].str();
        seg["timestamps"] = JsonValue(std::move(ts));
        seg["text"] = m[3].str();
        segs.emplace_back(std::move(seg));
    }
    JsonValue::Object data;
    data["transcription"] = JsonValue(std::move(segs));
    return parse_json(JsonValue(std::move(data)));
}

Transcript transcribe(const Vec& mono, int sr, const std::string& language, std::string binary, std::string model,
                      int threads, double timeout_s, const std::string& prompt) {
    if (binary.empty()) binary = find_binary();
    if (binary.empty()) throw WhisperError("whisper.cpp not found: set PMG_WHISPER_BIN to your whisper-cli (or main) binary");
    if (model.empty()) model = find_model(binary, language);
    if (model.empty()) throw WhisperError("no whisper model found: set PMG_WHISPER_MODEL to a ggml-*.bin file");
    std::string lang;
    for (char c : language) {
        const char l = char(std::tolower(static_cast<unsigned char>(c)));
        if (l >= 'a' && l <= 'z' && lang.size() < 8) lang += l;
    }
    if (lang.empty()) lang = "en";
    if (threads <= 0) threads = int(std::min(8u, std::max(1u, std::thread::hardware_concurrency())));
    const std::string& hp = help_text(binary);
    TempDir td;
    const fs::path wav = td.path() / "in16k.wav", base = td.path() / "out";
    write_16k(mono, sr, wav.string());
    std::vector<std::string> cmd = {binary, "-m", model, "-f", wav.string(), "-l", lang, "-t", std::to_string(threads),
                                    "-oj", "-of", base.string(), "-ml", "1"};
    if (has(hp, "--split-on-word") || has(hp, "-sow")) cmd.push_back("-sow");
    if (has(hp, "--no-prints")) cmd.push_back("-np");
    if (!prompt.empty() && has(hp, "--prompt")) {
        cmd.push_back("--prompt");
        cmd.push_back(prompt.substr(0, 400));
    }
    std::string dtw = model_tag(fs::path(model).filename().string());
    std::replace(dtw.begin(), dtw.end(), '-', '.');
    std::vector<std::vector<std::string>> tries;
    if (has(hp, "--dtw") && DTW_PRESETS.count(dtw)) {
        auto c = cmd;
        c.push_back("-dtw");
        c.push_back(dtw);
        tries.push_back(c);
    }
    tries.push_back(cmd);
    std::string last;
    for (const auto& c : tries) {
        const proc::Result r = proc::run(c, timeout_s, 16u << 20);
        if (r.timed_out) {
            std::ostringstream os;
            os << "whisper.cpp took longer than " << timeout_s << "s";
            throw WhisperError(os.str());
        }
        if (r.code == -1 && r.out.empty() && r.err.empty()) throw WhisperError("could not run whisper.cpp: " + binary);
        const fs::path jf = base.string() + ".json";
        std::error_code ec;
        if (r.code == 0 && is_file(jf) && fs::file_size(jf, ec) <= MAX_JSON_BYTES) {
            std::vector<voice::TimedWord> words;
            try {
                std::ifstream in(jf, std::ios::binary);
                std::stringstream ss;
                ss << in.rdbuf();
                words = parse_json(JsonValue::parse(ss.str()));
            } catch (const std::exception&) {
                words = parse_stdout(r.out);
            }
            return {words, join_words(words), model, binary};
        }
        if (r.code == 0 && !trim(r.out).empty()) {
            const auto words = parse_stdout(r.out);
            return {words, join_words(words), model, binary};
        }
        last = !r.err.empty() ? r.err : r.out;
        if (last.size() > 400) last = last.substr(last.size() - 400);
    }
    throw WhisperError("whisper.cpp failed: " + trim(last));
}

}  // namespace pmg::dsp::whisper
