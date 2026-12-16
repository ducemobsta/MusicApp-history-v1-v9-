#pragma once
// Where the user's own sounds live, and which files a plugin may read (port of pmg_dsp/paths.py).
//   samples_dir()      the sample library SoulChop / SoulRack play from  <home>/samples        ($PMG_DSP_SAMPLES)
//   soundfont_dirs()   where SFPlayer / KitSmith look for .sf2            <home>/soundfonts, <home>/sounds ($PMG_DSP_SF2)
//   input_roots()      folders a file may be imported FROM               ($PMG_DSP_INPUTS adds more)
// <home> is $PMG_STUDIO_HOME or ~/PMGStudio. Nothing here is run as code: folders of audio, read through checked
// names or checked paths.
#include <cstdint>
#include <optional>
#include <string>
#include <vector>

namespace pmg::dsp::paths {

extern const std::vector<std::string> AUDIO_EXT;
constexpr uint64_t MAX_AUDIO_BYTES = uint64_t(400) * 1024 * 1024;

std::string home();
// nullopt leaves a setting as it is; an empty list / "" puts the default back
void configure(const std::optional<std::vector<std::string>>& soundfont_dirs,
               const std::optional<std::string>& samples);
std::string samples_dir();
std::vector<std::string> soundfont_dirs();          // existing dirs, resolved, unique
std::vector<std::string> downloads_dirs();
std::vector<std::string> music_dirs();
std::vector<std::string> input_roots();
// A file someone named, to read: a real file of one of exts, inside input_roots(), not huge. Throws PluginError.
std::string safe_input(const std::string& path, const std::vector<std::string>& exts = AUDIO_EXT,
                       uint64_t max_bytes = MAX_AUDIO_BYTES);
std::string slug(const std::string& name, size_t maxlen = 24);
struct AudioFile { std::string file, name; double mb = 0.0; int64_t t = 0; };
// audio in the Download / Music folders (or dirs when given), newest first
std::vector<AudioFile> find_audio(const std::optional<std::vector<std::string>>& dirs = std::nullopt,
                                  size_t limit = 200);
std::string expand_user(const std::string& p);      // "~/x" -> "$HOME/x"

}  // namespace pmg::dsp::paths
