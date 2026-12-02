#pragma once

// Owns the per-object portal test hook (0x53c7c0). [World] InteriorFollowsAvatar: the space (room) the
// Avatar stands in is always drawn while the camera is near him, even when the engine has the camera in
// no space or another one. Entering the church, the following camera sat in the doorway, past the door's
// portal plane but outside the church's volume (camera space -1 for ~9.5 s, RE_NOTES §15), so the Avatar,
// pillars and pews (space 125) were culled.
namespace u9r::interior_view {

void install();  // From DllMain.

}  // namespace u9r::interior_view
