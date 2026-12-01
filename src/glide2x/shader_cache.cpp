#include "glide2x/shader_cache.h"

#include <windows.h>
#include <d3dcompiler.h>

#include <atomic>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <string>

#include "core/log.h"

namespace u9r::shader_cache {
namespace {

// Bump when the cache file layout or the meaning of the key changes.
constexpr uint64_t kVersion = 1;

struct Hash {
  uint64_t h = 1469598103934665603ull ^ kVersion;
  void add(const void* p, size_t n) {
    const auto* b = static_cast<const uint8_t*>(p);
    for (size_t i = 0; i < n; ++i) h = (h ^ b[i]) * 1099511628211ull;
  }
  void add(const char* s) {
    if (!s) s = "";
    add(s, std::strlen(s) + 1);  // The terminator separates consecutive strings.
  }
  void add(UINT v) { add(&v, sizeof(v)); }
};

std::string dir() {
  static const std::string d = [] {
    char path[MAX_PATH];
    GetModuleFileNameA(nullptr, path, MAX_PATH);
    if (char* slash = std::strrchr(path, '\\')) slash[1] = 0;
    std::string base = std::string(path) + "u9revival";
    CreateDirectoryA(base.c_str(), nullptr);
    base += "\\shader_cache";
    CreateDirectoryA(base.c_str(), nullptr);
    return base + "\\";
  }();
  return d;
}

std::atomic<uint32_t> g_hits{0}, g_misses{0};

bool read_blob(const std::string& file, ID3DBlob** code) {
  HANDLE f = CreateFileA(file.c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr, OPEN_EXISTING, 0, nullptr);
  if (f == INVALID_HANDLE_VALUE) return false;
  LARGE_INTEGER size{};
  bool ok = GetFileSizeEx(f, &size) && size.QuadPart > 0 && size.QuadPart < (64 << 20) &&
            SUCCEEDED(D3DCreateBlob(SIZE_T(size.QuadPart), code));
  DWORD got = 0;
  if (ok) ok = ReadFile(f, (*code)->GetBufferPointer(), DWORD(size.QuadPart), &got, nullptr) && got == size.QuadPart;
  CloseHandle(f);
  if (!ok && *code) {
    (*code)->Release();
    *code = nullptr;
  }
  return ok;
}

void write_blob(const std::string& file, ID3DBlob* code) {
  // Write to a temporary name and rename, so a crash never leaves a truncated blob under the real key.
  const std::string tmp = file + ".tmp" + std::to_string(GetCurrentThreadId());
  HANDLE f = CreateFileA(tmp.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS, 0, nullptr);
  if (f == INVALID_HANDLE_VALUE) return;
  DWORD put = 0;
  const bool ok = WriteFile(f, code->GetBufferPointer(), DWORD(code->GetBufferSize()), &put, nullptr) &&
                  put == code->GetBufferSize();
  CloseHandle(f);
  if (!ok || !MoveFileExA(tmp.c_str(), file.c_str(), MOVEFILE_REPLACE_EXISTING)) DeleteFileA(tmp.c_str());
}

}  // namespace

HRESULT compile(const void* src, SIZE_T len, const char* name, const D3D_SHADER_MACRO* defines, ID3DInclude* include,
                const char* entry, const char* target, UINT flags1, UINT flags2, ID3DBlob** code, ID3DBlob** errors) {
  if (include || !code)
    return D3DCompile(src, len, name, defines, include, entry, target, flags1, flags2, code, errors);
  Hash h;
  h.add(src, len);
  h.add(name);
  for (const D3D_SHADER_MACRO* d = defines; d && d->Name; ++d) {
    h.add(d->Name);
    h.add(d->Definition);
  }
  h.add(entry);
  h.add(target);
  h.add(flags1);
  h.add(flags2);
  char key[32];
  std::snprintf(key, sizeof(key), "%016llx.cso", static_cast<unsigned long long>(h.h));
  const std::string file = dir() + key;
  if (errors) *errors = nullptr;
  if (read_blob(file, code)) {
    const uint32_t hits = ++g_hits;
    if (hits == 1 || hits % 25 == 0) U9R_LOG("shader cache: %u read from %s, %u compiled", hits, dir().c_str(), g_misses.load());
    return S_OK;
  }
  const HRESULT hr = D3DCompile(src, len, name, defines, include, entry, target, flags1, flags2, code, errors);
  if (SUCCEEDED(hr) && *code) {
    write_blob(file, *code);
    const uint32_t misses = ++g_misses;
    if (misses == 1 || misses % 10 == 0) U9R_LOG("shader cache: %u compiled and stored, %u read from the cache", misses, g_hits.load());
  }
  return hr;
}

}  // namespace u9r::shader_cache
