#pragma once

namespace u9r::strafe {

// [Input] DiagonalMovement: forward/backward and sidestep keys held together move the Avatar
// diagonally (stock u9.exe takes the first movement key and ignores the rest). Called from DllMain.
void install();

// The game window lost the foreground: key releases may never arrive, forget the held keys.
void focus_lost();

// Once per frame: forgets held keys and the diagonal facing while a conversation freezes the Avatar.
void frame();

// TraceInput: one line per frame with the Avatar's movement state (axes, facing, direction, queue).
void trace_frame();

// [Debug] TraceConversation: logs the input/freeze state and the bridge troll's conversation
// (state, waited actors and their activity) whenever it changes. Called once per frame.
void trace_conversation();

}  // namespace u9r::strafe
