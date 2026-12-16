#pragma once
// Every plugin, in the original registry order (pmg_dsp/plugins/__init__.py ALL). Each factory lives in the
// plugin's own source file; src/plugins/all.cpp lists them.
#include "pmg/plugins/plugin.h"

#include <memory>
#include <vector>

namespace pmg::dsp {
std::vector<std::unique_ptr<Plugin>> make_all();
}  // namespace pmg::dsp
