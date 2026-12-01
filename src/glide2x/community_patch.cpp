#include "glide2x/community_patch.h"

#include <windows.h>
#include <bcrypt.h>

#include <cstdio>
#include <cstring>
#include <mutex>
#include <string>
#include <unordered_map>

#include "core/config.h"
#include "core/iat.h"
#include "core/log.h"

namespace u9r::community_patch {
namespace {

// md5 of the 1.19F originals (= the Steam/GOG install, U9Patch-1.19H.zip "originals") and of 1.19h.
// The game builds every data path as <base>\<dir>\<name> (0x5dfec0) and opens it, also when copying
// runtime\nonfixed.* into savegame\ for a new game, through its only file API import, CreateFileA
// (no CopyFile/OpenFile imports); runtime\ is never written.
struct PatchedFile {
  const char* suffix;  // Matched case-insensitively against the end of the full path.
  const char* md5_119f;
  const char* md5_119h;
};
constexpr PatchedFile kFiles[] = {
    {"\\static\\activity.flx", "5040ce9dd682cadeeb46402e36b37523", "2e02b8f9363ca4985fe4252c0f104be1"},
    {"\\static\\highway.dat", "67ca336b9e8240bd3c39ed95ff4fcdb3", "c9fbb8310e265288fde86e3707e83356"},
    {"\\static\\triggers.flx", "a8866208088635e894bcdd09fc46b590", "e119b30da0697ccaa90beb2778706ee5"},
    {"\\runtime\\nonfixed.9", "0e2d2f3380e57abab8473f6683a51aa1", "73ef3b9ce7f9ca3b323dfcda15e08d7a"},
    {"\\runtime\\nonfixed.22", "3c052cea8bc53c5fb286656020a35844", "933aa99de398d72cb6bae02910eced16"},
};

decltype(&CreateFileA) next_create;
std::string g_data_dir;  // <our DLL's folder>\u9revival\patch-1.19h
std::mutex g_mutex;
std::unordered_map<std::string, bool> g_redirect;  // Lowercase full path -> redirect (decided once).

std::string lower(std::string s) {
  for (char& c : s) c = char(CharLowerA(reinterpret_cast<LPSTR>(uintptr_t(uint8_t(c)))));
  return s;
}

bool ends_with(const std::string& s, const char* suffix) {
  const size_t n = std::strlen(suffix);
  return s.size() >= n && s.compare(s.size() - n, n, suffix) == 0;
}

// Read through next_create so the check itself is not redirected. Empty on failure.
std::string md5_of(const std::string& path) {
  HANDLE h = next_create(path.c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr, OPEN_EXISTING,
                         FILE_ATTRIBUTE_NORMAL, nullptr);
  if (h == INVALID_HANDLE_VALUE) return {};
  std::string hex;
  BCRYPT_ALG_HANDLE alg = nullptr;
  BCRYPT_HASH_HANDLE hash = nullptr;
  if (BCryptOpenAlgorithmProvider(&alg, BCRYPT_MD5_ALGORITHM, nullptr, 0) == 0 &&
      BCryptCreateHash(alg, &hash, nullptr, 0, nullptr, 0, 0) == 0) {
    static thread_local unsigned char buf[1 << 16];
    DWORD got = 0;
    bool ok = true;
    while ((ok = ReadFile(h, buf, sizeof(buf), &got, nullptr) != 0) && got) BCryptHashData(hash, buf, got, 0);
    unsigned char digest[16];
    if (ok && BCryptFinishHash(hash, digest, sizeof(digest), 0) == 0) {
      char out[33];
      for (int i = 0; i < 16; ++i) std::snprintf(out + 2 * i, 3, "%02x", digest[i]);
      hex = out;
    }
  }
  if (hash) BCryptDestroyHash(hash);
  if (alg) BCryptCloseAlgorithmProvider(alg, 0);
  CloseHandle(h);
  return hex;
}

const PatchedFile* match(const std::string& full_lower) {
  for (const PatchedFile& f : kFiles)
    if (ends_with(full_lower, f.suffix)) return &f;
  return nullptr;
}

bool decide(const std::string& full, const PatchedFile& f) {
  const std::string installed = md5_of(full);
  if (installed != f.md5_119f) {
    log::write("community patch: %s left as installed (md5 %s is not the 1.19F original)", full.c_str(),
               installed.empty() ? "unreadable" : installed.c_str());
    return false;
  }
  const std::string ours = g_data_dir + f.suffix;
  if (md5_of(ours) != f.md5_119h) {
    log::write("community patch: %s missing or not the 1.19h file, %s not patched", ours.c_str(), full.c_str());
    return false;
  }
  log::write("community patch: %s -> 1.19h", f.suffix + 1);
  return true;
}

HANDLE WINAPI hk_create(LPCSTR name, DWORD access, DWORD share, LPSECURITY_ATTRIBUTES sa, DWORD disposition,
                        DWORD flags, HANDLE tmpl) {
  // Only plain reads of an existing file; the game never writes these, but a write must reach the real one.
  if (name && disposition == OPEN_EXISTING && !(access & (GENERIC_WRITE | GENERIC_ALL | FILE_WRITE_DATA))) {
    char full[MAX_PATH];
    const DWORD n = GetFullPathNameA(name, MAX_PATH, full, nullptr);
    if (n && n < MAX_PATH) {
      const std::string key = lower(full);
      if (const PatchedFile* f = match(key)) {
        bool redirect;
        {
          std::lock_guard lock(g_mutex);
          auto it = g_redirect.find(key);
          redirect = it != g_redirect.end() ? it->second : (g_redirect[key] = decide(full, *f));
        }
        if (redirect)
          return next_create((g_data_dir + f->suffix).c_str(), access, share, sa, disposition, flags, tmpl);
      }
    }
  }
  return next_create(name, access, share, sa, disposition, flags, tmpl);
}

}  // namespace

void install() {
  if (!config().community_patch) return;
  HMODULE self = nullptr;
  char dir[MAX_PATH];
  if (!GetModuleHandleExA(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                          reinterpret_cast<LPCSTR>(&install), &self) ||
      !GetModuleFileNameA(self, dir, MAX_PATH))
    return;
  if (char* slash = std::strrchr(dir, '\\')) *slash = 0;
  g_data_dir = std::string(dir) + "\\u9revival\\patch-1.19h";
  next_create = reinterpret_cast<decltype(&CreateFileA)>(
      patch_iat(GetModuleHandleW(nullptr), "kernel32.dll", "CreateFileA", reinterpret_cast<void*>(&hk_create)));
  if (!next_create) {
    log::write("community patch: u9.exe does not import CreateFileA, off");
    return;
  }
  log::write("community patch: on (data %s)", g_data_dir.c_str());
}

}  // namespace u9r::community_patch
