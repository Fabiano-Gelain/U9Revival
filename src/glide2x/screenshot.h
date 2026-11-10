#pragma once

namespace u9r::glide {

// Polled once per buffer swap in both renderer modes. On the screenshot key, captures the monitor
// as displayed (DXGI desktop duplication, own device, so it works with stock nGlide too) into
// <game>\u9r_shots\<mode>_<n>.bmp for parity comparisons.
void screenshot_poll();
void screenshot_capture();  // Same capture, on demand (bench walking route).

}  // namespace u9r::glide
