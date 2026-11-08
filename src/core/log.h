#pragma once

namespace u9r::log {

// Opens u9remaster.log next to the game exe. Safe to call more than once.
void init();
void shutdown();
void write(const char* fmt, ...);

} // namespace u9r::log

#define U9R_LOG(...) ::u9r::log::write(__VA_ARGS__)
