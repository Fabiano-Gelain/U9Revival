#pragma once

namespace u9r::draw_distance {

// Writes [World] DrawDistance into u9.exe's clip distance options right after u9.exe loads Options.ini.
void install();

// Crash guard summary (hits per guard, top actors, callers): every 60 s when a count changed, and
// always when final (window close).
void log_guards(bool final);

}  // namespace u9r::draw_distance
