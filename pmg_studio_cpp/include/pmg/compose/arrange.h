#pragma once
// Arrangement passes that run on a finished composition:
//   energy_map  (studio/music/compose/energy_map.py)  what drops out of each section, by genre family
//   lyric_form  (studio/music/compose/lyric_form.py)  the song's form from the user's own lyric headings
//   channels    (studio/music/compose/channels.py)    the room before a one-shot: MIDI channels at the end
#include <optional>
#include <string>
#include <utility>
#include <vector>

#include "pmg/json.h"

namespace pmg::compose {

namespace energy_map {
// Applies the family's map to score (in place): score["tracks"] = [{name, notes: [[tick, dur, pitch, vel]...]}],
// score["sections"] = [{name, start (bar), bars, lead?, solo?, instrumental?}]. Returns {section: [what went]}
// (an empty object when the family has no map). Families: urban, pop, electronic, rock, world.
JsonValue apply(JsonValue& score, const std::string& family);
}  // namespace energy_map

namespace lyric_form {
struct Block {
    std::string kind;   // intro / verse / pre_chorus / chorus / bridge / outro
    int lines = 0;      // sung lines
};
// The words' blocks in order (lines before the first heading are a verse); empty when there are no headings.
std::vector<Block> blocks(const std::string& text);
// (sections [{name, bars, energy, melody}], a note for the report), or (null, "") when the words carry no form.
std::pair<JsonValue, std::string> form(const std::string& text, const JsonValue& sheet,
                                       std::optional<double> seconds = std::nullopt);
bool sings_outro(const std::string& text);
}  // namespace lyric_form

namespace channels {
// One part of a composition as the channel pass sees it (the composer's parts, in their order).
struct Part {
    std::string name;
    std::optional<int> channel;
    size_t notes = 0;
};
// Gives each off-the-record room part (ambience, rain) a channel taken from a part that came out empty, else from
// the one-shot effect with the fewest notes (impact, riser, revcym). Updates parts and, when given, the dropped
// list. -> [(part, the part that gave its channel)].
std::vector<std::pair<std::string, std::string>> reclaim(std::vector<Part>& parts,
                                                         std::vector<std::string>* dropped = nullptr);
}  // namespace channels

}  // namespace pmg::compose
