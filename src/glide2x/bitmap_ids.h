#pragma once

#include <cstdint>

// Raises the bitmap manager's in-memory texture ids (one per loaded terrain cell) from 1024 to 4096.
namespace u9r::bitmap_ids {

void install();  // From DllMain, before the bitmap managers are allocated (world init 0x496xxx).
int capacity();
uint32_t pointer_table();  // Offset of the per-id pointer table (by index) in the manager.

}  // namespace u9r::bitmap_ids
