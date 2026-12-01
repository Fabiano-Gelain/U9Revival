#pragma once

// Community patch 1.19h (Forgotten World, 2012): it only replaces 5 data files of 1.19F. Instead of
// changing them on disk, u9.exe's CreateFileA import is redirected to our copies when the file the
// game asks for is the exact 1.19F original (md5), so a hand-installed 1.19h or other data mods stay
// in effect.
namespace u9r::community_patch {

void install();  // From DllMain, before any other CreateFileA import hook (they chain to ours).

}  // namespace u9r::community_patch
