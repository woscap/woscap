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
  gstreamer-1.0 gstreamer-app-1.0 gstreamer-video-1.0 gstreamer-net-1.0 gio-2.0)
# Resolve libjpeg through the same pkg-config as GStreamer, so its header and
# library come from one installation. Mixing ABIs makes libjpeg abort on init.
pkg_check_modules(LIBJPEG REQUIRED IMPORTED_TARGET libjpeg)

include(FetchContent)
FetchContent_Declare(imgui
  GIT_REPOSITORY https://github.com/ocornut/imgui.git
  GIT_TAG v1.92.5
  GIT_SHALLOW TRUE)
FetchContent_MakeAvailable(imgui)

add_executable(tv-stream-desktop main.cpp sender.cpp upscaler.cpp pcm-player.cpp
  "${imgui_SOURCE_DIR}/imgui.cpp"
  "${imgui_SOURCE_DIR}/imgui_draw.cpp"
  "${imgui_SOURCE_DIR}/imgui_tables.cpp"
  "${imgui_SOURCE_DIR}/imgui_widgets.cpp"
  "${imgui_SOURCE_DIR}/backends/imgui_impl_sdl3.cpp"
  "${imgui_SOURCE_DIR}/backends/imgui_impl_sdlrenderer3.cpp")
target_compile_features(tv-stream-desktop PRIVATE cxx_std_17)
target_include_directories(tv-stream-desktop PRIVATE
  "${imgui_SOURCE_DIR}" "${imgui_SOURCE_DIR}/backends"
  "${CMAKE_CURRENT_SOURCE_DIR}/../../tools/diagnostics/jpeg-tiles")
target_link_libraries(tv-stream-desktop PRIVATE SDL3::SDL3 PkgConfig::GSTREAMER Threads::Threads PkgConfig::LIBJPEG)

FetchContent_Declare(openhtj2k
  GIT_REPOSITORY https://github.com/osamu620/OpenHTJ2K.git
  GIT_TAG e60aa56d564d0c934289a51bea7d1bc4ec2bbc04)
function(add_htj2k_decoder)
  set(BUILD_SHARED_LIBS OFF)
  set(OPENHTJ2K_BUILD_APPS OFF)
  set(OPENHTJ2K_BUILD_TESTS OFF)
  set(CMAKE_DISABLE_FIND_PACKAGE_TIFF ON)
  FetchContent_MakeAvailable(openhtj2k)
endfunction()
add_htj2k_decoder()
target_sources(tv-stream-desktop PRIVATE htj2k-decoder.cpp)
target_link_libraries(tv-stream-desktop PRIVATE open_htj2k)


