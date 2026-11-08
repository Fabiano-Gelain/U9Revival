#include "core/crash_log.h"

#include <windows.h>

#include <atomic>
#include <cstdio>

#include "core/log.h"

namespace u9r::crash_log {
namespace {

std::atomic<int> g_logged{0};

bool readable(const void* p, size_t n) {
  MEMORY_BASIC_INFORMATION mbi;
  if (!VirtualQuery(p, &mbi, sizeof(mbi)) || mbi.State != MEM_COMMIT) return false;
  if (mbi.Protect & (PAGE_NOACCESS | PAGE_GUARD)) return false;
  return reinterpret_cast<uintptr_t>(p) + n <= reinterpret_cast<uintptr_t>(mbi.BaseAddress) + mbi.RegionSize;
}

LONG CALLBACK handler(EXCEPTION_POINTERS* ep) {
  const EXCEPTION_RECORD* er = ep->ExceptionRecord;
  if (er->ExceptionCode != EXCEPTION_ACCESS_VIOLATION || g_logged.fetch_add(1) >= 4) return EXCEPTION_CONTINUE_SEARCH;
  const CONTEXT* c = ep->ContextRecord;
  U9R_LOG("access violation at %08lx (%s %08lx) thread %lu: eax=%08lx ebx=%08lx ecx=%08lx edx=%08lx esi=%08lx "
          "edi=%08lx ebp=%08lx esp=%08lx",
          c->Eip, er->ExceptionInformation[0] ? "write" : "read", static_cast<unsigned long>(er->ExceptionInformation[1]),
          GetCurrentThreadId(), c->Eax, c->Ebx, c->Ecx, c->Edx, c->Esi, c->Edi, c->Ebp, c->Esp);
  char line[512];
  int len = std::snprintf(line, sizeof(line), "  stack [esp]=");
  const auto* sp = reinterpret_cast<const DWORD*>(c->Esp);
  if (readable(sp, 4)) len += std::snprintf(line + len, sizeof(line) - len, "%08lx", sp[0]);
  len += std::snprintf(line + len, sizeof(line) - len, " ebp chain:");
  auto* fp = reinterpret_cast<const DWORD*>(c->Ebp);
  for (int i = 0; i < 16 && readable(fp, 8) && len < int(sizeof(line)) - 12; ++i) {
    len += std::snprintf(line + len, sizeof(line) - len, " %08lx", fp[1]);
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
