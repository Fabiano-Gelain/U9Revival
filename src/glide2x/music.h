#pragma once

// Music engine hooks (RE_NOTES "Music"):
// - [Game] AreaMusicHoldMs / AreaMusicResumeSeconds: area music keeps playing for a while after the
//   last trigger region is left, and resumes where it is (instead of restarting) when a region of the
//   same track is entered again.
// - [Debug] TraceMusic: logs every music request (PlayMusic 0x5393f0, StopMusic 0x539990, new stream =
//   track started from the beginning 0x539d50) with its source and the trigger script behind it, every
//   change of the music node list [0xad1324]+0x9c, and the combat music state ([0x98f324] +0x1014
//   level, +0x101c linger) with the enemies that keep it on.
namespace u9r::music {

void install();  // From DllMain.

}  // namespace u9r::music
