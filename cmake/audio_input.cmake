# Reality audio and input plugins (SDL2).
foreach(kind audio input)
    add_library(reality-${kind} SHARED ${CMAKE_SOURCE_DIR}/src/${kind}/${kind}_plugin.cpp)
    set_target_properties(reality-${kind} PROPERTIES OUTPUT_NAME reality-${kind} PREFIX "")
    target_include_directories(reality-${kind} PRIVATE ${CMAKE_SOURCE_DIR}/external/mupen64plus-core/src/api)
    target_link_libraries(reality-${kind} PRIVATE SDL2::SDL2)
    target_compile_definitions(reality-${kind} PRIVATE NOMINMAX WIN32_LEAN_AND_MEAN)
endforeach()
