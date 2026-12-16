#pragma once
// The instrument palette (port of studio/palette.py): which SoundFont presets play each part of a piece.
//
// Every genre group has a weighted pool of instrument kinds per part (a GM program + a preset-name filter, a
// comfortable range and an articulation); genres the user tuned have pools of their own, and the bass rule says
// which kinds may play each genre's bass. A piece draws its kind per part, then one of the SoundBank's variants of
// that kind, both seeded exactly like the Python original.
//
// With a SoundBank that has presets, picks go through the sound selector's index (pmg/studio/selector.h) exactly
// as in the original; without one, through the calibrated GM-program variants.
#include <functional>
#include <map>
#include <memory>
#include <optional>
#include <set>
#include <string>
#include <utility>
#include <vector>

#include "pmg/pyrandom.h"

namespace pmg::studio::selector { class Index; }

namespace pmg::studio::palette {

using Weighted = std::vector<std::pair<std::string, double>>;
using RolePools = std::vector<std::pair<std::string, Weighted>>;

struct KindDef {
    std::string name;
    int program;
    std::string include;   // case-insensitive regex over the preset name; empty: any
    int lo, hi;            // comfortable range
    std::string art;       // keys pluck mallet bowed wind brass voice organ synth
};

const std::vector<KindDef>& kinds();
const KindDef* find_kind(const std::string& kind);
extern const char* const BLEND_ROLES[3];   // comp, pad, counter
extern const double EXPLORE;
extern const double VARIANT_EXPLORE;

std::string group_of(const std::string& genre);
Weighted bass_kinds(const std::string& genre);
Weighted pool(const std::string& genre, const std::string& role);
std::vector<std::string> kinds_for_name(const std::string& name);
bool fits(const std::string& genre, const std::string& role, const std::string& name);
std::vector<std::string> role_kinds(const std::string& role);
bool blocked(const std::string& preset_name);   // a game-console / chip / toy preset
// the first KINDS entry whose GM program and name filter match a preset in a variant bank (nullopt: none)
std::optional<std::string> gm_kind_of(int bank, int program, const std::string& name);

struct Preset { int bank; int program; std::string name; };

// a Colombo-style manifest's entry for one "bank:program"
struct BankFit {
    bool is_sfx = false;
    std::vector<std::pair<std::string, double>> genre_fit;   // manifest genre name -> fit 0..1
};

// what a part already plays: (kind, "bank:program")
using Band = std::vector<std::pair<std::string, std::string>>;

// What a loaded SoundBank tells the palette (all optional).
struct SoundInfo {
    std::vector<Preset> presets;
    std::map<std::string, double> melodic_loudness;          // "bank:program" -> dB; empty: no level filter
    std::map<std::pair<int, int>, std::string> catalog;      // (bank, program) -> kind from a bank catalog
    std::set<std::pair<int, int>> preferred;                 // the studio layer's own keyboards
    std::function<double(const std::string&)> usage;         // usage ledger weight per "bank:program"; null: none
    std::map<std::string, BankFit> manifest;                 // "bank:program" -> genre fit / sound-effect flag
};

struct Pick {
    std::string kind;
    int bank = 0, program = 0;
    std::string name;
    int lo = 48, hi = 84;
    std::string art = "keys";
    Pick() = default;
    Pick(std::string kind, int bank, int program, std::string name);
};

class Palette {
public:
    explicit Palette(const SoundInfo* sound = nullptr, bool require_level = true);

    std::vector<std::pair<int, int>> candidates() const;
    double freshness(const std::string& kind) const;
    bool playable(const std::string& kind) const;
    std::optional<std::string> explore(const std::string& role, PyRandom& rng,
                                       const std::set<std::string>& avoid = {}) const;
    Pick variant(const std::string& kind, PyRandom& rng) const;
    std::optional<Pick> pick(const std::string& genre, const std::string& role, long long seed,
                             const std::string& prefer = "", const std::set<std::string>& avoid = {},
                             const std::string& mood = "", const std::map<std::string, double>& boost = {},
                             const Band& band = {});
    std::optional<Pick> pick_slot(const std::string& genre, const Weighted& kinds, long long seed,
                                  const std::string& salt, const std::string& mood = "",
                                  const std::set<std::string>& avoid = {}, const Band& band = {});

    const std::vector<Preset>& variants_of(const std::string& kind) const;
    const selector::Index* index() const { return index_.get(); }

private:
    std::map<std::string, std::vector<Preset>> variants_;
    std::set<std::pair<int, int>> preferred_;
    std::function<double(const std::string&)> usage_;
    std::shared_ptr<const selector::Index> index_;
    std::string group_ = "pop", mood_;
    Band taken_;
};

}  // namespace pmg::studio::palette
