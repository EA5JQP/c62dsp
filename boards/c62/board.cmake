# Board support for the CSK6 (c62) CP image booted by the OpenRTX ARM firmware.
# Included by set_link_script(<target> ${SDK_PATH}/boards/c62) from cmake/sdk.cmake,
# with _target set to the application target.

target_sources(${_target} PRIVATE ${CMAKE_CURRENT_LIST_DIR}/entry.S)
target_include_directories(${_target} PRIVATE ${CMAKE_CURRENT_LIST_DIR}/include)

# Custom script overrides the LSP's ldscripts; -mlsp=min-rt still supplies the
# startfiles/libs from the toolchain specs (same as the proven helloworld build).
target_link_options(${_target} PRIVATE
    -T ${CMAKE_CURRENT_LIST_DIR}/c62_dsp.ld
    -Wl,-Map=${CMAKE_BINARY_DIR}/${_target}.map
)
if(XTENSA_TOOLCHAIN STREQUAL "gcc")
    # No Cadence startup files: entry.S is the whole startup. Newlib's libc
    # and libgcc from the GNU toolchain; gcc_runtime.c supplies the few system
    # calls and helpers they and the SDK need.
    target_sources(${_target} PRIVATE ${CMAKE_CURRENT_LIST_DIR}/gcc_runtime.c)
    target_link_libraries(${_target} PRIVATE xthal c gcc)
    # Pull XOS's vector code out of libxos.a (with xt-clang, the toolchain's
    # _vectors.o references these); c62_dsp.ld places it in .vecbase.
    target_link_options(${_target} PRIVATE
        -Wl,-u,_WindowOverflow4 -Wl,-u,_UserExceptionVector
        -Wl,-u,_KernelExceptionVector -Wl,-u,_DoubleExceptionVector
        -Wl,-u,_DebugExceptionVector -Wl,-u,_NMIExceptionVector)
else()
    target_link_options(${_target} PRIVATE -mlsp=min-rt)
endif()
set_property(TARGET ${_target} APPEND PROPERTY LINK_DEPENDS ${CMAKE_CURRENT_LIST_DIR}/c62_dsp.ld)
