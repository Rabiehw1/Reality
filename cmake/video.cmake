# Reality video: our Mupen64Plus graphics plugin on top of ParaLLEl-RDP (MIT,
# external/parallel-rdp), Themaister's Vulkan-compute implementation of the RDP.

set(PRDP ${CMAKE_SOURCE_DIR}/external/parallel-rdp)
file(GLOB PRDP_RDP_SOURCES ${PRDP}/parallel-rdp/*.cpp)
set(PRDP_SOURCES ${PRDP_RDP_SOURCES})
foreach(f vulkan/buffer vulkan/buffer_pool vulkan/command_buffer vulkan/command_pool vulkan/context
        vulkan/cookie vulkan/descriptor_set vulkan/device vulkan/event_manager vulkan/fence
        vulkan/fence_manager vulkan/image vulkan/indirect_layout vulkan/memory_allocator
        vulkan/pipeline_event vulkan/query_pool vulkan/render_pass vulkan/sampler vulkan/semaphore
        vulkan/semaphore_manager vulkan/shader vulkan/texture/texture_format vulkan/wsi
        util/arena_allocator util/logging util/thread_id util/aligned_alloc util/timer
        util/timeline_trace_file util/environment util/thread_name)
    list(APPEND PRDP_SOURCES ${PRDP}/${f}.cpp)
endforeach()
list(APPEND PRDP_SOURCES ${PRDP}/volk/volk.c)

# Dear ImGui (MIT, external/imgui) draws the in-game menu.
set(IMGUI ${CMAKE_SOURCE_DIR}/external/imgui)
set(IMGUI_SOURCES ${IMGUI}/imgui.cpp ${IMGUI}/imgui_draw.cpp ${IMGUI}/imgui_tables.cpp ${IMGUI}/imgui_widgets.cpp)

add_library(reality-video SHARED ${CMAKE_SOURCE_DIR}/src/video/video_plugin.cpp
    ${CMAKE_SOURCE_DIR}/src/video/game_menu.cpp ${PRDP_SOURCES} ${IMGUI_SOURCES}
    # The core's SDL key-number converter, for hotkeys set in the Settings page.
    ${CMAKE_SOURCE_DIR}/external/mupen64plus-core/src/main/sdl_key_converter.c)
set_target_properties(reality-video PROPERTIES OUTPUT_NAME reality-video PREFIX "")
target_include_directories(reality-video PRIVATE
    ${CMAKE_SOURCE_DIR}/external/mupen64plus-core/src/api
    ${PRDP}/parallel-rdp ${PRDP}/vulkan ${PRDP}/vulkan-headers/include ${PRDP}/volk ${PRDP}/util
    ${IMGUI} ${CMAKE_SOURCE_DIR}/src/video
    ${CMAKE_SOURCE_DIR}/external/mupen64plus-core/src)

target_compile_definitions(reality-video PRIVATE VK_USE_PLATFORM_WIN32_KHR NOMINMAX WIN32_LEAN_AND_MEAN)
add_subdirectory("${CMAKE_SOURCE_DIR}/shared/arcadia-startup" "${CMAKE_BINARY_DIR}/arcadia-startup")
target_link_libraries(reality-video PRIVATE PNG::PNG winmm SDL2::SDL2 Arcadia::Startup)
