# Board support for the CSK6 (c62) CP image booted by the OpenRTX ARM firmware.
# Included by set_link_script(<target> ${SDK_PATH}/boards/c62) from cmake/sdk.cmake,
# with _target set to the application target.

target_sources(${_target} PRIVATE ${CMAKE_CURRENT_LIST_DIR}/entry.S)
target_include_directories(${_target} PRIVATE ${CMAKE_CURRENT_LIST_DIR}/include)

# Custom script overrides the LSP's ldscripts; -mlsp=min-rt still supplies the
# startfiles/libs from the toolchain specs (same as the proven helloworld build).
target_link_options(${_target} PRIVATE
    -T ${CMAKE_CURRENT_LIST_DIR}/c62_dsp.ld
    -mlsp=min-rt
    -Wl,-Map=${CMAKE_BINARY_DIR}/${_target}.map
)
set_property(TARGET ${_target} APPEND PROPERTY LINK_DEPENDS ${CMAKE_CURRENT_LIST_DIR}/c62_dsp.ld)
