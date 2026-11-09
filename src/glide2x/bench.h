#pragma once

// [Debug] Benchmark: a fixed, unattended camera route for A/B measurements. After the world has
// loaded it idles, makes 8 instant 45-degree camera cuts (like dialog camera cuts), turns slowly
// through 360 degrees, then flushes the TraceFrames output and terminates u9.exe without saving.
namespace u9r::bench {

bool active();
int phase();                     // 0 while loading or when off; written to u9r_frames.csv "marker".
void on_frame(int meshes_drawn);  // Main thread, end of every frame (frame_trace::swap_end).

}  // namespace u9r::bench
