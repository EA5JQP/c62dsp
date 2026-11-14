cmake_minimum_required(VERSION 3.10)
include(${SDK_PATH}/cmake/sdk.cmake)

project(venus_cp)
add_binary_target(${PROJECT_NAME})

# LSF server (inter-core framework, DSP side) from OpenRTX's vendored copy.
set(LSF_SERVER_DIR ${SDK_PATH}/OpenRTX/platform/targets/c62/modules/lib/lsf/lsf_server/src
    CACHE PATH "LSF server sources")
file(GLOB LSF_SRCS ${LSF_SERVER_DIR}/*.c)

target_sources(${PROJECT_NAME} PRIVATE main.c af_service.c audio_pump.c audio_capture.c audio_playback.c ${LSF_SRCS})
# <xtensa/xos.h> must be the SDK's XOS, not the toolchain's
target_include_directories(${PROJECT_NAME} BEFORE PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/compat)
target_include_directories(${PROJECT_NAME} PRIVATE ${LSF_SERVER_DIR})
# The SDK XOS headers are order-sensitive: xos.h first
set_source_files_properties(${LSF_SRCS} PROPERTIES COMPILE_OPTIONS "-include;xos.h")

target_link_libraries(${PROJECT_NAME} PRIVATE xos dbg bsp driver opicpy urpc)

option(DSP_UART_LOG "Enable CP UART logging (UART2 TX @ PB8)" OFF)
if(DSP_UART_LOG)
    target_compile_definitions(${PROJECT_NAME} PRIVATE DSP_UART_LOG=1)
else()
    # CLOG* without logInit() hangs (no output function). The LSF server logs everywhere.
    target_compile_definitions(${PROJECT_NAME} PRIVATE CLOG_LEVEL=0)
    # So do the SDK drivers (ADC_PDM_Initialize logs its version): once XOS runs,
    # logDbg() writes into a ring buffer and event that only logInit() sets up,
    # and the record START call blocked in there. The SDK libraries are built
    # per app (sdk.cmake), so silence them here too.
    foreach(lib xos dbg bsp driver opicpy urpc)
        target_compile_definitions(${lib} PRIVATE CLOG_LEVEL=0)
    endforeach()
endif()

set_link_script(${PROJECT_NAME} ${SDK_PATH}/boards/c62)

# Phase 2b fallback: synthetic 1 kHz capture instead of ADC01 (no codec access).
option(AUDIO_FW_TEST_TONE "Capture a 1 kHz test tone instead of ADC01" OFF)
if(AUDIO_FW_TEST_TONE)
    target_compile_definitions(${PROJECT_NAME} PRIVATE AUDIO_FW_TEST_TONE=1)
endif()
