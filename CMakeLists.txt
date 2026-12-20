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

if(NOT WIN32 OR NOT CMAKE_SIZEOF_VOID_P EQUAL 8)
    message(FATAL_ERROR "Reality builds for 64-bit Windows only")
endif()

set(REALITY_VERSION "${PROJECT_VERSION}" CACHE STRING "Version shown in the app and logs")
set(REALITY_COMMIT "unknown" CACHE STRING "Source commit shown in logs")

find_package(SDL2 REQUIRED)
find_package(ZLIB REQUIRED)
find_package(PNG REQUIRED)

# Debug symbols (PDB files) for every module, published beside each release so a
# crash or hang dump from a user's machine can be read. /FS lets several compiles
# share one PDB; /OPT:REF and /OPT:ICF keep the release build as small as without.
if(MSVC)
    add_compile_options("$<$<COMPILE_LANGUAGE:C,CXX>:/Zi;/FS>")
    add_link_options(/DEBUG /OPT:REF /OPT:ICF)
endif()

include(cmake/core.cmake)
include(cmake/rsp.cmake)
include(cmake/video.cmake)
include(cmake/audio_input.cmake)
include(cmake/frontend.cmake)

# Optional Windows hotplug check. Test executables stay out of the release build.
add_executable(reality-tv-controllers EXCLUDE_FROM_ALL tools/test-tv-controllers.cpp)
target_include_directories(reality-tv-controllers PRIVATE external/mupen64plus-core/src/api)
target_link_libraries(reality-tv-controllers PRIVATE SDL2::SDL2)
add_dependencies(reality-tv-controllers reality)
