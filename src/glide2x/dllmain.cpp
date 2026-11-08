#include <windows.h>

#include "core/config.h"
#include "core/log.h"
#include "glide2x/camera_patch.h"
#include "glide2x/frame_trace.h"
#include "glide2x/game_timing.h"
#include "glide2x/proxy.h"

BOOL APIENTRY DllMain(HMODULE module, DWORD reason, LPVOID) {
  switch (reason) {
    case DLL_PROCESS_ATTACH:
      DisableThreadLibraryCalls(module);
      u9r::glide::set_module(module);
      u9r::log::init();
      U9R_LOG("U9Remaster glide2x loaded (trace=%d)", u9r::config().trace_glide);
      u9r::camera::install();
      u9r::game_timing::install();
      u9r::frame_trace::install();
      break;
    case DLL_PROCESS_DETACH:
      u9r::frame_trace::shutdown();
      u9r::log::shutdown();
      break;
  }
  return TRUE;
}
