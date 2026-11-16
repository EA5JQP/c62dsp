# hwfp: floating point on the HiFi4 FPU for both toolchains (include/hwfp.h).
project(hwfp C ASM)

if(XTENSA_TOOLCHAIN STREQUAL "gcc")
    add_library(${PROJECT_NAME} src/hwfp_vec.S)	# SIMD assembly
else()
    add_library(${PROJECT_NAME} src/hwfp_vec.c)	# xt-clang uses the FPU itself
endif()
target_include_directories(${PROJECT_NAME} PUBLIC include)
