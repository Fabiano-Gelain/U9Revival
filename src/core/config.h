#pragma once

#include <string>

namespace u9r {

struct Config {
  bool trace_glide = false;
  double trace_interval_s = 5.0;
  std::wstring real_glide = L"glide2x_nglide.dll";
};

// Loads u9remaster.ini from the game directory; missing keys keep defaults.
const Config& config();

} // namespace u9r
