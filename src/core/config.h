#pragma once

namespace u9r {

struct Config {
  bool trace_glide = false;
};

// Loads u9remaster.ini from the game directory; missing keys keep defaults.
const Config& config();

} // namespace u9r
