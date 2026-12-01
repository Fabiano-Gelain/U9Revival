#pragma once

// u9revival_boot.dll: loaded at process start through an import the launcher adds to u9_laa.exe
// (src/launcher/main.cpp make_laa_copy). Logs to u9revival_boot.log: glide2x.dll recreates
// u9revival.log when it loads, which is after everything this DLL has to report at startup.
namespace u9r::boot {

void log(const char* fmt, ...);

namespace community_patch {
void install(const char* game_dir, bool trace);  // From DllMain: patches u9.exe's CreateFileA import only.
}

}  // namespace u9r::boot
