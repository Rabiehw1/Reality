# Mupen64Plus core, built as Reality's emulation library (reality-core).
# Upstream: external/mupen64plus-core (GPL-2.0-or-later), see external/UPSTREAM.txt.

set(M64P ${CMAKE_SOURCE_DIR}/external/mupen64plus-core)
set(M64P_SRC ${M64P}/src)

set(CORE_SOURCES
    api/callbacks.c api/common.c api/config.c api/debugger.c api/frontend.c api/vidext.c
    backends/api/video_capture_backend.c
    backends/plugins_compat/audio_plugin_compat.c
    backends/plugins_compat/input_plugin_compat.c
    backends/clock_ctime_plus_delta.c backends/dummy_video_capture.c backends/file_storage.c
    device/cart/cart.c device/cart/af_rtc.c device/cart/cart_rom.c device/cart/eeprom.c
    device/cart/flashram.c device/cart/is_viewer.c device/cart/sram.c
    device/controllers/game_controller.c device/controllers/vru_controller.c
    device/controllers/paks/biopak.c device/controllers/paks/mempak.c
    device/controllers/paks/rumblepak.c device/controllers/paks/transferpak.c
    device/dd/dd_controller.c device/dd/disk.c device/device.c
    device/gb/gb_cart.c device/gb/mbc3_rtc.c device/gb/m64282fp.c
    device/memory/memory.c
    device/pif/bootrom_hle.c device/pif/cic.c device/pif/n64_cic_nus_6105.c device/pif/pif.c
    device/r4300/cached_interp.c device/r4300/cp0.c device/r4300/cp1.c device/r4300/cp2.c
    device/r4300/idec.c device/r4300/interrupt.c device/r4300/pure_interp.c
    device/r4300/r4300_core.c device/r4300/tlb.c
    device/rcp/ai/ai_controller.c device/rcp/mi/mi_controller.c device/rcp/pi/pi_controller.c
    device/rcp/rdp/fb.c device/rcp/rdp/rdp_core.c device/rcp/ri/ri_controller.c
    device/rcp/rsp/rsp_core.c device/rcp/si/si_controller.c device/rcp/vi/vi_controller.c
    device/rdram/rdram.c
    main/main.c main/util.c main/cheat.c main/eventloop.c main/rom.c main/savestates.c
    main/screenshot.c main/sdl_key_converter.c main/workqueue.c
    plugin/plugin.c plugin/dummy_video.c plugin/dummy_audio.c plugin/dummy_input.c plugin/dummy_rsp.c
    device/r4300/new_dynarec/new_dynarec.c
)
list(TRANSFORM CORE_SOURCES PREPEND ${M64P_SRC}/)
list(APPEND CORE_SOURCES
    ${M64P}/subprojects/minizip/ioapi.c ${M64P}/subprojects/minizip/zip.c
    ${M64P}/subprojects/minizip/unzip.c ${M64P}/subprojects/md5/md5.c)
if(WIN32)
    list(APPEND CORE_SOURCES ${M64P_SRC}/osal/dynamiclib_win32.c ${M64P_SRC}/osal/files_win32.c)
else()
    list(APPEND CORE_SOURCES ${M64P_SRC}/osal/dynamiclib_unix.c ${M64P_SRC}/osal/files_unix.c)
endif()

# The dynarec's assembly reads structure offsets from asm_defines.c: compile it,
# pull the offsets out of the object file and write a NASM include.
set(ASM_DEFINES_DIR ${CMAKE_BINARY_DIR}/asm_defines)
file(MAKE_DIRECTORY ${ASM_DEFINES_DIR})
add_library(reality-asm-defines OBJECT ${M64P_SRC}/asm_defines/asm_defines.c)
target_include_directories(reality-asm-defines PRIVATE ${M64P_SRC} ${M64P_SRC}/asm_defines ${SDL2_INCLUDE_DIRS})
target_link_libraries(reality-asm-defines PRIVATE SDL2::SDL2)
target_compile_definitions(reality-asm-defines PRIVATE M64P_PARALLEL DYNAREC NEW_DYNAREC=2)
if(MSVC)
    target_compile_options(reality-asm-defines PRIVATE /GL-)
else()
    target_compile_options(reality-asm-defines PRIVATE -fno-lto)
endif()
find_program(BASH bash REQUIRED)
add_custom_command(
    OUTPUT ${ASM_DEFINES_DIR}/asm_defines_nasm.h
    COMMAND ${BASH} ${M64P}/tools/gen_asm_script.sh ${ASM_DEFINES_DIR} $<TARGET_OBJECTS:reality-asm-defines>
    DEPENDS reality-asm-defines ${M64P}/tools/gen_asm_script.sh
    COMMAND_EXPAND_LISTS
    VERBATIM)
add_custom_target(reality-asm-defines-h DEPENDS ${ASM_DEFINES_DIR}/asm_defines_nasm.h)

enable_language(ASM_NASM)
set(LINKAGE ${M64P_SRC}/device/r4300/new_dynarec/x64/linkage_x64.asm)
set_source_files_properties(${LINKAGE} PROPERTIES
    OBJECT_DEPENDS ${ASM_DEFINES_DIR}/asm_defines_nasm.h)
if(WIN32)
    set(CMAKE_ASM_NASM_OBJECT_FORMAT win64)
    set(NASM_DEFS -DWIN64)
else()
    set(CMAKE_ASM_NASM_OBJECT_FORMAT elf64)
    set(NASM_DEFS -DLINUX)
endif()
set_source_files_properties(${LINKAGE} PROPERTIES COMPILE_OPTIONS
    "-I${ASM_DEFINES_DIR}/;-I${M64P_SRC}/;${NASM_DEFS}")

add_library(reality-core SHARED ${CORE_SOURCES} ${LINKAGE})
add_dependencies(reality-core reality-asm-defines-h)
set_target_properties(reality-core PROPERTIES OUTPUT_NAME reality-core PREFIX "")
target_include_directories(reality-core PRIVATE
    ${M64P_SRC} ${M64P_SRC}/asm_defines ${ASM_DEFINES_DIR}
    ${M64P}/subprojects ${M64P}/subprojects/md5 ${M64P}/subprojects/minizip ${M64P}/subprojects/xxhash)
target_compile_definitions(reality-core PRIVATE
    M64P_PARALLEL DYNAREC NEW_DYNAREC=2 M64P_CORE_PROTOTYPES NOCRYPT NOUNCRYPT)
target_link_libraries(reality-core PRIVATE SDL2::SDL2 ZLIB::ZLIB PNG::PNG)
if(MSVC)
    target_compile_definitions(reality-core PRIVATE _CRT_SECURE_NO_DEPRECATE _CRT_SECURE_NO_WARNINGS)
    target_compile_options(reality-core PRIVATE $<$<COMPILE_LANGUAGE:C>:/wd4996 /wd4244 /wd4267>)
else()
    target_compile_options(reality-core PRIVATE $<$<COMPILE_LANGUAGE:C>:-fvisibility=hidden -fno-strict-aliasing -w>)
    target_link_libraries(reality-core PRIVATE ${CMAKE_DL_LIBS} Threads::Threads m)
endif()
