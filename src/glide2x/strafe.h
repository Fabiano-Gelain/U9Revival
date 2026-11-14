#pragma once

namespace u9r::strafe {

// [Input] DiagonalMovement: forward/backward and sidestep keys held together move the Avatar
// diagonally (stock u9.exe takes the first movement key and ignores the rest). Called from DllMain.
void install();

// The game window lost the foreground: key releases may never arrive, forget the held keys.
void focus_lost();

// TraceInput: one line per frame with the Avatar's movement state (axes, facing, direction, queue).
void trace_frame();

}  // namespace u9r::strafe
