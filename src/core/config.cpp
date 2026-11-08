#include "core/config.h"

#include <windows.h>

namespace u9r {
namespace {

Config load() {
  wchar_t path[MAX_PATH];
  GetModuleFileNameW(nullptr, path, MAX_PATH);
  if (wchar_t* slash = wcsrchr(path, L'\\')) wcscpy_s(slash + 1, MAX_PATH - (slash + 1 - path), L"u9remaster.ini");

  Config c;
  c.trace_glide = GetPrivateProfileIntW(L"Debug", L"TraceGlide", c.trace_glide, path) != 0;
  c.trace_interval_s = GetPrivateProfileIntW(L"Debug", L"TraceIntervalSeconds", 5, path);
  if (c.trace_interval_s < 1) c.trace_interval_s = 1;

  wchar_t buf[MAX_PATH];
  GetPrivateProfileStringW(L"Glide", L"RealDll", c.real_glide.c_str(), buf, MAX_PATH, path);
  c.real_glide = buf;
  return c;
}

} // namespace

const Config& config() {
  static const Config c = load();
  return c;
}

} // namespace u9r
