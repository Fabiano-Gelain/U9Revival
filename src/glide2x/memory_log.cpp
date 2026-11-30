#include "glide2x/memory_log.h"

#include <windows.h>
#include <psapi.h>

#include <algorithm>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <cwchar>
#include <map>
#include <string>
#include <vector>

#include "core/config.h"
#include "core/hook.h"
#include "core/log.h"
#include "glide2x/d3d_account.h"
#include "glide2x/renderer.h"

namespace u9r::memory_log {
namespace {

constexpr double kMB = 1.0 / (1024.0 * 1024.0);

struct AddressSpace {
  uint64_t committed = 0, reserved = 0, largest_free = 0;
};

// u9.exe is not large-address-aware: its user space ends at 2 GB. Free space only counts in blocks
// a big allocation could use, so the largest free block is the fragmentation measure.
AddressSpace walk() {
  AddressSpace a;
  SYSTEM_INFO si;
  GetSystemInfo(&si);
  auto* p = static_cast<uint8_t*>(si.lpMinimumApplicationAddress);
  auto* end = static_cast<uint8_t*>(si.lpMaximumApplicationAddress);
  MEMORY_BASIC_INFORMATION mbi;
  while (p < end && VirtualQuery(p, &mbi, sizeof(mbi)) == sizeof(mbi)) {
    if (mbi.State == MEM_COMMIT) a.committed += mbi.RegionSize;
    else if (mbi.State == MEM_RESERVE) a.reserved += mbi.RegionSize;
    else if (mbi.State == MEM_FREE) a.largest_free = std::max<uint64_t>(a.largest_free, mbi.RegionSize);
    p = static_cast<uint8_t*>(mbi.BaseAddress) + mbi.RegionSize;
  }
  return a;
}

// MemoryMap: who owns the address space. Every reservation goes through NtAllocateVirtualMemory
// (VirtualAlloc, heap segments, the D3D driver), so the hook records base, size and return
// addresses in a fixed table: no allocation and no loader lock inside the hook (it runs inside heap
// code). The report resolves the frames to modules afterwards.
constexpr int kFrames = 12;
constexpr uint32_t kSlots = 1u << 15;
struct AllocRecord {
  uintptr_t base;
  uint32_t size;
  void* frames[kFrames];
};
AllocRecord g_records[kSlots];
volatile LONG g_table_lock = 0;
uint32_t g_recorded = 0, g_dropped = 0;

using NtAllocFn = LONG(NTAPI*)(HANDLE, PVOID*, ULONG_PTR, PSIZE_T, ULONG, ULONG);
NtAllocFn g_nt_alloc = nullptr;

void record(uintptr_t base, uint32_t size) {
  void* frames[kFrames] = {};
  const USHORT n = RtlCaptureStackBackTrace(2, kFrames, frames, nullptr);
  while (InterlockedCompareExchange(&g_table_lock, 1, 0) != 0) YieldProcessor();
  uint32_t i = uint32_t(base >> 16) & (kSlots - 1);
  for (uint32_t probe = 0; probe < 64; ++probe, i = (i + 1) & (kSlots - 1)) {
    if (g_records[i].base == 0 || g_records[i].base == base) {
      if (g_records[i].base == 0) ++g_recorded;
      g_records[i].base = base;
      g_records[i].size = size;
      for (int k = 0; k < kFrames; ++k) g_records[i].frames[k] = k < n ? frames[k] : nullptr;
      InterlockedExchange(&g_table_lock, 0);
      return;
    }
  }
  ++g_dropped;
  InterlockedExchange(&g_table_lock, 0);
}

const AllocRecord* find(uintptr_t base) {
  uint32_t i = uint32_t(base >> 16) & (kSlots - 1);
  for (uint32_t probe = 0; probe < 64; ++probe, i = (i + 1) & (kSlots - 1)) {
    if (g_records[i].base == base) return &g_records[i];
    if (g_records[i].base == 0) return nullptr;
  }
  return nullptr;
}

LONG NTAPI hk_nt_alloc(HANDLE process, PVOID* base, ULONG_PTR zero_bits, PSIZE_T size, ULONG type, ULONG protect) {
  const LONG status = g_nt_alloc(process, base, zero_bits, size, type, protect);
  if (status >= 0 && process == GetCurrentProcess() && (type & MEM_RESERVE) && base && *base && size)
    record(reinterpret_cast<uintptr_t>(*base), uint32_t(*size));
  return status;
}

// Windows 11 heap segments and VirtualAlloc2 reserve through the Ex variant: without it most
// growth showed as "before the hook" (castle 2026-11-17: 436 MB, 242 reservations recorded).
using NtAllocExFn = LONG(NTAPI*)(HANDLE, PVOID*, PSIZE_T, ULONG, ULONG, void*, ULONG);
NtAllocExFn g_nt_alloc_ex = nullptr;

LONG NTAPI hk_nt_alloc_ex(HANDLE process, PVOID* base, PSIZE_T size, ULONG type, ULONG protect, void* params,
                          ULONG count) {
  const LONG status = g_nt_alloc_ex(process, base, size, type, protect, params, count);
  if (status >= 0 && process == GetCurrentProcess() && (type & MEM_RESERVE) && base && *base && size)
    record(reinterpret_cast<uintptr_t>(*base), uint32_t(*size));
  return status;
}

struct Module {
  uintptr_t base, end;
  std::string name;
};

std::vector<Module> modules() {
  std::vector<Module> out;
  HMODULE mods[512];
  DWORD bytes = 0;
  if (!EnumProcessModules(GetCurrentProcess(), mods, sizeof(mods), &bytes)) return out;
  for (DWORD i = 0; i < bytes / sizeof(HMODULE) && i < 512; ++i) {
    MODULEINFO mi{};
    char path[MAX_PATH] = {};
    GetModuleInformation(GetCurrentProcess(), mods[i], &mi, sizeof(mi));
    GetModuleFileNameA(mods[i], path, MAX_PATH);
    const char* slash = std::strrchr(path, '\\');
    out.push_back({uintptr_t(mi.lpBaseOfDll), uintptr_t(mi.lpBaseOfDll) + mi.SizeOfImage, slash ? slash + 1 : path});
  }
  return out;
}

const Module* module_of(const std::vector<Module>& mods, const void* p) {
  for (const Module& m : mods)
    if (uintptr_t(p) >= m.base && uintptr_t(p) < m.end) return &m;
  return nullptr;
}

bool system_module(const std::string& n) {
  return _stricmp(n.c_str(), "ntdll.dll") == 0 || _stricmp(n.c_str(), "KERNELBASE.dll") == 0 ||
         _stricmp(n.c_str(), "KERNEL32.DLL") == 0;
}

// Owner of a private reservation: the first frame outside ntdll/kernel32/kernelbase, tagged with
// "via glide2x" when our DLL is further up the stack (driver work for our D3D resources).
std::string owner(const std::vector<Module>& mods, const AllocRecord* r) {
  if (!r) return "unattributed (before the hook)";
  std::string who;
  bool via_us = false;
  for (int k = 0; k < kFrames && r->frames[k]; ++k) {
    const Module* m = module_of(mods, r->frames[k]);
    if (!m) continue;
    if (who.empty()) {
      if (!system_module(m->name)) who = m->name;
    } else if (_stricmp(m->name.c_str(), "glide2x.dll") == 0 && _stricmp(who.c_str(), "glide2x.dll") != 0) {
      via_us = true;
    }
  }
  if (who.empty()) who = "system only";
  return via_us ? who + " via glide2x" : who;
}

struct Cost {
  uint64_t committed = 0, reserved = 0;
};

void log_group(const char* kind, const std::map<std::string, Cost>& g) {
  std::vector<std::pair<std::string, Cost>> v(g.begin(), g.end());
  std::sort(v.begin(), v.end(), [](const auto& a, const auto& b) {
    return a.second.committed + a.second.reserved > b.second.committed + b.second.reserved;
  });
  uint64_t c = 0, r = 0;
  for (const auto& e : v) c += e.second.committed, r += e.second.reserved;
  U9R_LOG("memory map %s: %.1f MB committed, %.1f MB reserved", kind, c * kMB, r * kMB);
  for (size_t i = 0; i < v.size() && i < 14; ++i)
    U9R_LOG("  %7.1f + %6.1f MB  %s", v[i].second.committed * kMB, v[i].second.reserved * kMB, v[i].first.c_str());
}

void log_map() {
  const std::vector<Module> mods = modules();
  std::map<std::string, Cost> image, mapped, priv;
  SYSTEM_INFO si;
  GetSystemInfo(&si);
  auto* p = static_cast<uint8_t*>(si.lpMinimumApplicationAddress);
  auto* end = static_cast<uint8_t*>(si.lpMaximumApplicationAddress);
  MEMORY_BASIC_INFORMATION mbi;
  while (p < end && VirtualQuery(p, &mbi, sizeof(mbi)) == sizeof(mbi)) {
    p = static_cast<uint8_t*>(mbi.BaseAddress) + mbi.RegionSize;
    if (mbi.State == MEM_FREE) continue;
    std::string key;
    std::map<std::string, Cost>* group = &priv;
    if (mbi.Type == MEM_IMAGE) {
      const Module* m = module_of(mods, mbi.AllocationBase);
      key = m ? m->name : "image ?";
      group = &image;
    } else if (mbi.Type == MEM_MAPPED) {
      wchar_t path[MAX_PATH] = {};
      char name[MAX_PATH] = "mapped (no file)";
      if (GetMappedFileNameW(GetCurrentProcess(), mbi.AllocationBase, path, MAX_PATH)) {
        const wchar_t* slash = std::wcsrchr(path, L'\\');
        WideCharToMultiByte(CP_UTF8, 0, slash ? slash + 1 : path, -1, name, MAX_PATH, nullptr, nullptr);
      }
      key = name;
      group = &mapped;
    } else {
      key = owner(mods, find(uintptr_t(mbi.AllocationBase)));
    }
    Cost& c = (*group)[key];
    (mbi.State == MEM_COMMIT ? c.committed : c.reserved) += mbi.RegionSize;
  }
  log_group("image", image);
  log_group("mapped", mapped);
  log_group("private", priv);
  U9R_LOG("memory map: %u reservations recorded, %u dropped (table full)", g_recorded, g_dropped);
}

DWORD g_next = 0;
uint64_t g_peak_used = 0, g_min_free = UINT64_MAX;

void log_now(const char* when) {
  const AddressSpace a = walk();
  const uint64_t used = a.committed + a.reserved;
  g_peak_used = std::max(g_peak_used, used);
  g_min_free = std::min(g_min_free, a.largest_free);
  PROCESS_MEMORY_COUNTERS_EX pm{};
  pm.cb = sizeof(pm);
  GetProcessMemoryInfo(GetCurrentProcess(), reinterpret_cast<PROCESS_MEMORY_COUNTERS*>(&pm), sizeof(pm));
  uint64_t local = 0, budget = 0, nonlocal = 0;
  const bool vid = glide::renderer().video_memory(local, budget, nonlocal);
  U9R_LOG("memory%s: address space used %.0f MB (committed %.0f, reserved %.0f), peak %.0f; largest free block %.0f MB "
          "(lowest %.0f); private %.0f MB (peak %.0f), working set %.0f MB; video local %.0f / budget %.0f MB, "
          "non-local %.0f MB%s",
          when, used * kMB, a.committed * kMB, a.reserved * kMB, g_peak_used * kMB, a.largest_free * kMB,
          g_min_free * kMB, pm.PrivateUsage * kMB, pm.PeakPagefileUsage * kMB, pm.WorkingSetSize * kMB, local * kMB,
          budget * kMB, nonlocal * kMB, vid ? "" : " (no device)");
  if (config().memory_map) {
    log_map();
    d3d_account::log();
  }
}

}  // namespace

void install() {
  // u9.exe is not large-address-aware (2 GB); the launcher (U9Revival.exe) starts an LAA copy (u9_laa.exe) instead.
  wchar_t exe[MAX_PATH] = {};
  GetModuleFileNameW(nullptr, exe, MAX_PATH);
  SYSTEM_INFO si;
  GetSystemInfo(&si);
  const auto* dos = reinterpret_cast<const IMAGE_DOS_HEADER*>(GetModuleHandleW(nullptr));
  const auto* nt = reinterpret_cast<const IMAGE_NT_HEADERS*>(reinterpret_cast<const uint8_t*>(dos) + dos->e_lfanew);
  const wchar_t* name = wcsrchr(exe, L'\\');
  U9R_LOG("memory: %ls, large-address-aware %d, user address space %.0f MB", name ? name + 1 : exe,
          (nt->FileHeader.Characteristics & IMAGE_FILE_LARGE_ADDRESS_AWARE) ? 1 : 0,
          double(uintptr_t(si.lpMaximumApplicationAddress)) / (1024.0 * 1024.0));
  if (!config().memory_map) return;
  void* target = reinterpret_cast<void*>(GetProcAddress(GetModuleHandleW(L"ntdll.dll"), "NtAllocateVirtualMemory"));
  hook::install_api(target, reinterpret_cast<void*>(&hk_nt_alloc), reinterpret_cast<void**>(&g_nt_alloc),
                    "NtAllocateVirtualMemory (memory map)");
  if (void* ex = reinterpret_cast<void*>(GetProcAddress(GetModuleHandleW(L"ntdll.dll"), "NtAllocateVirtualMemoryEx")))
    hook::install_api(ex, reinterpret_cast<void*>(&hk_nt_alloc_ex), reinterpret_cast<void**>(&g_nt_alloc_ex),
                      "NtAllocateVirtualMemoryEx (memory map)");
}

void frame() {
  const int interval = config().memory_log_s;
  if (interval <= 0) return;
  const DWORD t = GetTickCount();
  if (g_next && int(t - g_next) < 0) return;
  g_next = t + DWORD(interval) * 1000;
  log_now("");
}

void final_report() {
  if (config().memory_log_s > 0) log_now(" (window close)");
}

}  // namespace u9r::memory_log
