#pragma once
// Running an outside tool (ffmpeg, whisper.cpp, fluidsynth) safely: an argument vector handed straight to
// posix_spawn (never a shell), stdin from /dev/null, a wall-clock timeout that kills the child, and a cap on how
// much output is kept.
#include <cstddef>
#include <string>
#include <vector>

namespace pmg::dsp::proc {

struct Result {
    int code = -1;               // exit status; -1 when it could not start, was killed or timed out
    bool timed_out = false;
    std::string out, err;        // captured stdout / stderr (cut at max_out bytes each)
};
Result run(const std::vector<std::string>& argv, double timeout_s = 300.0, size_t max_out = size_t(1) << 30);
std::string which(const std::string& name);   // a PATH lookup ("" when not found); names with '/' are not searched
bool is_exec(const std::string& path);

}  // namespace pmg::dsp::proc
