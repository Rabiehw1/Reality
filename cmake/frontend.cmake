# Reality front end: loads the core and plugins, runs a game, writes logs.
add_executable(reality ${CMAKE_SOURCE_DIR}/src/frontend/main.cpp)
target_include_directories(reality PRIVATE ${CMAKE_SOURCE_DIR}/external/mupen64plus-core/src/api)
target_compile_definitions(reality PRIVATE REALITY_VERSION="${REALITY_VERSION}" REALITY_COMMIT="${REALITY_COMMIT}")
if(WIN32)
    target_compile_definitions(reality PRIVATE NOMINMAX WIN32_LEAN_AND_MEAN)
endif()
target_link_libraries(reality PRIVATE SDL2::SDL2 PNG::PNG)
if(WIN32)
    target_link_libraries(reality PRIVATE SDL2::SDL2main shell32 ole32)
else()
    target_link_libraries(reality PRIVATE ${CMAKE_DL_LIBS})
endif()
add_dependencies(reality reality-core reality-video reality-audio reality-input reality-rsp)
add_custom_command(TARGET reality POST_BUILD
    COMMAND ${CMAKE_COMMAND} -E make_directory $<TARGET_FILE_DIR:reality>/data
    COMMAND ${CMAKE_COMMAND} -E copy_if_different
        ${CMAKE_SOURCE_DIR}/external/mupen64plus-core/data/mupen64plus.ini
        ${CMAKE_SOURCE_DIR}/external/mupen64plus-core/data/mupencheat.txt
        $<TARGET_FILE_DIR:reality>/data/)
