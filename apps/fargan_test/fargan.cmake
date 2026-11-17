# fargan.cmake - Codec2 3200 -> FARGAN (int8, NPU + HiFi4) for a c62 DSP app.
#
#   include(${SDK_PATH}/apps/fargan_test/fargan.cmake)
#   fargan_add(<target> [TESTVEC <file.bin>])
#
# Adds Codec2-mod (parameter decoding), Codec2-mod-neural's decoder and feature
# mapping, Opus' FARGAN code, the int8 model (model/, tools/export_model.py), the
# NPU/HiFi4 backend (npu_luna.c) and libluna. TESTVEC (tools/make_testvec.py)
# embeds test bitstreams as fargan_testvec[]. The caller needs a stack of
# ~64 KB for the thread that decodes: Opus' run_fargan_subframe() keeps ~45 KB
# on it.
set(FARGAN_DIR ${CMAKE_CURRENT_LIST_DIR})

function(fargan_add target)
    cmake_parse_arguments(FA "" "TESTVEC" "" ${ARGN})
    set(model ${FARGAN_DIR}/model)
    set(neur ${SDK_PATH}/third_party/Codec2-mod-neural)
    set(opus ${neur}/third_party/opus)
    set(c2mod ${SDK_PATH}/third_party/Codec2-mod)
    set(luna ${SDK_PATH}/third_party/luna)

    # Codec2-mod: only what the parameter decoding needs (no encoder, no
    # sinusoidal synthesis): keeps the 1 MB image budget.
    set(c2mod_src quantise.c interp.c lpc.c delta_lsp_cb.c codec2_mod.c util.c)
    list(TRANSFORM c2mod_src PREPEND ${c2mod}/src/)

    set(hot
        ${FARGAN_DIR}/fargan_nnet.c
        ${FARGAN_DIR}/fargan_kernels.c
        ${model}/fargan_npu_data.c
        ${neur}/src/c2fargan.c
        ${neur}/src/c2f_features.c
        ${opus}/dnn/fargan.c
        ${opus}/dnn/nnet.c
        ${opus}/dnn/parse_lpcnet_weights.c)
    target_sources(${target} PRIVATE ${hot} ${c2mod_src}
        ${FARGAN_DIR}/npu_luna.c ${FARGAN_DIR}/weights.S)
    # The SDK builds with -Os; the float hot paths want -O3.
    set_source_files_properties(${hot} PROPERTIES COMPILE_OPTIONS "-O3")

    set(deps ${model}/fargan_npu_weights.bin ${model}/fargan_cond_weights.bin)
    set(defs SUPPRESS_PERF_WARNINGS
        FARGAN_NPU_WEIGHTS_BIN="${model}/fargan_npu_weights.bin"
        FARGAN_COND_WEIGHTS_BIN="${model}/fargan_cond_weights.bin")
    if(FA_TESTVEC)
        list(APPEND deps ${FA_TESTVEC})
        list(APPEND defs FARGAN_TESTVEC_BIN="${FA_TESTVEC}")
    endif()
    set_source_files_properties(${FARGAN_DIR}/weights.S PROPERTIES OBJECT_DEPENDS "${deps}")
    target_compile_definitions(${target} PRIVATE ${defs})

    target_include_directories(${target} PRIVATE
        ${FARGAN_DIR} ${luna}/include
        ${neur}/include ${neur}/src ${neur}/model
        ${opus} ${opus}/dnn ${opus}/celt ${opus}/include
        ${c2mod}/inc)
    target_link_libraries(${target} PRIVATE ${luna}/lib/libluna.a m)
endfunction()
