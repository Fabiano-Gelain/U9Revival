#pragma once

// [Performance] CellStreamUs: extra map cell streaming steps per frame within a time budget, so
// newly visible cells (and their objects) appear in a few frames instead of one cell per frame.
namespace u9r::cell_stream {

void install();  // From DllMain; no-op when CellStreamUs = 0.

}  // namespace u9r::cell_stream
