#pragma once

// [Debug] TracePops: per-object visibility, LOD and model transitions of Camera::DrawObjects
// (0x55fb40) with the engine test that caused each one, to <game>\u9r_pops.csv (M7 pop-in study).
namespace u9r::pop_trace {

void install();  // From DllMain; hooks 0x55fb40 itself only when frame_trace does not.
bool enabled();
void after_objects(void* camera);  // Called after the original 0x55fb40 returns.
void note_request();
// Renderer: texture download; counts nearly all-magenta images with the game bitmap being bound.
void note_download(const void* data, unsigned bytes, int format);  // frame_trace: main-thread appearance request (0x4e4570); caller histogram.
void shutdown();

}  // namespace u9r::pop_trace
