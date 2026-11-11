cmake_minimum_required(VERSION 3.10)
include(${SDK_PATH}/cmake/sdk.cmake)

project(venus_cp)
add_binary_target(${PROJECT_NAME})

target_sources(${PROJECT_NAME} PRIVATE
    main.c
)

target_link_libraries(${PROJECT_NAME} PRIVATE
    xos
    dbg
    bsp
    driver
    opicpy
    urpc
)

set_link_script(${PROJECT_NAME} ${SDK_PATH}/arch/min-rt)
