# audio_fw: DSP audio firmware for OpenRTX on the CSK6 / Retevis C62.
# See README.md in this directory.
#
# Options:
#   AUDIO_FW_TEST_TONE  test-tone capture and null playback, no codec access
#   AUDIO_FW_TRACE      per-interrupt trace words in the diag area
#   AUDIO_FW_DEFINES    extra definitions for test builds
#   AUDIO_FW_FARGAN     neural Codec2: M17 voice frames forwarded by OpenRTX are
#                       decoded with FARGAN and replace the speaker audio (fargan_audio.c)
#   AUDIO_FW_FARGAN_DEMO  demo: FARGAN-decoded test sentences replace the speaker
#                         channel whenever OpenRTX plays
cmake_minimum_required(VERSION 3.10)
include(${SDK_PATH}/cmake/sdk.cmake)

project(venus_cp)
add_binary_target(${PROJECT_NAME})

option(AUDIO_FW_TEST_TONE "Test-tone capture and null playback (no codec access)" OFF)
option(AUDIO_FW_TRACE "Per-interrupt trace words in the diag area" OFF)
# Test builds only, e.g. -DAUDIO_FW_DEFINES="DAC_STANDBY_STRESS_FRAMES=50"
# (CMAKE_C_FLAGS does not work: sdk.cmake sets the compiler flags itself).
set(AUDIO_FW_DEFINES "" CACHE STRING "Extra compile definitions (tests)")
option(AUDIO_FW_FARGAN "Neural Codec2: FARGAN decodes the M17 frames OpenRTX forwards" OFF)
option(AUDIO_FW_FARGAN_DEMO "FARGAN-decoded test sentences on the speaker (demo)" OFF)

if(AUDIO_FW_TEST_TONE)
    set(AUDIO_BACKENDS capture_tone.c playback_null.c)
else()
    set(AUDIO_BACKENDS capture_adc.c playback_dac.c)
endif()

set(AUDIO_FW_SRCS main.c af_service.c streams.c audio_pump.c fault.c ${AUDIO_BACKENDS})

# LSF server (inter-core framework, DSP side), from OpenRTX's vendored copy.
include(${SDK_PATH}/cmake/lsf_sources.cmake)

target_sources(${PROJECT_NAME} PRIVATE ${AUDIO_FW_SRCS} ${LSF_SRCS})
# Our sources only: the vendor LSF code is compiled as it is. Unused-parameter
# warnings come from inline functions in the SDK headers (venus_cp.h).
set_source_files_properties(${AUDIO_FW_SRCS} PROPERTIES
    COMPILE_OPTIONS "-Wall;-Wextra;-Wno-unused-parameter")

# <xtensa/xos.h> must resolve to the SDK's XOS, not the toolchain's.
target_include_directories(${PROJECT_NAME} BEFORE PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/compat)
target_include_directories(${PROJECT_NAME} PRIVATE ${CMAKE_CURRENT_SOURCE_DIR} ${LSF_SERVER_DIR})

# LSF sources: the SDK's XOS headers need xos.h first; lsf_assert.h routes their
# IC_ASSERT into fault.c.
set_source_files_properties(${LSF_SRCS} PROPERTIES
    COMPILE_OPTIONS "-include;xos.h;-include;lsf_assert.h;${LSF_COMPILE_OPTIONS}")

target_link_libraries(${PROJECT_NAME} PRIVATE xos dbg bsp driver opicpy urpc)

if(AUDIO_FW_TEST_TONE)
    target_compile_definitions(${PROJECT_NAME} PRIVATE AUDIO_FW_TEST_TONE=1)
endif()
if(AUDIO_FW_TRACE)
    target_compile_definitions(${PROJECT_NAME} PRIVATE AUDIO_FW_TRACE=1)
endif()
if(AUDIO_FW_FARGAN AND AUDIO_FW_FARGAN_DEMO)
    message(FATAL_ERROR "AUDIO_FW_FARGAN and AUDIO_FW_FARGAN_DEMO exclude each other")
endif()
if(AUDIO_FW_FARGAN OR AUDIO_FW_FARGAN_DEMO)
    include(${SDK_PATH}/apps/fargan_test/fargan.cmake)
    if(AUDIO_FW_FARGAN_DEMO)
        fargan_add(${PROJECT_NAME} TESTVEC ${SDK_PATH}/apps/fargan_test/model/testvec_demo.bin)
        target_compile_definitions(${PROJECT_NAME} PRIVATE AUDIO_FW_FARGAN_DEMO=1)
    else()
        fargan_add(${PROJECT_NAME})
        target_compile_definitions(${PROJECT_NAME} PRIVATE AUDIO_FW_FARGAN=1)
    endif()
    target_sources(${PROJECT_NAME} PRIVATE fargan_audio.c)
    set_source_files_properties(fargan_audio.c PROPERTIES
        COMPILE_OPTIONS "-Wall;-Wextra;-Wno-unused-parameter")
endif()
if(AUDIO_FW_DEFINES)
    target_compile_definitions(${PROJECT_NAME} PRIVATE ${AUDIO_FW_DEFINES})
endif()

# No console: CLOG* without logInit() blocks the caller (once XOS runs it writes
# into a ring buffer and event that only logInit() sets up). The LSF server and
# the SDK libraries log too (ADC_PDM_Initialize, ...); the SDK libraries are
# built per app (sdk.cmake), so silence them here as well.
target_compile_definitions(${PROJECT_NAME} PRIVATE CLOG_LEVEL=0)
foreach(lib xos dbg bsp driver opicpy urpc)
    target_compile_definitions(${lib} PRIVATE CLOG_LEVEL=0)
endforeach()

set_link_script(${PROJECT_NAME} ${SDK_PATH}/boards/c62)
