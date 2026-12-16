// VoxLyra text side: the phoneme table and text -> phonemes (port of pmg_dsp/voice/phonemes.py and g2p.py).
//
// Lookup order: the user's lexicon (JSON, <presets>/voxlyra/lexicon.json) -> bundled CMUdict (BSD, embedded) ->
// letter rules for unknown words. Numbers are spelled out.
#include "pmg/json.h"
#include "pmg/plugins/kit.h"
#include "pmg/plugins/voice.h"

#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <list>
#include <mutex>
#include <regex>
#include <set>
#include <sstream>
#include <unordered_map>

namespace fs = std::filesystem;

namespace pmg::dsp::voice {
namespace {
#include "../data/cmudict.inc"

std::vector<std::string> split_ws(const std::string& s) {
    std::vector<std::string> out;
    std::istringstream is(s);
    std::string t;
    while (is >> t) out.push_back(t);
    return out;
}

std::string upper(std::string s) {
    for (auto& c : s) c = char(std::toupper(static_cast<unsigned char>(c)));
    return s;
}
}  // namespace

// ============================================================================ phonemes
const std::array<char, 5> CARDINALS = {'a', 'e', 'i', 'o', 'u'};

namespace {

const std::vector<Noise> S_NOISE = {{5600.0, 2600.0, 0.0}, {8200.0, 2600.0, -5.0}};
const std::vector<Noise> SH_NOISE = {{2700.0, 1300.0, 0.0}, {4300.0, 2200.0, -4.0}};
const std::vector<Noise> F_NOISE = {{4500.0, 7000.0, -9.0}};
const std::vector<Noise> TH_NOISE = {{5200.0, 6500.0, -11.0}};
const std::vector<Noise> P_BURST = {{900.0, 1800.0, -4.0}, {3000.0, 3000.0, -12.0}};
const std::vector<Noise> T_BURST = {{4400.0, 3200.0, 0.0}, {7000.0, 3000.0, -6.0}};
const std::vector<Noise> K_BURST = {{2100.0, 1100.0, 0.0}, {4200.0, 2400.0, -9.0}};

int cix(char v) { return int(std::find(CARDINALS.begin(), CARDINALS.end(), v) - CARDINALS.begin()); }

Ph V(const char* s, double f1, double f2, double f3, double dur, std::vector<std::pair<char, double>> card) {
    Ph p;
    p.sym = s;
    p.kind = "vowel";
    p.F = {f1, f2, f3};
    p.av = 1.0;
    p.dur = dur;
    for (auto& [v, w] : card) p.card.push_back({cix(v), w});
    return p;
}
Ph S(const char* s, const char* kind, bool voiced, double f1, double f2, double f3, double av, double af,
     const std::vector<Noise>* noise, double dur, std::vector<std::pair<char, double>> card = {}) {
    Ph p;
    p.sym = s;
    p.kind = kind;
    p.voiced = voiced;
    p.F = {f1, f2, f3};
    p.av = av;
    p.af = af;
    if (noise) p.noise = *noise;
    p.dur = dur;
    for (auto& [v, w] : card) p.card.push_back({cix(v), w});
    return p;
}

const std::vector<Ph>& table() {
    static const std::vector<Ph> T = [] {
        std::vector<Ph> t = {
            V("IY", 280, 2250, 2950, 0.13, {{'i', 1.0}}),
            V("IH", 400, 1950, 2550, 0.09, {{'i', 0.6}, {'e', 0.4}}),
            V("EH", 550, 1800, 2500, 0.11, {{'e', 1.0}}),
            V("AE", 680, 1700, 2420, 0.15, {{'a', 0.6}, {'e', 0.4}}),
            V("AA", 740, 1120, 2450, 0.14, {{'a', 1.0}}),
            V("AO", 580, 880, 2420, 0.14, {{'o', 1.0}}),
            V("AH", 630, 1200, 2400, 0.09, {{'a', 0.7}, {'o', 0.3}}),
            V("UH", 450, 1050, 2250, 0.09, {{'u', 0.6}, {'o', 0.4}}),
            V("UW", 310, 900, 2250, 0.13, {{'u', 1.0}}),
            V("ER", 490, 1350, 1700, 0.13, {{'e', 0.5}, {'o', 0.5}}),
            V("EY", 480, 1950, 2550, 0.15, {{'e', 1.0}}),
            V("AY", 720, 1150, 2450, 0.17, {{'a', 1.0}}),
            V("AW", 720, 1150, 2450, 0.17, {{'a', 1.0}}),
            V("OW", 520, 900, 2400, 0.15, {{'o', 1.0}}),
            V("OY", 560, 860, 2420, 0.18, {{'o', 1.0}}),
            S("W", "glide", true, 300, 650, 2200, 0.75, 0, nullptr, 0.06, {{'u', 1.0}}),
            S("Y", "glide", true, 270, 2100, 3000, 0.75, 0, nullptr, 0.06, {{'i', 1.0}}),
            S("L", "liquid", true, 360, 1150, 2800, 0.7, 0, nullptr, 0.065, {{'o', 0.5}, {'u', 0.5}}),
            S("R", "liquid", true, 330, 1100, 1450, 0.72, 0, nullptr, 0.065, {{'o', 0.5}, {'e', 0.5}}),
            S("M", "nasal", true, 280, 1000, 2250, 0.55, 0, nullptr, 0.07, {{'u', 1.0}}),
            S("N", "nasal", true, 280, 1600, 2600, 0.55, 0, nullptr, 0.065, {{'e', 0.5}, {'u', 0.5}}),
            S("NG", "nasal", true, 280, 2200, 2750, 0.55, 0, nullptr, 0.075, {{'u', 1.0}}),
            S("S", "fric", false, 320, 1700, 2600, 0.0, 0.55, &S_NOISE, 0.10),
            S("Z", "fric", true, 300, 1700, 2600, 0.35, 0.38, &S_NOISE, 0.08),
            S("SH", "fric", false, 320, 1850, 2500, 0.0, 0.6, &SH_NOISE, 0.11),
            S("ZH", "fric", true, 300, 1850, 2500, 0.35, 0.4, &SH_NOISE, 0.08),
            S("F", "fric", false, 320, 1000, 2300, 0.0, 0.3, &F_NOISE, 0.10),
            S("V", "fric", true, 300, 1000, 2300, 0.4, 0.14, &F_NOISE, 0.07),
            S("TH", "fric", false, 320, 1450, 2600, 0.0, 0.22, &TH_NOISE, 0.10),
            S("DH", "fric", true, 300, 1450, 2600, 0.45, 0.09, &TH_NOISE, 0.05),
            S("HH", "asp", false, 0, 0, 0, 0.0, 0.5, nullptr, 0.065),
            S("P", "stop", false, 300, 800, 2200, 0.0, 0.75, &P_BURST, 0.085),
            S("B", "stop", true, 300, 800, 2200, 0.12, 0.45, &P_BURST, 0.07),
            S("T", "stop", false, 320, 1750, 2600, 0.0, 0.8, &T_BURST, 0.08),
            S("D", "stop", true, 300, 1750, 2600, 0.12, 0.5, &T_BURST, 0.065),
            S("K", "stop", false, 320, 2000, 2500, 0.0, 0.8, &K_BURST, 0.085),
            S("G", "stop", true, 300, 2000, 2500, 0.12, 0.5, &K_BURST, 0.07),
            S("CH", "affr", false, 320, 1850, 2500, 0.0, 0.65, &SH_NOISE, 0.12),
            S("JH", "affr", true, 300, 1850, 2500, 0.15, 0.45, &SH_NOISE, 0.10),
        };
        const std::vector<const std::vector<Noise>*> ids = {&S_NOISE, &SH_NOISE, &F_NOISE, &TH_NOISE,
                                                            &P_BURST, &T_BURST, &K_BURST};
        for (auto& p : t) {
            if (p.noise.empty()) continue;
            for (size_t k = 0; k < ids.size(); ++k) {
                const auto& n = *ids[k];
                bool same = n.size() == p.noise.size();
                for (size_t j = 0; same && j < n.size(); ++j)
                    same = n[j].fc == p.noise[j].fc && n[j].bw == p.noise[j].bw && n[j].g == p.noise[j].g;
                if (same) { p.noise_id = int(k); break; }
            }
        }
        return t;
    }();
    return T;
}

const std::unordered_map<std::string, const Ph*>& index() {
    static const std::unordered_map<std::string, const Ph*> I = [] {
        std::unordered_map<std::string, const Ph*> m;
        for (const auto& p : table()) m[p.sym] = &p;
        return m;
    }();
    return I;
}

const std::set<std::vector<std::string>> ONSETS = {
    {"P", "L"}, {"P", "R"}, {"B", "L"}, {"B", "R"}, {"T", "R"}, {"D", "R"}, {"K", "L"}, {"K", "R"}, {"G", "L"},
    {"G", "R"}, {"F", "L"}, {"F", "R"}, {"TH", "R"}, {"SH", "R"}, {"S", "P"}, {"S", "T"}, {"S", "K"}, {"S", "M"},
    {"S", "N"}, {"S", "L"}, {"S", "W"}, {"T", "W"}, {"D", "W"}, {"K", "W"}, {"G", "W"}, {"P", "Y"}, {"B", "Y"},
    {"K", "Y"}, {"F", "Y"}, {"M", "Y"}, {"HH", "Y"}, {"V", "Y"}, {"S", "P", "R"}, {"S", "T", "R"}, {"S", "K", "R"},
    {"S", "P", "L"}, {"S", "K", "W"}, {"S", "K", "Y"}, {"S", "P", "Y"}};

}  // namespace

const std::map<std::string, std::pair<std::string, std::string>> DIPH = {
    {"EY", {"EH", "IY"}}, {"AY", {"AA", "IH"}}, {"AW", {"AA", "UH"}}, {"OW", {"AO", "UH"}}, {"OY", {"AO", "IY"}}};

const Ph* find_ph(const std::string& sym) {
    const auto& I = index();
    auto it = I.find(sym);
    return it == I.end() ? nullptr : it->second;
}

bool is_vowel(const std::string& sym) {
    const Ph* p = find_ph(sym);
    return p && p->kind == "vowel";
}

Phone strip_stress(const std::string& sym) {
    if (!sym.empty() && std::isdigit(static_cast<unsigned char>(sym.back())))
        return {sym.substr(0, sym.size() - 1), sym.back() - '0'};
    return {sym, -1};
}

std::vector<Syl> syllabify(const std::vector<Phone>& phones) {
    std::vector<size_t> idx;
    for (size_t i = 0; i < phones.size(); ++i)
        if (is_vowel(phones[i].first)) idx.push_back(i);
    if (idx.empty()) {
        if (phones.empty()) return {};
        Syl s;
        for (const auto& [p, _] : phones) s.onset.push_back(p);
        return {s};
    }
    std::vector<Syl> sylls(idx.size());
    for (size_t j = 0; j < idx.size(); ++j) {
        sylls[j].nuc = phones[idx[j]].first;
        sylls[j].stress = std::max(0, phones[idx[j]].second);
    }
    for (size_t i = 0; i < idx[0]; ++i) sylls[0].onset.push_back(phones[i].first);
    for (size_t i = idx.back() + 1; i < phones.size(); ++i) sylls.back().coda.push_back(phones[i].first);
    for (size_t j = 0; j + 1 < idx.size(); ++j) {
        std::vector<std::string> mid;
        for (size_t i = idx[j] + 1; i < idx[j + 1]; ++i) mid.push_back(phones[i].first);
        size_t k = mid.size();   // how many consonants go to the next onset
        while (k > 1 && !ONSETS.count(std::vector<std::string>(mid.end() - long(k), mid.end()))) --k;
        if (k == 1 && !mid.empty() && mid.back() == "NG") k = 0;
        sylls[j].coda.assign(mid.begin(), mid.end() - long(k));
        sylls[j + 1].onset.assign(mid.end() - long(k), mid.end());
    }
    return sylls;
}

// ============================================================================ g2p
const std::vector<std::string> FUNCTION_WORDS = split_ws(
    "a an the of to in on at by for with from and or but nor so as is am are was were be been being it its "
    "i me my you your he him his she her we us our they them their this that these those do does did have has had "
    "will would can could shall should may might must not no than then there here what which who whom whose "
    "if when while up down out over into onto upon just very");

bool is_function_word(const std::string& w) {
    static const std::set<std::string> S(FUNCTION_WORDS.begin(), FUNCTION_WORDS.end());
    return S.count(w) > 0;
}

namespace {

const std::set<std::string> PUNCT = {".", ",", "!", "?", ";", ":", "\n"};

const std::unordered_map<std::string, std::string>& cmu() {
    static const std::unordered_map<std::string, std::string> L = [] {
        std::unordered_map<std::string, std::string> m;
        m.reserve(140000);
        for (const char* const* c = CMUDICT; *c; ++c) {
            const char* p = *c;
            while (*p) {
                const char* e = std::strchr(p, '\n');
                const size_t len = e ? size_t(e - p) : std::strlen(p);
                const char* sp = static_cast<const char*>(std::memchr(p, ' ', len));
                if (sp && size_t(sp - p) + 1 < len) m.emplace(std::string(p, sp), std::string(sp + 1, p + len));
                p += len + (e ? 1 : 0);
            }
        }
        return m;
    }();
    return L;
}

bool valid_phones(const std::string& s) {
    const auto toks = split_ws(s);
    if (toks.empty() || toks.size() > 40) return false;
    for (const auto& t : toks)
        if (!find_ph(strip_stress(upper(t)).first)) return false;
    return true;
}

// The user's lexicon, reloaded when the file changes; the word cache is cleared with it.
std::mutex g_lex_mu;
std::unordered_map<std::string, std::string> g_user;
std::optional<fs::file_time_type> g_user_mtime;
bool g_user_loaded = false;
std::unordered_map<std::string, std::vector<Phone>> g_word_cache;

void refresh_user_lex_locked() {
    const fs::path p = lexicon_path();
    std::error_code ec;
    std::optional<fs::file_time_type> m;
    if (fs::is_regular_file(p, ec)) {
        auto t = fs::last_write_time(p, ec);
        if (!ec) m = t;
    }
    if (g_user_loaded && m == g_user_mtime) return;
    g_user_loaded = true;
    g_user.clear();
    g_word_cache.clear();
    g_user_mtime = m;
    if (!m) return;
    const auto sz = fs::file_size(p, ec);
    if (ec || sz >= 512000) return;
    try {
        std::ifstream f(p, std::ios::binary);
        std::stringstream ss;
        ss << f.rdbuf();
        const JsonValue d = JsonValue::parse(ss.str());
        if (!d.is_object()) return;
        for (const auto& [k, v] : d.as_object())
            if (v.is_string() && valid_phones(v.as_string())) g_user[lower(trim(k))] = upper(v.as_string());
    } catch (const std::exception&) {
        g_user.clear();
    }
}

const std::vector<std::string> ONES = split_ws(
    "zero one two three four five six seven eight nine ten eleven twelve thirteen fourteen fifteen sixteen "
    "seventeen eighteen nineteen");
const std::vector<std::string> TENS = split_ws("_ _ twenty thirty forty fifty sixty seventy eighty ninety");

const std::vector<std::pair<std::string, std::string>> MULTI = {
    {"tion", "SH AH0 N"}, {"sion", "ZH AH0 N"}, {"eigh", "EY1"}, {"ough", "AO1"}, {"augh", "AO1"}, {"tch", "CH"},
    {"igh", "AY1"}, {"dge", "JH"}, {"ck", "K"}, {"ph", "F"}, {"sh", "SH"}, {"ch", "CH"}, {"th", "TH"}, {"wh", "W"},
    {"ng", "NG"}, {"qu", "K W"}, {"gh", ""}, {"ee", "IY1"}, {"ea", "IY1"}, {"oo", "UW1"}, {"ou", "AW1"},
    {"ow", "OW1"}, {"oi", "OY1"}, {"oy", "OY1"}, {"ai", "EY1"}, {"ay", "EY1"}, {"oa", "OW1"}, {"au", "AO1"},
    {"aw", "AO1"}, {"ew", "UW1"}, {"ie", "IY1"}, {"ei", "EY1"}, {"ue", "UW1"}, {"ar", "AA1 R"}, {"er", "ER1"},
    {"ir", "ER1"}, {"ur", "ER1"}, {"or", "AO1 R"}};
const std::map<char, std::string> SINGLE = {{'b', "B"}, {'d', "D"}, {'f', "F"}, {'h', "HH"}, {'j', "JH"},
                                            {'k', "K"}, {'l', "L"}, {'m', "M"}, {'n', "N"}, {'p', "P"},
                                            {'r', "R"}, {'t', "T"}, {'v', "V"}, {'w', "W"}, {'z', "Z"},
                                            {'x', "K S"}};
const std::map<char, std::string> LONG_V = {{'a', "EY1"}, {'e', "IY1"}, {'i', "AY1"}, {'o', "OW1"}, {'u', "UW1"}};
const std::map<char, std::string> SHORT_V = {{'a', "AE1"}, {'e', "EH1"}, {'i', "IH1"}, {'o', "AA1"}, {'u', "AH1"}};
bool isv(char c) { return c == 'a' || c == 'e' || c == 'i' || c == 'o' || c == 'u' || c == 'y'; }

std::string strip_chars(const std::string& s, const std::string& chars) {
    const size_t a = s.find_first_not_of(chars);
    if (a == std::string::npos) return "";
    return s.substr(a, s.find_last_not_of(chars) - a + 1);
}

std::vector<Phone> to_phones(const std::vector<std::string>& toks) {
    std::vector<Phone> v;
    for (const auto& t : toks) v.push_back(strip_stress(t));
    return v;
}

std::optional<std::string> lookup_locked(const std::string& w) {
    auto u = g_user.find(w);
    if (u != g_user.end()) return u->second;
    const auto& L = cmu();
    auto c = L.find(w);
    if (c != L.end()) return c->second;
    return std::nullopt;
}

}  // namespace

std::vector<std::string> number_words(long long n) {
    if (n < 0) {
        auto r = number_words(-n);
        r.insert(r.begin(), "minus");
        return r;
    }
    if (n < 20) return {ONES[size_t(n)]};
    std::vector<std::string> r;
    auto app = [&r](const std::vector<std::string>& v) { r.insert(r.end(), v.begin(), v.end()); };
    if (n < 100) {
        r.push_back(TENS[size_t(n / 10)]);
        if (n % 10) r.push_back(ONES[size_t(n % 10)]);
        return r;
    }
    if (n < 1000) {
        r = {ONES[size_t(n / 100)], "hundred"};
        if (n % 100) app(number_words(n % 100));
        return r;
    }
    if (n < 1000000) {
        r = number_words(n / 1000);
        r.push_back("thousand");
        if (n % 1000) app(number_words(n % 1000));
        return r;
    }
    for (char ch : std::to_string(n)) app(number_words(ch - '0'));
    return r;
}

std::vector<std::string> letters_to_phones(const std::string& word) {
    std::string w;
    for (char c : lower(word))
        if (c >= 'a' && c <= 'z') w += c;
    if (w.empty()) return {};
    if (w.rfind("kn", 0) == 0 || w.rfind("gn", 0) == 0 || w.rfind("wr", 0) == 0) w = w.substr(1);
    {   // doubled consonants
        std::string d;
        for (char c : w)
            if (d.empty() || c != d.back() || isv(c)) d += c;
        w = d;
    }
    const bool silent_e = w.size() > 2 && w.back() == 'e' && !isv(w[w.size() - 2]);
    std::vector<std::string> out;
    size_t i = 0;
    while (i < w.size()) {
        if (silent_e && i == w.size() - 1) break;
        bool hit = false;
        for (const auto& [g, ph] : MULTI)
            if (w.compare(i, g.size(), g) == 0) {
                for (auto& t : split_ws(ph)) out.push_back(t);
                i += g.size();
                hit = true;
                break;
            }
        if (hit) continue;
        const char c = w[i];
        const char nxt = i + 1 < w.size() ? w[i + 1] : '\0';
        if (c == 'a' || c == 'e' || c == 'i' || c == 'o' || c == 'u') {
            const bool magic = i + 2 < w.size() && !isv(nxt) && w[i + 2] == 'e' && i + 2 == w.size() - 1;
            out.push_back(magic || (i == w.size() - 1 && c != 'a') ? LONG_V.at(c) : SHORT_V.at(c));
        } else if (c == 'y') {
            out.push_back(i == 0 ? "Y" : (i == w.size() - 1 && w.size() <= 3) ? "AY1" : i == w.size() - 1 ? "IY0" : "IH1");
        } else if (c == 'c') {
            out.push_back(nxt && (nxt == 'e' || nxt == 'i' || nxt == 'y') ? "S" : "K");
        } else if (c == 'g') {
            out.push_back(nxt && (nxt == 'e' || nxt == 'i' || nxt == 'y') ? "JH" : "G");
        } else if (c == 's') {
            const char prev = i ? w[i - 1] : '\0';
            out.push_back(prev && nxt && isv(prev) && isv(nxt) ? "Z" : "S");
        } else if (SINGLE.count(c)) {
            for (auto& t : split_ws(SINGLE.at(c))) out.push_back(t);
        }
        ++i;
    }
    bool seen = false;   // first vowel gets primary stress, later ones reduced
    std::vector<std::string> fixed;
    for (const auto& t : out) {
        const auto [s, st] = strip_stress(t);
        (void)st;
        if (is_vowel(s)) {
            fixed.push_back(s + (seen ? "0" : "1"));
            seen = true;
        } else {
            fixed.push_back(s);
        }
    }
    if (fixed.empty()) fixed.push_back("AH0");
    return fixed;
}

std::vector<Phone> word_phones(const std::string& word) {
    const std::string w = strip_chars(lower(trim(word)), "'");
    if (w.empty()) return {};
    std::lock_guard<std::mutex> lk(g_lex_mu);
    refresh_user_lex_locked();
    auto hit = g_word_cache.find(w);
    if (hit != g_word_cache.end()) return hit->second;
    std::optional<std::string> src = lookup_locked(w);
    auto ends = [&w](const char* s) {
        const size_t n = std::strlen(s);
        return w.size() >= n && w.compare(w.size() - n, n, s) == 0;
    };
    if (!src && ends("in'")) src = lookup_locked(w.substr(0, w.size() - 1) + "g");
    if (!src && ends("'s")) {
        auto base = lookup_locked(w.substr(0, w.size() - 2));
        if (base) {
            const auto toks = split_ws(*base);
            static const std::set<std::string> sib = {"S", "Z", "SH", "CH", "JH", "ZH"};
            src = *base + (sib.count(toks.back()) ? " IH0 Z" : " Z");
        }
    }
    auto r = to_phones(src ? split_ws(*src) : letters_to_phones(w));
    if (g_word_cache.size() > 4096) g_word_cache.clear();
    g_word_cache.emplace(w, r);
    return r;
}

std::vector<std::string> tokenize(const std::string& text) {
    static const std::regex WORD_RE(R"([A-Za-z][A-Za-z']*(?:-[A-Za-z][A-Za-z']*)*|\d+(?:\.\d+)?|[.,!?;:\n]|~|-|_)");
    const std::string t = text.substr(0, 200000);
    std::vector<std::string> out;
    for (auto it = std::sregex_iterator(t.begin(), t.end(), WORD_RE); it != std::sregex_iterator(); ++it) {
        const std::string m = it->str();
        if (std::isdigit(static_cast<unsigned char>(m[0]))) {
            const double v = std::atof(m.c_str());
            if (!std::isfinite(v) || std::fabs(v) > 9e15) continue;
            for (auto& x : number_words((long long)v)) out.push_back(x);
        } else {
            out.push_back(std::isalpha(static_cast<unsigned char>(m[0])) ? lower(m) : m);
        }
    }
    return out;
}

bool known(const std::string& word) {
    const std::string w = lower(trim(word));
    std::lock_guard<std::mutex> lk(g_lex_mu);
    refresh_user_lex_locked();
    return g_user.count(w) || cmu().count(w);
}

std::vector<Phone> hyphen_phones(const std::string& word) {
    if (word.find('-') == std::string::npos) return word_phones(word);
    std::string joined;
    for (char c : word)
        if (c != '-') joined += c;
    if (known(joined)) return word_phones(joined);
    std::vector<Phone> r;
    std::stringstream ss(word);
    std::string part;
    while (std::getline(ss, part, '-'))
        if (!part.empty())
            for (auto& p : word_phones(part)) r.push_back(p);
    return r;
}

std::vector<Syl> word_syllables(const std::string& word) { return syllabify(hyphen_phones(word)); }

std::vector<LyricTok> text_syllables(const std::string& text) {
    std::vector<LyricTok> out;
    for (const auto& tok : tokenize(text)) {
        if (tok == "~" || tok == "-") {
            out.push_back({LyricTok::HOLD, {}});
        } else if (tok == "_") {
            out.push_back({LyricTok::REST, {}});
        } else if (PUNCT.count(tok)) {
            if (!out.empty() && out.back().kind == LyricTok::SYL) out.back().syl.punct = tok;
        } else {
            auto syl = word_syllables(tok);
            for (size_t i = 0; i < syl.size(); ++i) {
                Syl s = syl[i];
                if (s.nuc.empty()) {   // consonant-only token ("hmm", "shh"): hum on a nasal / hiss
                    Syl h;
                    if (!s.onset.empty()) {
                        h.onset.assign(s.onset.begin(), s.onset.end() - 1);
                        h.coda = {s.onset.back()};
                    }
                    h.nuc = "AH";
                    h.stress = 1;
                    s = h;
                }
                s.word = tok;
                s.i = int(i);
                s.n = int(syl.size());
                out.push_back({LyricTok::SYL, s});
            }
        }
    }
    return out;
}

std::vector<PhraseItem> phrase_words(const std::string& text) {
    std::vector<PhraseItem> out;
    for (const auto& tok : tokenize(text)) {
        if (PUNCT.count(tok)) {
            out.push_back({tok, true, {}});
        } else if (tok == "~" || tok == "-" || tok == "_") {
            continue;
        } else {
            std::string w;
            for (char c : tok)
                if (c != '-') w += c;
            out.push_back({w, false, hyphen_phones(tok)});
        }
    }
    return out;
}

std::string to_arpabet(const std::string& text) {
    std::string out;
    for (const auto& it : phrase_words(text)) {
        if (it.punct || it.phones.empty()) continue;
        std::string w;
        for (const auto& [s, st] : it.phones) w += (w.empty() ? "" : " ") + s + (st >= 0 ? std::to_string(st) : "");
        out += (out.empty() ? "" : " | ") + w;
    }
    return out;
}

std::string lexicon_path() { return (fs::path(presets_dir()) / "voxlyra" / "lexicon.json").string(); }

std::string add_word(const std::string& word, const std::string& phones) {
    static const std::regex WRE("^[a-z][a-z']{0,30}$");
    const std::string w = lower(trim(word));
    if (!std::regex_match(w, WRE)) throw PluginError("word: letters and apostrophes only");
    if (!valid_phones(phones)) throw PluginError("phones: ARPAbet symbols like 'HH AH0 L OW1'");
    const fs::path p = lexicon_path();
    std::error_code ec;
    fs::create_directories(p.parent_path(), ec);
    if (ec) throw PluginError("cannot make " + p.parent_path().string());
    JsonValue::Object data;
    if (fs::is_regular_file(p, ec) && fs::file_size(p, ec) < 512000) {
        try {
            std::ifstream f(p, std::ios::binary);
            std::stringstream ss;
            ss << f.rdbuf();
            const JsonValue d = JsonValue::parse(ss.str());
            if (d.is_object()) data = d.as_object();
        } catch (const std::exception&) {
            data.clear();
        }
    }
    std::string ph;
    for (const auto& t : split_ws(phones)) ph += (ph.empty() ? "" : " ") + upper(t);
    data[w] = JsonValue(ph);
    const fs::path tmp = p.string() + ".tmp";
    {
        std::ofstream f(tmp, std::ios::binary | std::ios::trunc);
        if (!f) throw PluginError("cannot write " + p.string());
        f << JsonValue(data).dump(1);
    }
    fs::rename(tmp, p, ec);
    if (ec) throw PluginError("cannot write " + p.string());
    std::lock_guard<std::mutex> lk(g_lex_mu);
    g_user_loaded = false;   // re-read on next lookup
    return p.string();
}

}  // namespace pmg::dsp::voice
