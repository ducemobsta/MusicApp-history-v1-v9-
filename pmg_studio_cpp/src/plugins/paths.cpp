// Where the user's own sounds live, and which files a plugin may read (port of pmg_dsp/paths.py).
#include "pmg/plugins/paths.h"
#include "pmg/plugins/plugin.h"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdlib>
#include <filesystem>
#include <mutex>
#include <set>

namespace fs = std::filesystem;

namespace pmg::dsp::paths {

const std::vector<std::string> AUDIO_EXT = {".mp3", ".wav", ".m4a", ".flac", ".ogg", ".opus",
                                            ".aac", ".wma", ".aif", ".aiff"};

namespace {

std::mutex g_mu;
std::optional<std::vector<std::string>> g_sf_dirs;
std::optional<std::string> g_samples;

std::string env(const char* k) {
    const char* v = std::getenv(k);
    return v ? std::string(v) : std::string();
}

std::string user_home() {
    std::string h = env("HOME");
    return h.empty() ? std::string("/") : h;
}

std::vector<std::string> split_paths(const std::string& s) {
    std::vector<std::string> out;
    size_t a = 0;
    while (a <= s.size()) {
        size_t b = s.find(':', a);
        if (b == std::string::npos) b = s.size();
        if (b > a) out.push_back(s.substr(a, b - a));
        a = b + 1;
    }
    return out;
}

std::vector<std::string> uniq_dirs(const std::vector<std::string>& cands) {
    std::set<std::string> seen;
    std::vector<std::string> out;
    for (const auto& d : cands) {
        std::error_code ec;
        const fs::path r = fs::weakly_canonical(fs::path(expand_user(d)), ec);
        if (ec || !fs::is_directory(r, ec) || ec) continue;
        if (seen.insert(r.string()).second) out.push_back(r.string());
    }
    return out;
}

bool is_within(const fs::path& p, const fs::path& root) {
    auto pi = p.begin();
    for (auto ri = root.begin(); ri != root.end(); ++ri, ++pi) {
        if (ri->empty()) continue;            // trailing separator
        if (pi == p.end() || *pi != *ri) return false;
    }
    return true;
}

std::string lower_ext(const fs::path& p) { return lower(p.extension().string()); }

}  // namespace

std::string expand_user(const std::string& p) {
    if (p == "~") return user_home();
    if (p.rfind("~/", 0) == 0) return (fs::path(user_home()) / p.substr(2)).string();
    return p;
}

std::string home() {
    const std::string e = env("PMG_STUDIO_HOME");
    return expand_user(e.empty() ? (fs::path(user_home()) / "PMGStudio").string() : e);
}

void configure(const std::optional<std::vector<std::string>>& sf, const std::optional<std::string>& samples) {
    std::lock_guard<std::mutex> lk(g_mu);
    if (sf) {
        if (sf->empty()) g_sf_dirs.reset(); else g_sf_dirs = *sf;
    }
    if (samples) {
        if (samples->empty()) g_samples.reset(); else g_samples = *samples;
    }
}

std::string samples_dir() {
    const std::string e = env("PMG_DSP_SAMPLES");
    if (!e.empty()) return expand_user(e);
    std::lock_guard<std::mutex> lk(g_mu);
    return g_samples ? *g_samples : (fs::path(home()) / "samples").string();
}

std::vector<std::string> soundfont_dirs() {
    const std::string e = env("PMG_DSP_SF2");
    if (!e.empty()) return uniq_dirs(split_paths(e));
    std::vector<std::string> c;
    {
        std::lock_guard<std::mutex> lk(g_mu);
        if (g_sf_dirs) c = *g_sf_dirs;
    }
    c.push_back((fs::path(home()) / "soundfonts").string());
    c.push_back((fs::path(home()) / "sounds").string());
    return uniq_dirs(c);
}

std::vector<std::string> downloads_dirs() {
    const fs::path h = user_home();
    return uniq_dirs({(h / "storage" / "downloads").string(), (h / "storage" / "shared" / "Download").string(),
                      (h / "Downloads").string(), "/sdcard/Download", "/storage/emulated/0/Download"});
}

std::vector<std::string> music_dirs() {
    const fs::path h = user_home();
    return uniq_dirs({(h / "storage" / "music").string(), (h / "storage" / "shared" / "Music").string(),
                      (h / "Music").string()});
}

std::vector<std::string> input_roots() {
    std::vector<std::string> c = {home(), user_home()};
    for (auto& d : downloads_dirs()) c.push_back(d);
    for (auto& d : music_dirs()) c.push_back(d);
    for (auto& d : split_paths(env("PMG_DSP_INPUTS"))) c.push_back(d);
    return uniq_dirs(c);
}

std::string safe_input(const std::string& path, const std::vector<std::string>& exts, uint64_t max_bytes) {
    const std::string raw = trim(path);
    if (raw.empty() || raw.find('\0') != std::string::npos) throw PluginError("give a file");
    const fs::path p(expand_user(raw));
    std::vector<fs::path> cands;
    if (p.is_absolute()) {
        cands.push_back(p);
    } else {
        for (auto& d : downloads_dirs()) cands.push_back(fs::path(d) / p);
        for (auto& d : music_dirs()) cands.push_back(fs::path(d) / p);
        cands.push_back(fs::path(home()) / "inbox" / p);
        cands.push_back(fs::path(home()) / p);
    }
    const auto roots = input_roots();
    for (const auto& c : cands) {
        std::error_code ec;
        const fs::path full = fs::weakly_canonical(c, ec);   // resolves symlinks: a link out of the roots is refused
        if (ec || !fs::is_regular_file(full, ec) || ec) continue;
        const std::string ext = lower_ext(full);
        if (std::find(exts.begin(), exts.end(), ext) == exts.end()) {
            std::string all;
            for (auto& e : exts) all += (all.empty() ? "" : " ") + e;
            throw PluginError(full.filename().string() + ": not one of " + all);
        }
        bool inside = false;
        for (const auto& r : roots) inside = inside || is_within(full, fs::path(r));
        if (!inside)
            throw PluginError(full.filename().string() +
                              ": only files in the studio home, your home folder or the Download / Music folders");
        const auto sz = fs::file_size(full, ec);
        if (ec || sz > max_bytes)
            throw PluginError(full.filename().string() + ": larger than " + std::to_string(max_bytes >> 20) + " MB");
        return full.string();
    }
    const auto dl = downloads_dirs();
    std::string where = dl.empty() ? "Download" : dl[0] + (dl.size() > 1 ? ", " + dl[1] : "");
    throw PluginError("no file '" + raw.substr(0, 80) + "' (looked in " + where + ")");
}

std::string slug(const std::string& name, size_t maxlen) {
    std::string s;
    bool us = false;
    for (char ch : lower(name)) {
        const bool ok = (ch >= 'a' && ch <= 'z') || (ch >= '0' && ch <= '9');
        if (ok) { s += ch; us = false; }
        else if (!us) { s += '_'; us = true; }
    }
    auto strip = [](std::string v) {
        size_t a = v.find_first_not_of('_');
        if (a == std::string::npos) return std::string();
        size_t b = v.find_last_not_of('_');
        return v.substr(a, b - a + 1);
    };
    s = strip(s);
    s = strip(s.substr(0, maxlen));
    return s.empty() ? std::string("sample") : s;
}

std::vector<AudioFile> find_audio(const std::optional<std::vector<std::string>>& dirs, size_t limit) {
    std::vector<std::string> ds;
    if (dirs) ds = *dirs;
    else {
        ds = downloads_dirs();
        for (auto& d : music_dirs()) ds.push_back(d);
    }
    std::vector<AudioFile> rows;
    for (const auto& d : ds) {
        std::error_code ec;
        fs::directory_iterator it(d, ec), end;
        if (ec) continue;
        for (; it != end; it.increment(ec)) {
            if (ec) break;
            const auto& f = it->path();
            const std::string nm = f.filename().string();
            if (nm.empty() || nm[0] == '.') continue;
            std::error_code e2;
            if (!it->is_regular_file(e2) || e2) continue;
            const std::string ext = lower_ext(f);
            if (std::find(AUDIO_EXT.begin(), AUDIO_EXT.end(), ext) == AUDIO_EXT.end()) continue;
            const auto sz = fs::file_size(f, e2);
            if (e2) continue;
            const auto mt = fs::last_write_time(f, e2);
            if (e2) continue;
            const auto secs = std::chrono::duration_cast<std::chrono::seconds>(mt.time_since_epoch()).count();
            rows.push_back({f.string(), nm, std::round(double(sz) / 1e4) / 100.0, int64_t(secs)});
        }
    }
    std::stable_sort(rows.begin(), rows.end(), [](const AudioFile& a, const AudioFile& b) { return a.t > b.t; });
    if (rows.size() > limit) rows.resize(limit);
    return rows;
}

}  // namespace pmg::dsp::paths
