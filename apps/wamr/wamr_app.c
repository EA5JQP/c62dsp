#include "wamr_app.h"

#include <stdint.h>
#include <string.h>

#include "bh_log.h"
#include "cache.h"
#include "natives.h"
#include "venus_cp.h"
#include "venus_log.h"
#include "wasm_export.h"

extern uint8_t wasm_app[];
extern uint32_t wasm_app_size;

#define CONFIG_APP_STACK_SIZE 8192
#define CONFIG_APP_HEAP_SIZE 8192

#define USE_GLOBAL_HEAP 0

#if USE_GLOBAL_HEAP
static char _DMA_PRAM global_heap_buf[WASM_GLOBAL_HEAP_SIZE] = {0};
#endif

static void *
app_instance_main(wasm_module_inst_t module_inst)
{
	const char *exception;

	int ret = wasm_application_execute_main(module_inst, 0, NULL);
	os_printf("app exit: %d\n", ret);
	if ((exception = wasm_runtime_get_exception(module_inst))) {
		os_printf("app exit with exception: %s\n", exception);
	}

	return NULL;
}

static void
dcache_flush(void)
{
#if USE_GLOBAL_HEAP
	dcache_flush_range(
		(uint32_t)global_heap_buf, (uint32_t)global_heap_buf + sizeof(global_heap_buf));
#endif
}

void
load_wamr_app(void)
{
#if 1
	bh_log_set_verbose_level(BH_LOG_LEVEL_VERBOSE);
#endif

	wasm_module_t wasm_module = NULL;
	wasm_module_inst_t wasm_module_inst = NULL;
	char error_buf[128];

	RuntimeInitArgs init_args;
	memset(&init_args, 0, sizeof(RuntimeInitArgs));
#if USE_GLOBAL_HEAP
	init_args.mem_alloc_type = Alloc_With_Pool;
	init_args.mem_alloc_option.pool.heap_buf = global_heap_buf;
	init_args.mem_alloc_option.pool.heap_size = sizeof(global_heap_buf);
#else
	init_args.mem_alloc_type = Alloc_With_System_Allocator;
#endif

	os_printf("Initialize WASM runtime\n");
	if (!wasm_runtime_full_init(&init_args)) {
		os_printf("Init runtime environment failed\n");
		goto err_init;
	}

	set_dcache_flush_func(dcache_flush);

	if (!register_natives()) {
		os_printf("Register natives failed\n");
		goto err_init;
	}

	os_printf("Load WASM runtime\n");
	if (!(wasm_module = wasm_runtime_load(wasm_app, wasm_app_size, error_buf, sizeof(error_buf)))) {
		os_printf("Error in wasm_runtime_load: %s\n", error_buf);
		goto err_load;
	}

	os_printf("Instantiate WASM runtime\n");
	if (!(wasm_module_inst = wasm_runtime_instantiate(wasm_module, CONFIG_APP_STACK_SIZE,
			  CONFIG_APP_HEAP_SIZE, error_buf, sizeof(error_buf)))) {
		os_printf("Error while instantiating: %s\n", error_buf);
		goto err_run;
	}

	os_printf("run main() of the application\n");
	app_instance_main(wasm_module_inst);

	os_printf("Deinstantiate WASM runtime\n");
	wasm_runtime_deinstantiate(wasm_module_inst);

err_run:
	os_printf("Unload WASM module\n");
	wasm_runtime_unload(wasm_module);

err_load:
	os_printf("Destroy WASM runtime\n");
	wasm_runtime_destroy();

err_init:
	return;
}
