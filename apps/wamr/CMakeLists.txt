cmake_minimum_required(VERSION 3.10)
include(${SDK_PATH}/cmake/sdk.cmake)

project(wamr)
add_binary_target(${PROJECT_NAME})

enable_language (ASM)

set(WAMR_BUILD_PLATFORM "xos")
set(WAMR_BUILD_TARGET "XTENSA")
set(WAMR_BUILD_AOT 1)
set(WAMR_BUILD_LIBC_BUILTIN 1)
set(WAMR_BUILD_LIBC_WASI 0)
set(WAMR_BUILD_SIMD 1)
set(WAMR_BUILD_GLOBAL_HEAP_POOL 1)
set(WAMR_BUILD_GLOBAL_HEAP_SIZE 16384) # 16 KB

set_ifndef(WAMR_ROOT_DIR "$ENV{WAMR_ROOT_DIR}")
if(NOT WAMR_ROOT_DIR)
    message(FATAL_ERROR "WAMR_ROOT_DIR is not set")
endif()
include(${WAMR_ROOT_DIR}/build-scripts/runtime_lib.cmake)

target_sources(${PROJECT_NAME} PRIVATE
    ${WAMR_RUNTIME_LIB_SOURCE}
    main.c
    natives.c
    wamr_app.c
    ${PROJECT_BINARY_DIR}/app_aot.c
)

add_custom_command(OUTPUT ${PROJECT_BINARY_DIR}/app_aot.c
    COMMAND python3 ${PROJECT_SOURCE_DIR}/bin2hex.py
        ${PROJECT_SOURCE_DIR}/app.aot
        ${PROJECT_BINARY_DIR}/app_aot.c
        wasm_app
    DEPENDS ${PROJECT_SOURCE_DIR}/app.aot
)

target_link_libraries(${PROJECT_NAME} PRIVATE
    xos
    dbg
    bsp
    driver
    opicpy
)

set_link_script(${PROJECT_NAME} ${SDK_PATH}/arch/min-rt)
