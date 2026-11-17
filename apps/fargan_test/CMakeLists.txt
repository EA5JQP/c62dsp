cmake_minimum_required(VERSION 3.10)
include(${SDK_PATH}/cmake/sdk.cmake)

project(venus_cp C ASM)
add_binary_target(${PROJECT_NAME})

# FARGAN, the model (model/, tools/export_model.py) and the 20 test
# bitstreams (tools/make_testvec.py). See README.md.
include(${CMAKE_CURRENT_SOURCE_DIR}/fargan.cmake)
fargan_add(${PROJECT_NAME} TESTVEC ${CMAKE_CURRENT_SOURCE_DIR}/model/testvec.bin)

target_sources(${PROJECT_NAME} PRIVATE main.c)

# main() decodes on the boot stack: Opus' run_fargan_subframe() alone keeps
# ~45 KB on it.
target_link_options(${PROJECT_NAME} PRIVATE -Wl,--defsym=_c62_stack_size=0x20000)

target_link_libraries(${PROJECT_NAME} PRIVATE bsp driver)

set_link_script(${PROJECT_NAME} ${SDK_PATH}/boards/c62)
