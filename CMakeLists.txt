cmake_minimum_required(VERSION 3.20)
project(Reality VERSION 0.1.0 LANGUAGES C CXX)

# Reality: a Nintendo 64 emulator for Arcadia.
# Mupen64Plus core + ParaLLEl-RDP (Vulkan) + cxd4 RSP, with Reality's own
# front end, graphics, audio and input glue.

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_POSITION_INDEPENDENT_CODE ON)
set(CMAKE_RUNTIME_OUTPUT_DIRECTORY ${CMAKE_BINARY_DIR}/bin)
set(CMAKE_LIBRARY_OUTPUT_DIRECTORY ${CMAKE_BINARY_DIR}/bin)

if(NOT CMAKE_SIZEOF_VOID_P EQUAL 8)
    message(FATAL_ERROR "Reality builds for 64-bit x86 only")
endif()

set(REALITY_VERSION "${PROJECT_VERSION}" CACHE STRING "Version shown in the app and logs")
set(REALITY_COMMIT "unknown" CACHE STRING "Source commit shown in logs")

find_package(Threads REQUIRED)
find_package(SDL2 REQUIRED)
find_package(ZLIB REQUIRED)
find_package(PNG REQUIRED)

include(cmake/core.cmake)
include(cmake/rsp.cmake)
include(cmake/video.cmake)
include(cmake/audio_input.cmake)
include(cmake/frontend.cmake)
