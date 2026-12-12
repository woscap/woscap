# PC JPEG encoders for the intra-codec comparison: jpegli (USE_JPEGLI) and libjpeg-turbo,
# both through the raw 4:2:0 libjpeg API. jpegli source: build/jpegli/source at revision
# c7d342c25d3587ac0110c915989ad94f414b6c8d (see ../jpegli/build-arm64.sh for the checkout).
cmake_minimum_required(VERSION 3.16)
project(intra_codec_jpeg LANGUAGES C CXX)
set(JPEGLI_SRC ${CMAKE_CURRENT_SOURCE_DIR}/../../../build/jpegli/source)
add_subdirectory(${JPEGLI_SRC} jpegli EXCLUDE_FROM_ALL)
add_executable(encode-jpegli jpeg-encode.cpp)
target_compile_definitions(encode-jpegli PRIVATE USE_JPEGLI)
target_include_directories(encode-jpegli PRIVATE ${JPEGLI_SRC})
target_link_libraries(encode-jpegli PRIVATE jpegli-static)
add_executable(encode-turbo jpeg-encode.cpp)
target_link_libraries(encode-turbo PRIVATE jpeg)
