# Reality front end: loads the core and plugins, runs a game, writes logs.
enable_language(RC)
add_executable(reality WIN32
    ${CMAKE_SOURCE_DIR}/src/frontend/reality.rc
    ${CMAKE_SOURCE_DIR}/src/frontend/main.cpp)
target_include_directories(reality PRIVATE ${CMAKE_SOURCE_DIR}/external/mupen64plus-core/src/api)
target_compile_definitions(reality PRIVATE REALITY_VERSION="${REALITY_VERSION}" REALITY_COMMIT="${REALITY_COMMIT}")
target_compile_definitions(reality PRIVATE NOMINMAX WIN32_LEAN_AND_MEAN)
target_link_libraries(reality PRIVATE SDL2::SDL2 PNG::PNG SDL2::SDL2main shell32 ole32 gdi32 dbghelp)
add_dependencies(reality reality-core reality-video reality-audio reality-input reality-rsp)
add_custom_command(TARGET reality POST_BUILD
    COMMAND ${CMAKE_COMMAND} -E make_directory $<TARGET_FILE_DIR:reality>/data
    COMMAND ${CMAKE_COMMAND} -E copy_if_different
        ${CMAKE_SOURCE_DIR}/external/mupen64plus-core/data/mupen64plus.ini
        ${CMAKE_SOURCE_DIR}/external/mupen64plus-core/data/mupencheat.txt
        $<TARGET_FILE_DIR:reality>/data/
    COMMAND ${CMAKE_COMMAND} -E copy_if_different ${CMAKE_SOURCE_DIR}/data/private-tv-v1 $<TARGET_FILE_DIR:reality>/data/
    COMMAND ${CMAKE_COMMAND} -E copy_if_different ${CMAKE_SOURCE_DIR}/data/arcadia-startup-v1 $<TARGET_FILE_DIR:reality>/data/
    COMMAND ${CMAKE_COMMAND} -E copy_directory ${CMAKE_SOURCE_DIR}/data/branding $<TARGET_FILE_DIR:reality>/data/branding
    COMMAND ${CMAKE_COMMAND} -E copy_directory ${CMAKE_SOURCE_DIR}/data/fonts $<TARGET_FILE_DIR:reality>/data/fonts)
