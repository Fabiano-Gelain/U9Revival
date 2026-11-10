#include "glide2x/resource_spin.h"

#include <windows.h>
#include <intrin.h>

#include <atomic>
#include <cstdint>
#include <cstring>

#include "core/config.h"
#include "core/hook.h"
#include "core/log.h"

// 0x4e4570 (appearance requests via 0x4116c0, one per activated object) queues a request for the
// worker thread 0x4e4160, SetEvent(worker+4), then WaitForSingleObject(request event, INFINITE) at
// 0x4e4648; the worker blocks on worker+4 at 0x4e4181 whenever the queue is empty. Dialog camera
// switches issue ~3500 of them in one frame: 67-84 ms of requests for 21-27 ms of builds, the rest
// two thread wake-ups per request (RE_NOTES M6). Both waits now poll their event for up to
// ResourceSpinUs before blocking, so back-to-back requests are picked up and answered without a
// sleep. Same threads, same queue order; only the waiting changes.
namespace u9r::resource_spin {
namespace {

constexpr uintptr_t kRequestWait = 0x4e4648;  // call [0x740158] in 0x4e4570
constexpr uintptr_t kWorkerWait = 0x4e4181;   // call [0x740158] in 0x4e4160

int64_t g_spin = 0;  // QPC ticks.
std::atomic<uint32_t> g_req_spun{0}, g_req_blocked{0}, g_work_spun{0}, g_work_blocked{0};
std::atomic<DWORD> g_log{0};

int64_t now() {
  LARGE_INTEGER t;
  QueryPerformanceCounter(&t);
  return t.QuadPart;
}

bool spin(HANDLE h) {
  const int64_t end = now() + g_spin;
  do {
    if (WaitForSingleObject(h, 0) == WAIT_OBJECT_0) return true;
    for (int i = 0; i < 16; ++i) _mm_pause();
  } while (now() < end);
  return false;
}

void log_counts() {
  const DWORD t = GetTickCount();
  DWORD last = g_log.load();
  if (t - last < 10000 || !g_log.compare_exchange_strong(last, t)) return;
  U9R_LOG("resource spin: requests answered while spinning %u, blocked %u; worker woke while spinning %u, blocked %u",
          g_req_spun.load(), g_req_blocked.load(), g_work_spun.load(), g_work_blocked.load());
}

DWORD WINAPI request_wait(HANDLE h, DWORD ms) {
  if (spin(h)) {
    ++g_req_spun;
    log_counts();
    return WAIT_OBJECT_0;
  }
  ++g_req_blocked;
  return WaitForSingleObject(h, ms);
}

DWORD WINAPI worker_wait(HANDLE h, DWORD ms) {
  if (spin(h)) {
    ++g_work_spun;
    return WAIT_OBJECT_0;
  }
  ++g_work_blocked;
  return WaitForSingleObject(h, ms);
}

bool patch_call(uintptr_t site, void* fn, const char* name) {
  static const uint8_t k_call[] = {0xff, 0x15, 0x58, 0x01, 0x74, 0x00};  // call [0x740158]
  uint8_t call[6] = {0xe8, 0, 0, 0, 0, 0x90};
  const int32_t rel = int32_t(reinterpret_cast<uintptr_t>(fn) - (site + 5));
  std::memcpy(call + 1, &rel, 4);
  return hook::patch(site, k_call, call, name);
}

}  // namespace

void install() {
  const int us = config().resource_spin_us;
  if (us <= 0) return;
  LARGE_INTEGER f;
  QueryPerformanceFrequency(&f);
  g_spin = f.QuadPart * us / 1000000;
  const bool a = patch_call(kRequestWait, reinterpret_cast<void*>(&request_wait), "resource request wait (0x4e4648)");
  const bool b = patch_call(kWorkerWait, reinterpret_cast<void*>(&worker_wait), "resource worker wait (0x4e4181)");
  U9R_LOG("resource spin: %d us before blocking (request %d, worker %d)", us, a, b);
}

}  // namespace u9r::resource_spin
