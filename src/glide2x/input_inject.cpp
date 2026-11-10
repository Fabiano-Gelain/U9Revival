#include "glide2x/input_inject.h"

#include <windows.h>

#include <cstdint>
#include <cstring>

#include "core/hook.h"
#include "core/iat.h"
#include "core/log.h"

namespace u9r::input_inject {
namespace {

// u9.exe loads DirectInput at run time (GetProcAddress "DirectInputCreateA", RE_NOTES M0) and reads
// the keyboard through IDirectInputDevice. SendInput scan codes did not move the Avatar (benchmark
// 2026-11-09), so keys are added where the game reads them: GetDeviceState (vtable 9, 256-byte
// keyboard state) and GetDeviceData (vtable 10, buffered events; DIDEVICEOBJECTDATA = ofs, data,
// timestamp, sequence[, appdata]).
const GUID kSysKeyboard = {0x6F1D2B61, 0xD5A0, 0x11CF, {0xBF, 0xC7, 0x44, 0x45, 0x53, 0x54, 0x00, 0x00}};

using CreateFn = HRESULT(WINAPI*)(HINSTANCE, DWORD, void**, void*);
using CreateDeviceFn = HRESULT(__stdcall*)(void*, REFGUID, void**, void*);
using StateFn = HRESULT(__stdcall*)(void*, DWORD, void*);
using DataFn = HRESULT(__stdcall*)(void*, DWORD, void*, DWORD*, DWORD);
using GetProcFn = FARPROC(WINAPI*)(HMODULE, LPCSTR);

GetProcFn g_next_getproc;
CreateFn g_real_create;
CreateDeviceFn g_real_create_device;
StateFn g_real_state;
DataFn g_real_data;
void* g_keyboard = nullptr;

uint8_t g_want[256] = {};  // Keys to hold (0x80).
uint8_t g_sent[256] = {};  // Last state reported through buffered events.
DWORD g_seq = 0x40000000;
bool g_logged_state = false, g_logged_data = false;

void patch_vtable(void** vtbl, int index, void* hook, void** original) {
  if (vtbl[index] == hook) return;
  *original = vtbl[index];
  DWORD old;
  VirtualProtect(&vtbl[index], sizeof(void*), PAGE_EXECUTE_READWRITE, &old);
  vtbl[index] = hook;
  VirtualProtect(&vtbl[index], sizeof(void*), old, &old);
}

HRESULT __stdcall get_state(void* dev, DWORD cb, void* data) {
  const HRESULT hr = g_real_state(dev, cb, data);
  if (dev == g_keyboard && cb >= 256 && data && SUCCEEDED(hr)) {
    if (!g_logged_state) g_logged_state = true, U9R_LOG("input inject: game polls keyboard state");
    auto* keys = static_cast<uint8_t*>(data);
    for (int i = 0; i < 256; ++i) keys[i] |= g_want[i];
  }
  return hr;
}

HRESULT __stdcall get_data(void* dev, DWORD cb, void* rgdod, DWORD* inout, DWORD flags) {
  const DWORD room = inout ? *inout : 0;
  const HRESULT hr = g_real_data(dev, cb, rgdod, inout, flags);
  if (dev != g_keyboard || !inout || FAILED(hr) || (flags & 1 /* DIGDD_PEEK */)) return hr;
  if (!g_logged_data) g_logged_data = true, U9R_LOG("input inject: game reads buffered keyboard events");
  for (int k = 0; k < 256; ++k) {
    if (g_want[k] == g_sent[k]) continue;
    if (!rgdod || *inout >= room) break;  // No room: the rest goes out on the next call.
    auto* e = reinterpret_cast<DWORD*>(static_cast<uint8_t*>(rgdod) + *inout * cb);
    std::memset(e, 0, cb);
    e[0] = DWORD(k);
    e[1] = g_want[k];
    e[2] = GetTickCount();
    e[3] = g_seq++;
    g_sent[k] = g_want[k];
    ++*inout;
  }
  return hr;
}

HRESULT __stdcall create_device(void* di, REFGUID guid, void** out, void* outer) {
  const HRESULT hr = g_real_create_device(di, guid, out, outer);
  if (SUCCEEDED(hr) && out && *out && IsEqualGUID(guid, kSysKeyboard)) {
    g_keyboard = *out;
    void** vtbl = *static_cast<void***>(*out);
    patch_vtable(vtbl, 9, reinterpret_cast<void*>(&get_state), reinterpret_cast<void**>(&g_real_state));
    patch_vtable(vtbl, 10, reinterpret_cast<void*>(&get_data), reinterpret_cast<void**>(&g_real_data));
    U9R_LOG("input inject: keyboard device %p hooked", g_keyboard);
  }
  return hr;
}

HRESULT WINAPI create(HINSTANCE inst, DWORD version, void** out, void* outer) {
  const HRESULT hr = g_real_create(inst, version, out, outer);
  if (SUCCEEDED(hr) && out && *out) {
    void** vtbl = *static_cast<void***>(*out);
    patch_vtable(vtbl, 3, reinterpret_cast<void*>(&create_device), reinterpret_cast<void**>(&g_real_create_device));
  }
  return hr;
}

FARPROC WINAPI get_proc(HMODULE module, LPCSTR name) {
  FARPROC p = g_next_getproc(module, name);
  if (p && HIWORD(reinterpret_cast<uintptr_t>(name)) && std::strcmp(name, "DirectInputCreateA") == 0) {
    g_real_create = reinterpret_cast<CreateFn>(p);
    return reinterpret_cast<FARPROC>(&create);
  }
  return p;
}

}  // namespace

void install() {
  g_next_getproc = reinterpret_cast<GetProcFn>(
      patch_iat(GetModuleHandleW(nullptr), "kernel32.dll", "GetProcAddress", reinterpret_cast<void*>(&get_proc)));
  if (!g_next_getproc) U9R_LOG("input inject: u9.exe does not import GetProcAddress");
}

void hold(uint8_t dik, bool down) { g_want[dik] = down ? 0x80 : 0; }

}  // namespace u9r::input_inject
