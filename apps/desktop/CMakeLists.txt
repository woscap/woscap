cmake_minimum_required(VERSION 3.20)
project(tv_stream_desktop LANGUAGES CXX)

# Optional sanitizer builds (use a separate build dir), e.g.
#   -DCMAKE_CXX_COMPILER=clang++ -DTVSTREAM_SANITIZE=address,undefined
# Use thread on its own. memory needs MSan-built dependencies.
set(TVSTREAM_SANITIZE "" CACHE STRING "Value for -fsanitize= (address,undefined | thread | memory)")
option(TVSTREAM_FUZZ "Build libFuzzer targets from tools/fuzz (clang only)" OFF)
if(TVSTREAM_SANITIZE)
  add_compile_options(-fsanitize=${TVSTREAM_SANITIZE} -fno-omit-frame-pointer -g)
  add_link_options(-fsanitize=${TVSTREAM_SANITIZE})
  if(TVSTREAM_SANITIZE MATCHES "undefined")
    add_compile_options(-fno-sanitize-recover=undefined)
  endif()
  if(TVSTREAM_SANITIZE MATCHES "memory")
    add_compile_options(-fsanitize-memory-track-origins=2)
  endif()
endif()

# Low-cost hardening for every build.
add_compile_options(-fstack-protector-strong -fstack-clash-protection)
if(NOT CMAKE_BUILD_TYPE STREQUAL "Debug")
  add_compile_options(-U_FORTIFY_SOURCE -D_FORTIFY_SOURCE=3)
endif()
if(CMAKE_SYSTEM_PROCESSOR MATCHES "x86_64|AMD64")
  add_compile_options(-fcf-protection=full)
endif()
add_link_options(-Wl,-z,relro,-z,now)
set(CMAKE_POSITION_INDEPENDENT_CODE ON)

find_package(SDL3 3.2 CONFIG REQUIRED)
find_package(PkgConfig REQUIRED)
find_package(Threads REQUIRED)
pkg_check_modules(GSTREAMER REQUIRED IMPORTED_TARGET
  gstreamer-1.0 gstreamer-app-1.0 gstreamer-video-1.0)

include(FetchContent)
FetchContent_Declare(imgui
  GIT_REPOSITORY https://github.com/ocornut/imgui.git
  GIT_TAG v1.92.5
  GIT_SHALLOW TRUE)
FetchContent_MakeAvailable(imgui)

add_executable(tv-stream-desktop main.cpp sender.cpp
  "${imgui_SOURCE_DIR}/imgui.cpp"
  "${imgui_SOURCE_DIR}/imgui_draw.cpp"
  "${imgui_SOURCE_DIR}/imgui_tables.cpp"
  "${imgui_SOURCE_DIR}/imgui_widgets.cpp"
  "${imgui_SOURCE_DIR}/backends/imgui_impl_sdl3.cpp"
  "${imgui_SOURCE_DIR}/backends/imgui_impl_sdlrenderer3.cpp")
target_compile_features(tv-stream-desktop PRIVATE cxx_std_17)
target_include_directories(tv-stream-desktop PRIVATE
  "${imgui_SOURCE_DIR}" "${imgui_SOURCE_DIR}/backends")
target_link_libraries(tv-stream-desktop PRIVATE SDL3::SDL3 PkgConfig::GSTREAMER Threads::Threads)

# libFuzzer targets for the receive-path parsers. Run, for example:
#   build/desktop-fuzz/fuzz_tile_decoder -max_total_time=60 tools/fuzz/seeds/tile-decoder
#   build/desktop-fuzz/fuzz_tile_decoder tools/fuzz/regressions/*
if(TVSTREAM_FUZZ)
  enable_language(C)
  set(fuzz_dir "${CMAKE_CURRENT_SOURCE_DIR}/../../tools/fuzz")
  add_executable(fuzz_tile_decoder "${fuzz_dir}/fuzz_tile_decoder.c")
  add_executable(fuzz_assemble "${fuzz_dir}/fuzz_assemble.cpp")
  foreach(target fuzz_tile_decoder fuzz_assemble)
    target_include_directories(${target} PRIVATE
      "${CMAKE_CURRENT_SOURCE_DIR}/../../tools/diagnostics/jpeg-tiles")
    target_compile_options(${target} PRIVATE -fsanitize=fuzzer,address,undefined -g)
    target_link_options(${target} PRIVATE -fsanitize=fuzzer,address,undefined)
    target_link_libraries(${target} PRIVATE PkgConfig::LIBJPEG)
  endforeach()
endif()
