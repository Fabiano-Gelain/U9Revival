#include "core/hotkey.h"

#include <windows.h>

namespace u9r {

bool hotkey_held(int code) {
  const int vk = code & 0xff;
  if (!vk) return false;
  auto held = [](int k) { return (GetAsyncKeyState(k) & 0x8000) != 0; };
  if (!held(vk)) return false;
  if (held(VK_SHIFT) != ((code & 0x100) != 0) || held(VK_MENU) != ((code & 0x200) != 0) ||
      held(VK_CONTROL) != ((code & 0x400) != 0))
    return false;
  DWORD pid = 0;
  GetWindowThreadProcessId(GetForegroundWindow(), &pid);
  return pid == GetCurrentProcessId();
}

}  // namespace u9r
