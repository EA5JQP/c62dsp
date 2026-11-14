cmake_minimum_required(VERSION 3.10)
include(${SDK_PATH}/cmake/sdk.cmake)

project(venus_cp)
add_binary_target(${PROJECT_NAME})

# LSF server (inter-core framework, DSP side) from OpenRTX's vendored copy.
set(LSF_SERVER_DIR ${SDK_PATH}/OpenRTX/platform/targets/c62/modules/lib/lsf/lsf_server/src
    CACHE PATH "LSF server sources")
file(GLOB LSF_SRCS ${LSF_SERVER_DIR}/*.c)

target_sources(${PROJECT_NAME} PRIVATE main.c ${LSF_SRCS})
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
endif()

set_link_script(${PROJECT_NAME} ${SDK_PATH}/boards/c62)
