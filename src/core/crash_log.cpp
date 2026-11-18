#include "core/crash_log.h"

#include <windows.h>

#include <algorithm>
#include <atomic>
#include <cstdio>
#include <cstring>

#include "core/config.h"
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

// dbghelp's MiniDumpWriteDump, declared here so the DLL is loaded only when a crash happens.
using MiniDumpWriteDumpFn = BOOL(WINAPI*)(HANDLE, DWORD, HANDLE, int, const void*, const void*, const void*);
constexpr int kDumpNormal = 0x0, kDumpWithDataSegs = 0x1, kDumpWithFullMemory = 0x2, kDumpWithHandleData = 0x4,
              kDumpWithUnloadedModules = 0x20, kDumpWithIndirectlyReferencedMemory = 0x40,
              kDumpWithThreadInfo = 0x1000;

struct ExceptionParam {  // MINIDUMP_EXCEPTION_INFORMATION
  DWORD thread_id;
  EXCEPTION_POINTERS* pointers;
  BOOL client_pointers;
};

LPTOP_LEVEL_EXCEPTION_FILTER g_previous = nullptr;
std::atomic<bool> g_dumped{false};
bool g_key_down = false;

struct DumpJob {
  EXCEPTION_POINTERS* ep;  // null for an on-demand dump
  DWORD tid;
  bool full;
  wchar_t path[MAX_PATH];
};

void dump_path(wchar_t* out, const wchar_t* tag) {
  GetModuleFileNameW(nullptr, out, MAX_PATH);
  SYSTEMTIME t;
  GetLocalTime(&t);
  wchar_t name[80];
  swprintf_s(name, L"u9remaster_%s%04u%02u%02u_%02u%02u%02u.dmp", tag, t.wYear, t.wMonth, t.wDay, t.wHour, t.wMinute,
             t.wSecond);
  if (wchar_t* slash = wcsrchr(out, L'\\')) wcscpy_s(slash + 1, MAX_PATH - (slash + 1 - out), name);
}

// Runs on its own thread: the faulting thread may have overflowed its stack, and dbghelp walks
// the requesting thread more reliably when it is suspended in the wait in run_dump.
DWORD WINAPI write_dump(void* arg) {
  const DumpJob& job = *static_cast<const DumpJob*>(arg);
  wchar_t sys[MAX_PATH];
  GetSystemDirectoryW(sys, MAX_PATH);
  wcscat_s(sys, L"\\dbghelp.dll");
  HMODULE dbghelp = LoadLibraryW(sys);
  auto fn = dbghelp ? reinterpret_cast<MiniDumpWriteDumpFn>(GetProcAddress(dbghelp, "MiniDumpWriteDump")) : nullptr;
  if (!fn) return 1;
  HANDLE f = CreateFileW(job.path, GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
  if (f == INVALID_HANDLE_VALUE) return 2;
  // Small keeps u9.exe's globals (actor tables, engine state) and the memory pointed to from the
  // stacks: ~60 MB in game, but not the heap (actor objects). Full is the whole address space.
  const int type = job.full
                       ? kDumpWithFullMemory | kDumpWithHandleData | kDumpWithThreadInfo | kDumpWithUnloadedModules
                       : kDumpWithDataSegs | kDumpWithHandleData | kDumpWithThreadInfo | kDumpWithUnloadedModules |
                             kDumpWithIndirectlyReferencedMemory;
  ExceptionParam ex{job.tid, job.ep, FALSE};
  const BOOL ok = fn(GetCurrentProcess(), GetCurrentProcessId(), f, type, job.ep ? &ex : nullptr, nullptr, nullptr);
  CloseHandle(f);
  return ok ? 0 : 3;
}

void run_dump(EXCEPTION_POINTERS* ep, bool full, const wchar_t* tag) {
  static DumpJob job;  // static: a stack-overflow crash leaves little stack
  job.ep = ep;
  job.tid = GetCurrentThreadId();
  job.full = full;
  dump_path(job.path, tag);
  const DWORD t0 = GetTickCount();
  DWORD rc = 4;
  if (HANDLE t = CreateThread(nullptr, 0, write_dump, &job, 0, nullptr)) {
    WaitForSingleObject(t, 120000);
    GetExitCodeThread(t, &rc);
    CloseHandle(t);
  }
  char path[MAX_PATH];
  WideCharToMultiByte(CP_UTF8, 0, job.path, -1, path, MAX_PATH, nullptr, nullptr);
  if (rc == 0) U9R_LOG("minidump written in %lu ms: %s", GetTickCount() - t0, path);
  else U9R_LOG("minidump failed (%lu): %s", static_cast<unsigned long>(rc), path);
}

LONG WINAPI unhandled(EXCEPTION_POINTERS* ep) {
  if (config().crash_dump > 0 && !g_dumped.exchange(true)) {
    char at[160];
    where(DWORD(uintptr_t(ep->ExceptionRecord->ExceptionAddress)), at, sizeof(at));
    U9R_LOG("unhandled exception %08lx at %s thread %lu: writing minidump",
            static_cast<unsigned long>(ep->ExceptionRecord->ExceptionCode), at, GetCurrentThreadId());
    run_dump(ep, config().crash_dump >= 2, L"");
  }
  return g_previous ? g_previous(ep) : EXCEPTION_CONTINUE_SEARCH;
}

}  // namespace

// u9.exe's CRT installs its filter 0x71d030 (C++ exceptions, then chains) from its initializer
// 0x71d090 before this DLL loads, and restores the previous one at exit (0x71d0b0); ours goes on top
// and chains to it, so the CRT's behavior is unchanged.
void install() {
  AddVectoredExceptionHandler(0, handler);
  g_previous = SetUnhandledExceptionFilter(unhandled);
}

void check_filter() {
  LPTOP_LEVEL_EXCEPTION_FILTER cur = SetUnhandledExceptionFilter(unhandled);
  if (cur == unhandled) return;
  char at[160];
  where(DWORD(uintptr_t(cur)), at, sizeof(at));
  U9R_LOG("crash_log: unhandled-exception filter had been replaced by %s; restored ours on top", cur ? at : "null");
  g_previous = cur;
}

void write_dump(const wchar_t* tag) { run_dump(nullptr, false, tag); }

void dump_poll() {
  const int vk = config().dump_key;
  if (!vk) return;
  const bool down = (GetAsyncKeyState(vk) & 0x8000) != 0;
  if (down && !g_key_down) {
    DWORD pid = 0;
    GetWindowThreadProcessId(GetForegroundWindow(), &pid);
    if (pid == GetCurrentProcessId()) {
      U9R_LOG("dump key: writing full-memory snapshot");
      run_dump(nullptr, true, L"snap_");
      MessageBeep(MB_OK);
    }
  }
  g_key_down = down;
}

}  // namespace u9r::crash_log
