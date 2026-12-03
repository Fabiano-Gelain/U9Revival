#pragma once

#include <cstdint>
#include <string>

// [Debug] TraceSpaces: interior objects near the camera culled by the portal test (church entry: the
// Avatar, pillars and pews not drawn for ~2 s while the camera passes the door, RE_NOTES §15). Logs
// camera space changes and, per culling episode, the camera position, the object's space state and
// that space's portals (other side, range, open, visible this frame, signed camera distance to the
// portal plane).
namespace u9r::space_trace {

bool enabled();
void note(void* spaces, const uint8_t* obj, int drawn);  // gpu_water.cpp, after each 0x53c7c0 call.
void frame();  // Once per presented frame.
// "camera at x,y,z space N region R" for the screenshot log line (always, not only with TraceSpaces), so a
// reported spot can be found again; region = [[0x850228]+0xcc]+0x20, the area the spaces are matched against.
std::string location();

}  // namespace u9r::space_trace
