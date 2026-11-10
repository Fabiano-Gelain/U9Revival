#pragma once

// Cuts the thread hand-off latency of u9.exe's synchronous resource requests (0x4e4570) under
// [Performance] ResourceSpinUs: both the requesting thread and the resource worker spin briefly on
// their events before blocking.
namespace u9r::resource_spin {

void install();  // From DllMain.

}  // namespace u9r::resource_spin
