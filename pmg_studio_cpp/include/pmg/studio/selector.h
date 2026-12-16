#pragma once
// The sound selector (port of studio/sound/selection/selector.py): every melodic preset of a SoundBank with its
// kind, colour tags, genre fit and level, ranked for the part that needs a sound -- genre group and mood tag
// leans, the usage ledger (least played first), what the band already plays (never the same preset twice), and a
// seeded weighted draw from the best dozen.
#include <functional>
#include <map>
#include <set>
#include <optional>
#include <string>
#include <utility>
#include <vector>

#include "pmg/studio/palette.h"

namespace pmg::studio::selector {

// the kind a preset name says it is (nullopt: a drum piece, or nothing recognised)
std::optional<std::string> kind_of_name(const std::string& name);
// colour tags of a name, in the selector's TAG_WORDS order
std::vector<std::string> tags_of(const std::string& name);

struct Entry {
    int bank = 0, program = 0;
    std::string name, kind, art;
    std::vector<std::string> tags;
    std::vector<std::pair<std::string, double>> fit;   // studio group -> fit
    std::optional<double> level;
    std::string key() const { return std::to_string(bank) + ":" + std::to_string(program); }
    bool has_tag(const std::string& t) const;
};

using Ledger = std::function<double(const std::string&)>;
using Ranked = std::vector<std::pair<double, const Entry*>>;

class Index {
public:
    explicit Index(const palette::SoundInfo& sound);

    size_t size() const { return entries_.size(); }
    const std::vector<Entry>& entries() const { return entries_; }
    std::vector<const Entry*> by_kind(const std::string& kind) const;
    std::vector<std::pair<std::string, size_t>> kinds() const;

    double score(const Entry& e, const std::string& group, const std::string& mood, const palette::Band& band,
                 const Ledger& ledger, const std::set<std::pair<int, int>>& preferred) const;
    Ranked rank(const palette::Weighted& kinds, const std::string& group, const std::string& mood,
                const palette::Band& band, const Ledger& ledger, const std::set<std::pair<int, int>>& preferred,
                size_t k = 12) const;
    const Entry* choose(const palette::Weighted& kinds, const std::string& group, long long seed,
                        const std::string& salt, const std::string& mood, const palette::Band& band,
                        const Ledger& ledger, const std::set<std::pair<int, int>>& preferred, size_t k = 12) const;
    std::optional<double> estimated_level(const std::string& kind) const;

private:
    std::vector<Entry> entries_;
    std::map<std::string, std::vector<size_t>> by_kind_;
};

}  // namespace pmg::studio::selector