find_program(GLSLANG_VALIDATOR glslangValidator)
if(SDL3_VERSION VERSION_GREATER_EQUAL 3.4 AND GLSLANG_VALIDATOR)
  FetchContent_Declare(fsr1
    GIT_REPOSITORY https://github.com/GPUOpen-Effects/FidelityFX-FSR.git
    GIT_TAG a21ffb8f6c13233ba336352bdff293894c706575)
  FetchContent_Declare(nis
    GIT_REPOSITORY https://github.com/NVIDIAGameWorks/NVIDIAImageScaling.git
    GIT_TAG 35e13ba316c98eeecf16f37eae70ce88019911f6)
  FetchContent_MakeAvailable(fsr1 nis)
  function(embed_shader name filename includes)
    set(header "${CMAKE_CURRENT_BINARY_DIR}/${name}_spirv.hpp")
    set(binary "${CMAKE_CURRENT_BINARY_DIR}/${name}.spv")
    add_custom_command(OUTPUT "${header}"
      COMMAND "${GLSLANG_VALIDATOR}" -V "-I${includes}"
        -o "${binary}" "${CMAKE_CURRENT_SOURCE_DIR}/shaders/${filename}"
      COMMAND "${CMAKE_COMMAND}" "-DINPUT=${binary}" "-DOUTPUT=${header}"
        "-DSYMBOL=${name}_spirv" -P "${CMAKE_CURRENT_SOURCE_DIR}/shaders/embed.cmake"
      DEPENDS "shaders/${filename}" shaders/embed.cmake ${ARGN}
      VERBATIM)
    target_sources(tv-stream-desktop PRIVATE "${header}")
  endfunction()
  embed_shader(deblock deblock.frag "${CMAKE_CURRENT_SOURCE_DIR}/shaders")
  embed_shader(upscale upscale.frag "${fsr1_SOURCE_DIR}/ffx-fsr"
    "${fsr1_SOURCE_DIR}/ffx-fsr/ffx_a.h" "${fsr1_SOURCE_DIR}/ffx-fsr/ffx_fsr1.h")
  embed_shader(nis nis.comp "${nis_SOURCE_DIR}/NIS" "${nis_SOURCE_DIR}/NIS/NIS_Scaler.h")
  target_sources(tv-stream-desktop PRIVATE nis-upscaler.cpp gpu-deblock.cpp)
  target_include_directories(tv-stream-desktop PRIVATE "${CMAKE_CURRENT_BINARY_DIR}" "${nis_SOURCE_DIR}/NIS")
  target_compile_definitions(tv-stream-desktop PRIVATE TVSTREAM_GPU_UPSCALING)
endif()

find_package(ncnn CONFIG QUIET)
if(TARGET ncnn AND NCNN_VULKAN)
  FetchContent_Declare(rife
    GIT_REPOSITORY https://github.com/nihui/rife-ncnn-vulkan.git
    GIT_TAG a7532fc3f9f8f008cd6eecd6f2ffe2a9698e0cf7
    GIT_SUBMODULES "")
  FetchContent_MakeAvailable(rife)

  # Build the inference engine without upstream's image-sequence CLI.
  set(rife_source "${rife_SOURCE_DIR}/src")
  file(GLOB rife_shaders "${rife_source}/*.comp")
  foreach(shader IN LISTS rife_shaders)
    get_filename_component(name "${shader}" NAME)
    set(header "${CMAKE_CURRENT_BINARY_DIR}/${name}.hex.h")
    add_custom_command(OUTPUT "${header}"
      COMMAND "${CMAKE_COMMAND}" "-DSHADER_SRC=${shader}" "-DSHADER_COMP_HEADER=${header}"
        -P "${rife_source}/generate_shader_comp_header.cmake"
      DEPENDS "${shader}" "${rife_source}/generate_shader_comp_header.cmake"
      VERBATIM)
    target_sources(tv-stream-desktop PRIVATE "${header}")
  endforeach()
  # Current ncnn removed pack8 shaders. RIFE's warp also supports pack1 and pack4.
  file(READ "${rife_source}/warp.cpp" rife_warp)
  string(REPLACE "if (opt.use_shader_pack8)" "if (false)" rife_warp "${rife_warp}")
  file(CONFIGURE OUTPUT rife-warp.cpp CONTENT "${rife_warp}" @ONLY)
  target_sources(tv-stream-desktop PRIVATE rife-interpolator.cpp
    "${rife_source}/rife.cpp" "${CMAKE_CURRENT_BINARY_DIR}/rife-warp.cpp")
  target_include_directories(tv-stream-desktop PRIVATE "${rife_source}" "${CMAKE_CURRENT_BINARY_DIR}")
  target_link_libraries(tv-stream-desktop PRIVATE ncnn)
  target_compile_definitions(tv-stream-desktop PRIVATE TVSTREAM_RIFE)
  foreach(model_file flownet.param flownet.bin)
    configure_file("${rife_SOURCE_DIR}/models/rife-v4.6/${model_file}"
      "rife-v4.6/${model_file}" COPYONLY)
  endforeach()
  configure_file("${rife_SOURCE_DIR}/LICENSE" "rife-v4.6/LICENSE" COPYONLY)
endif()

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
