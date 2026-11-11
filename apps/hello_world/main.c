#include "ClockManager.h"
#include "venus_log.h"
#include "xos.h"
#include "xos_thread.h"
#include "xos_timer.h"

#define TASK_PRIO_ABOVE_NORMAL (8)

static XosThread boot_task_tcb;
static __attribute__((aligned(4))) uint8_t boot_task_stk[XCHAL_TOTAL_SA_SIZE + 0x600];

__attribute__((__noreturn__)) void
XosFatalProc(int32_t code, const char *msg)
{
	CLOGE("os-fatal: code=%#x(%d) task=%s", (uint16_t)code, code,
		xos_thread_get_name(XOS_THREAD_SELF));
	while (1)
		;
}

static int32_t
app_boot_task(void *arg, int32_t wake)
{
	CLOGI("Hello world!");
	for (int i = 0;; i++) {
		CLOGI("CP: %d", i);
		xos_thread_sleep_msec(1000);
	}
	xos_thread_delete(XOS_THREAD_SELF);
	return 0;
}

int
main(void)
{
	xthal_set_cache_prefetch(XTHAL_DCACHE_PREFETCH_OFF);
	__HAL_CRM_NPU_CLK_ENABLE();
	if (IP_SYSCTRL->REG_SW_RESET_NPU.all) IP_SYSCTRL->REG_SW_RESET_NPU.all = 0xCAFE000C;

	xos_set_clock_freq(CRM_GetCpFreq());
	xos_register_fatal_error_handler(XosFatalProc);

	logInit(2, 115200);

	int ret = xos_thread_create(&boot_task_tcb, 0, app_boot_task, 0, "boot", boot_task_stk,
		sizeof(boot_task_stk), TASK_PRIO_ABOVE_NORMAL, NULL, 0);

	xos_start_system_timer(0, xos_get_clock_freq() / 100);
	xos_start(0);

	return -1;  // should never get here
}
