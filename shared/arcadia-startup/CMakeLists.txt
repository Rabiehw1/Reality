# SPDX-License-Identifier: GPL-2.0-or-later
add_library(arcadia-startup STATIC startup.cpp)
add_library(Arcadia::Startup ALIAS arcadia-startup)
target_compile_features(arcadia-startup PUBLIC cxx_std_17)
target_include_directories(arcadia-startup PUBLIC "${CMAKE_CURRENT_SOURCE_DIR}")
target_compile_definitions(arcadia-startup PRIVATE WIN32_LEAN_AND_MEAN NOMINMAX)
target_link_libraries(arcadia-startup PRIVATE SDL2::SDL2 mfuuid ole32 uuid)
