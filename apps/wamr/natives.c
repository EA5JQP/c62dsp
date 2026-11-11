#include "natives.h"

#include "wasm_export.h"

#define COUNT(x) (sizeof(x) / sizeof(x[0]))

#include "xos.h"
#include "xos_timer.h"

static void
native_usleep(wasm_exec_env_t exec_env, uint64_t usecs)
{
	xos_thread_sleep_usec(usecs);
}

static NativeSymbol native_symbols[] = {
	{"usleep", native_usleep, "(I)"},
};

bool
register_natives(void)
{
	return wasm_runtime_register_natives("env", native_symbols, COUNT(native_symbols));
}
