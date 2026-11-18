#pragma once

namespace u9r::crash_log {

// Logs the first few access violations (registers, EBP-chain return addresses; u9.exe keeps frame
// pointers) to u9remaster.log. Observes only: the exception continues to the game's own handlers.
// Also installs the top-level unhandled-exception filter, which writes a minidump ([Debug] CrashDump)
// next to the log for a fatal exception only.
void install();

// Re-asserts our unhandled-exception filter and logs which module had replaced it, if any. Called
// after the D3D device exists, when the driver/overlay DLLs have loaded.
void check_filter();

// [Debug] DumpKey: writes a full-memory snapshot (u9remaster_snap_<date>_<time>.dmp) of a live state
// such as a soft lock, for offline inspection. Polled once per frame.
void dump_poll();

// Writes a small minidump of the live process now (u9remaster_<tag><date>_<time>.dmp), e.g. before an
// orderly exit on a fatal condition that is not an exception.
void write_dump(const wchar_t* tag);

}  // namespace u9r::crash_log
