#include "core/crash_log.h"

#include <windows.h>

#include <algorithm>
#include <atomic>
#include <cstdio>
#include <cstring>

#include "core/log.h"

namespace u9r::crash_log {
namespace {

// Each distinct faulting address is logged once (up to kMaxSites), so a repeating harmless fault
// cannot hide a later fatal one: the first version stopped after 4 faults, and a session whose 4
// were all one address in a worker thread recorded nothing of the crash that followed (2026-11-14).
constexpr int kMaxSites = 32;
std::atomic<DWORD> g_sites[kMaxSites];
std::atomic<int> g_nsites{0};
std::atomic<int> g_repeats{0};

bool readable(const void* p, size_t n) {
  MEMORY_BASIC_INFORMATION mbi;
  if (!VirtualQuery(p, &mbi, sizeof(mbi)) || mbi.State != MEM_COMMIT) return false;
  if (mbi.Protect & (PAGE_NOACCESS | PAGE_GUARD)) return false;
  return reinterpret_cast<uintptr_t>(p) + n <= reinterpret_cast<uintptr_t>(mbi.BaseAddress) + mbi.RegionSize;
}

// "module+offset" for an address (module bases move between runs, except u9.exe's).
void where(DWORD addr, char* out, size_t n) {
  HMODULE m = nullptr;
  char path[MAX_PATH];
  if (GetModuleHandleExA(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                         reinterpret_cast<LPCSTR>(uintptr_t(addr)), &m) &&
      GetModuleFileNameA(m, path, MAX_PATH)) {
    const char* base = std::strrchr(path, '\\');
    std::snprintf(out, n, "%s+%lx", base ? base + 1 : path, static_cast<unsigned long>(addr - DWORD(uintptr_t(m))));
  } else {
    std::snprintf(out, n, "%08lx", static_cast<unsigned long>(addr));
  }
}

bool first_time(DWORD eip) {
  const int n = std::min(g_nsites.load(), kMaxSites);
  for (int i = 0; i < n; ++i)
    if (g_sites[i].load() == eip) return false;
  const int slot = g_nsites.fetch_add(1);
  if (slot >= kMaxSites) return false;
  g_sites[slot] = eip;
  return true;
}

LONG CALLBACK handler(EXCEPTION_POINTERS* ep) {
  const EXCEPTION_RECORD* er = ep->ExceptionRecord;
  if (er->ExceptionCode != EXCEPTION_ACCESS_VIOLATION) return EXCEPTION_CONTINUE_SEARCH;
  const CONTEXT* c = ep->ContextRecord;
  if (!first_time(c->Eip)) {
    g_repeats.fetch_add(1);
    return EXCEPTION_CONTINUE_SEARCH;
  }
  char at[160];
  where(c->Eip, at, sizeof(at));
  U9R_LOG("access violation at %s (%08lx, %s %08lx) thread %lu, %d repeats of earlier sites so far: eax=%08lx ebx=%08lx "
          "ecx=%08lx edx=%08lx esi=%08lx edi=%08lx ebp=%08lx esp=%08lx",
          at, c->Eip, er->ExceptionInformation[0] ? "write" : "read", static_cast<unsigned long>(er->ExceptionInformation[1]),
          GetCurrentThreadId(), g_repeats.load(), c->Eax, c->Ebx, c->Ecx, c->Edx, c->Esi, c->Edi, c->Ebp, c->Esp);
  char line[1024];
  int len = std::snprintf(line, sizeof(line), "  stack [esp]=");
  const auto* sp = reinterpret_cast<const DWORD*>(c->Esp);
  if (readable(sp, 4)) len += std::snprintf(line + len, sizeof(line) - len, "%08lx", sp[0]);
  len += std::snprintf(line + len, sizeof(line) - len, " ebp chain:");
  auto* fp = reinterpret_cast<const DWORD*>(c->Ebp);
  for (int i = 0; i < 12 && readable(fp, 8) && len < int(sizeof(line)) - 80; ++i) {
    char w[160];
    where(fp[1], w, sizeof(w));
    len += std::snprintf(line + len, sizeof(line) - len, " %s", w);
    const auto* next = reinterpret_cast<const DWORD*>(fp[0]);
    if (next <= fp) break;
    fp = next;
  }
  U9R_LOG("%s", line);
  // Frame pointers can be clobbered at the fault (ebp is a scratch register in leaf code): also list
  // stack values that point into u9.exe code, i.e. return-address candidates.
  len = std::snprintf(line, sizeof(line), "  stack code refs:");
  for (int i = 0; i < 96 && readable(sp + i, 4) && len < int(sizeof(line)) - 16; ++i) {
    if (sp[i] >= 0x401000 && sp[i] < 0x740000) len += std::snprintf(line + len, sizeof(line) - len, " +%x:%08lx", i * 4, sp[i]);
  }
  U9R_LOG("%s", line);
  return EXCEPTION_CONTINUE_SEARCH;
}

}  // namespace

void install() { AddVectoredExceptionHandler(0, handler); }

}  // namespace u9r::crash_log
