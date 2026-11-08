#pragma once

namespace u9r::glide {

// Our D3D11 implementation of a Glide export (undecorated name), or null if not implemented.
void* find_impl(const char* name);

}  // namespace u9r::glide
