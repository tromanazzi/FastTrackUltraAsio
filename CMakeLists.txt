cmake_minimum_required(VERSION 3.20)
cmake_policy(SET CMP0091 NEW)
project(ftu_asio CXX)
set(CMAKE_MSVC_RUNTIME_LIBRARY "MultiThreaded")  # no VC++ redistributable needed

set(LIBUSBK_DIR "C:/libusbK-dev-kit" CACHE PATH "libusbK development kit")
set(ASIOSDK_DIR "C:/asiosdk" CACHE PATH "Steinberg ASIO SDK")
set(MIDI_HEADERS_DIR "${CMAKE_CURRENT_SOURCE_DIR}/midi_headers" CACHE PATH "Folder containing winrt/Windows.Devices.Midi2.h")

find_path(LIBUSBK_INCLUDE libusbk.h PATHS ${LIBUSBK_DIR} PATH_SUFFIXES includes include REQUIRED)
find_library(LIBUSBK_LIB libusbK PATHS ${LIBUSBK_DIR} PATH_SUFFIXES lib/amd64 bin/lib/amd64 lib/x64 REQUIRED)

add_library(ftu_asio SHARED asio_driver.cpp asio_driver.def)
set_target_properties(ftu_asio PROPERTIES CXX_STANDARD 20)
target_compile_definitions(ftu_asio PRIVATE NOMINMAX _CRT_SECURE_NO_WARNINGS)
target_include_directories(ftu_asio PRIVATE ${MIDI_HEADERS_DIR} ${LIBUSBK_INCLUDE} ${ASIOSDK_DIR}/common)
target_link_libraries(ftu_asio PRIVATE ${LIBUSBK_LIB} avrt winmm advapi32 ole32 oleaut32 uuid runtimeobject)
