cmake_minimum_required(VERSION 3.16)
project(tvstream_jpegli_benchmark LANGUAGES C CXX)

add_subdirectory(/src jpegli EXCLUDE_FROM_ALL)
add_executable(jpegli-bench benchmark.cpp)
target_compile_definitions(jpegli-bench PRIVATE USE_JPEGLI)
target_include_directories(jpegli-bench PRIVATE /src)
target_link_libraries(jpegli-bench PRIVATE jpegli-static)
target_link_options(jpegli-bench PRIVATE -static)

add_executable(turbo-bench benchmark.cpp)
target_include_directories(turbo-bench PRIVATE "${CMAKE_BINARY_DIR}/jpegli/lib/include/jpegli")
target_link_libraries(turbo-bench PRIVATE /usr/lib/aarch64-linux-gnu/libjpeg.a)
target_link_options(turbo-bench PRIVATE -static)
