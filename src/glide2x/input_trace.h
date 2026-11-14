#pragma once

namespace u9r::glide {

// Diagnostic ([Debug] TraceInput=1): logs what u9.exe's mouse code sees (GetCursorPos,
// SetCursorPos, mouse messages from PeekMessageA) per frame, in both renderer modes. Installed on
// the first buffer swap, after any other IAT hooks (ours or nGlide's), and chains to them.
void input_trace_on_swap();

// Adds a line to the trace (no-op until it is installed).
void input_trace_note(const char* fmt, ...);

}  // namespace u9r::glide
