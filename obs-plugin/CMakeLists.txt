cmake_minimum_required(VERSION 3.20)
project(phone-obs-cam VERSION 1.0.0 LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)

set(OBS_SDK_DIR "${CMAKE_CURRENT_SOURCE_DIR}/deps/obs-sdk")

add_library(phone-obs-cam MODULE
    src/plugin-main.cpp
    src/phone-hub.cpp
    src/h264-decoder.cpp
)

target_include_directories(phone-obs-cam PRIVATE
    "${CMAKE_CURRENT_SOURCE_DIR}/src"
    "${OBS_SDK_DIR}/include"
)

target_compile_options(phone-obs-cam PRIVATE
    $<$<CXX_COMPILER_ID:MSVC>:/utf-8>
)

target_compile_definitions(phone-obs-cam PRIVATE
    UNICODE
    _UNICODE
    WIN32_LEAN_AND_MEAN
    NOMINMAX
    _CRT_SECURE_NO_WARNINGS
)

target_link_libraries(phone-obs-cam PRIVATE
    "${OBS_SDK_DIR}/lib/obs.lib"
    ws2_32
    mfplat
    mfuuid
    mf
    iphlpapi
    gdi32
    user32
)

set_target_properties(phone-obs-cam PROPERTIES
    PREFIX ""
    OUTPUT_NAME "phone-obs-cam"
)
