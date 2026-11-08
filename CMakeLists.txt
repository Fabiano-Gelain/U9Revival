cmake_minimum_required(VERSION 3.25)
project(U9Remaster LANGUAGES CXX)

if(NOT CMAKE_SIZEOF_VOID_P EQUAL 4)
  message(FATAL_ERROR "u9.exe is 32-bit: configure with -A Win32 (use the x86 preset).")
endif()

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_MSVC_RUNTIME_LIBRARY "MultiThreaded$<$<CONFIG:Debug>:Debug>")
set(CMAKE_RUNTIME_OUTPUT_DIRECTORY ${CMAKE_BINARY_DIR}/bin)

add_compile_options(/W4 /permissive- /utf-8)
add_compile_definitions(WIN32_LEAN_AND_MEAN NOMINMAX UNICODE _UNICODE)

add_library(u9r_core STATIC
  src/core/log.cpp
  src/core/config.cpp
  src/core/iat.cpp
)
target_include_directories(u9r_core PUBLIC src)

add_library(glide2x SHARED
  src/glide2x/dllmain.cpp
  src/glide2x/proxy.cpp
  src/glide2x/glide_api.cpp
  src/glide2x/renderer.cpp
  src/glide2x/textures.cpp
  src/glide2x/window_input.cpp
  src/glide2x/input_trace.cpp
  src/glide2x/overlay.cpp
  src/glide2x/screenshot.cpp
  src/glide2x/glide2x.def
)
target_link_libraries(glide2x PRIVATE u9r_core d3d11 dxgi d3dcompiler winmm)
set_target_properties(glide2x PROPERTIES OUTPUT_NAME glide2x)
