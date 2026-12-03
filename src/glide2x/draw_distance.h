#pragma once

namespace u9r::draw_distance {

// Writes [World] DrawDistance into u9.exe's clip distance options right after u9.exe loads Options.ini.
void install();

// Crash guard summary (hits per guard, top actors, callers): every 60 s when a count changed, and
// always when final (window close).
void log_guards(bool final);

// Once per frame: logs changes of the active camera's far/middle (+0x16c / +0x170).
void frame_poll();

// Camera::Load (0x5630b0) restores far/middle from the save; called after it to set them again from
// the options with camera init's dungeon rule (camera_patch.cpp owns the hook).
void after_camera_load(void* cam);

}  // namespace u9r::draw_distance
