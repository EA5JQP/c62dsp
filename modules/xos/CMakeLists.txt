project(xos C ASM)

set(CSRCS
    xos.c
    xos_barrier.c
    xos_blockmem.c
    xos_clib.c
    xos_cond.c
    xos_display.c
    xos_event.c
    xos_hwprofile.c
    xos_idma.c
    xos_msgq.c
    xos_mutex.c
    xos_once.c
    xos_semaphore.c
    xos_sm.c
    xos_start_main.c
    xos_stats.c
    xos_system_check.c
    xos_system_timer.c
    xos_thread.c
    xos_timeofday.c
    xos_timer.c
    xos_tls.c
)

set(SSRCS
    xos_int_table.S
    xos_hwprofile_asm.S
    xos_exc_handler.S
    xos_coproc_handler.S
    xos_handlers.S
    xos_int_stack.S
    xos_vectors.S
    xos_window_vectors.S
)

list(TRANSFORM CSRCS PREPEND src/)
list(TRANSFORM SSRCS PREPEND src/)

add_library(${PROJECT_NAME} ${CSRCS} ${SSRCS})

target_include_directories(${PROJECT_NAME} PUBLIC include)

target_link_libraries(${PROJECT_NAME} PRIVATE -lreftb -lm -lxtutil)

target_compile_options(
    ${PROJECT_NAME} PRIVATE
    -Werror -Wall -Wextra -Wunused-variable -Wundef -Wstrict-prototypes -Wpointer-arith
    -Wcast-qual -Wformat-security -Wmissing-prototypes -Wshadow -Wsign-compare -pedantic
    -Wshadow-all -Wunreachable-code-aggressive -Wduplicate-enum
    -Wcompare-distinct-pointer-types -Warray-bounds-pointer-arithmetic -Wvla
)

target_compile_options(
    ${PROJECT_NAME} PRIVATE
    -DXOS_INT_STACK_SIZE=8192 -DXOS_DEBUG=1
    -DXOS_OPT_STATS=1
)

target_compile_options(
    ${PROJECT_NAME} PRIVATE
    -Wno-missing-prototypes
)
