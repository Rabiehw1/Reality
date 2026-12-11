# cxd4 RSP: a low-level (LLE) interpreter of the N64's RSP, so every game's own
# microcode runs instead of high-level guesses. Upstream: external/rsp-cxd4 (CC0).

set(CXD4 ${CMAKE_SOURCE_DIR}/external/rsp-cxd4)
add_library(reality-rsp SHARED ${CXD4}/module.c ${CXD4}/su.c ${CXD4}/vu/vu.c
    ${CXD4}/vu/multiply.c ${CXD4}/vu/add.c ${CXD4}/vu/select.c ${CXD4}/vu/logical.c
    ${CXD4}/vu/divide.c
    $<IF:$<BOOL:${WIN32}>,${CXD4}/osal_dynamiclib_win32.c,${CXD4}/osal_dynamiclib_unix.c>)
set_target_properties(reality-rsp PROPERTIES OUTPUT_NAME reality-rsp PREFIX "")
target_include_directories(reality-rsp PRIVATE ${CXD4} ${CMAKE_SOURCE_DIR}/external/mupen64plus-core/src/api)
# ARCH_MIN_SSE2: SSE2 vector unit paths (every x86-64 CPU has SSE2).
target_compile_definitions(reality-rsp PRIVATE ARCH_MIN_SSE2 M64P_PLUGIN_API)
if(MSVC)
    target_compile_options(reality-rsp PRIVATE /wd4996 /wd4244)
else()
    target_compile_options(reality-rsp PRIVATE -w -fno-strict-aliasing)
endif()
