cmake_minimum_required(VERSION 3.20)
project(tv_stream_desktop LANGUAGES CXX)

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
