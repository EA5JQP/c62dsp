# Minimal stand-in for ListenAI's `cmake` submodule (sdk.py / sdk.cmake), which is
# not available. Provides the same API the apps use:
#
#   include(${SDK_PATH}/cmake/sdk.cmake)   # before project()
#   project(<name>)
#   add_binary_target(<name>)               # builds SDK modules + <name>.elf/.bin
#   set_link_script(<name> <dir>)           # <dir>/board.cmake, or an LSP dir (-mlsp)
#
# Toolchain location: $XT_DEVTOOLS (default /opt/hifi4, the hifi4-dev container),
# expecting $XT_DEVTOOLS/RI-2021.7-linux/{XtensaTools,venus_hifi4}.
# A license must be reachable via $XTENSAD_LICENSE_FILE.

if(NOT DEFINED SDK_PATH)
    get_filename_component(SDK_PATH "${CMAKE_CURRENT_LIST_DIR}/.." ABSOLUTE)
endif()

if(NOT DEFINED ENV{XT_DEVTOOLS})
    set(ENV{XT_DEVTOOLS} /opt/hifi4)
endif()

set(_xt_tools $ENV{XT_DEVTOOLS}/RI-2021.7-linux/XtensaTools)

set(CMAKE_SYSTEM_NAME Generic)
set(CMAKE_SYSTEM_PROCESSOR xtensa)
set(CMAKE_C_COMPILER   ${_xt_tools}/bin/xt-clang)
set(CMAKE_CXX_COMPILER ${_xt_tools}/bin/xt-clang++)
set(CMAKE_ASM_COMPILER ${_xt_tools}/bin/xt-clang)
set(CMAKE_OBJCOPY      ${_xt_tools}/bin/xt-objcopy CACHE FILEPATH "")
set(CMAKE_TRY_COMPILE_TARGET_TYPE STATIC_LIBRARY)
set(CMAKE_EXPORT_COMPILE_COMMANDS ON)

# CSK6001 = production silicon (vendor default). CSK6001_MPW = engineering samples;
# it compiles out the AP2CP combined/sub-IRQ support and changes DMA/clock config.
set(CSK6_CHIP CSK6001 CACHE STRING "CSK6 chip define: CSK6001 or CSK6001_MPW")
set_property(CACHE CSK6_CHIP PROPERTY STRINGS CSK6001 CSK6001_MPW)

macro(add_binary_target name)
    enable_language(C ASM)
    include(${SDK_PATH}/sdk_vars.cmake)
    if(CSK6_CHIP STREQUAL "CSK6001_MPW")
        add_compile_options(-DCSK6001_MPW)
    endif()

    add_subdirectory(${SDK_PATH} ${CMAKE_BINARY_DIR}/sdk)

    add_executable(${name})
    set_target_properties(${name} PROPERTIES SUFFIX ".elf")
    add_custom_command(TARGET ${name} POST_BUILD
        COMMAND ${CMAKE_OBJCOPY} -O binary $<TARGET_FILE:${name}> ${CMAKE_BINARY_DIR}/${name}.bin
        COMMENT "Creating ${name}.bin"
    )
endmacro()

function(set_link_script target dir)
    if(EXISTS ${dir}/board.cmake)
        set(_target ${target})
        include(${dir}/board.cmake)
    else()
        # Vendor LSP directory (specs + ldscripts), e.g. ${SDK_PATH}/arch/min-rt.
        # NOTE: images linked this way do not carry the boot header the c62 ARM
        # loader expects; use ${SDK_PATH}/boards/c62 for the c62 board.
        target_link_options(${target} PRIVATE -mlsp=${dir})
    endif()
endfunction()
