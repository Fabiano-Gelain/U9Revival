#pragma once

#include <cstdint>

// [Debug] TraceFrames: one CSV row per presented frame (<game>\u9r_frames.csv) with the engine's
// frame phases, swap/pacing time, the game's own dt, main-thread blocking and file IO, to locate
// stutter. Counters are cheap and always on; hooks and file output only when enabled.
namespace u9r::frame_trace {

void install();  // From DllMain; no-op unless TraceFrames=1.
void shutdown();
bool enabled();

void swap_begin();
void swap_end();
void add_pace(int64_t qpc_ticks);

// Around each camera mesh draw (0x5624e0), see mesh_path.cpp. Only call when enabled().
void mesh_begin(int geometry_tris);
void mesh_end();
void count_fast_tri();
void count_light_deferred();  // lighting_budget.cpp
void count_sound_pump_skipped();  // sound_pump.cpp
void count_wake(bool deferred);    // draw_distance.cpp: far asleep object woken or deferred.
void count_activation_deferred();  // activation_budget.cpp
int swap_count();              // Collision endpoint swaps (0x564340) so far this frame.
void add_bubble(int swaps, bool no_contacts);  // collision_fast.cpp, per 0x564540 call.
// collision_fast.cpp, per 0x564540 walk done by CollisionShortcut: steps, steps of walks that started
// at the list head, steps that could have no effect, time.
void add_walk(int steps, int head_steps, int pure_steps, int64_t qpc);

void count_tri();
void count_poly();
void count_tex_download(uint32_t bytes);
void add_tex_time(int64_t flush_qpc, int64_t create_qpc);  // Our grTexDownloadMipMap cost.

}  // namespace u9r::frame_trace
