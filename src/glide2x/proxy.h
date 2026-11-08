#pragma once

#include <windows.h>

namespace u9r::glide {

// Must be called from DllMain before any export is used; the real DLL is loaded next to this module.
void set_module(HMODULE self);

} // namespace u9r::glide
