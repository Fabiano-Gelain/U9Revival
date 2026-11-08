#include <windows.h>

#include "core/config.h"
#include "core/log.h"
#include "glide2x/proxy.h"

BOOL APIENTRY DllMain(HMODULE module, DWORD reason, LPVOID) {
  switch (reason) {
    case DLL_PROCESS_ATTACH:
      DisableThreadLibraryCalls(module);
      u9r::glide::set_module(module);
      u9r::log::init();
      U9R_LOG("U9Remaster glide2x loaded (trace=%d)", u9r::config().trace_glide);
      break;
    case DLL_PROCESS_DETACH:
      u9r::log::shutdown();
      break;
  }
  return TRUE;
}
