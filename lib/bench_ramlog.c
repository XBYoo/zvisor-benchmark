/*
 * SPDX-FileCopyrightText: Copyright The Zephyr Project Contributors
 * SPDX-License-Identifier: Apache-2.0
 */

#include <zvisor_bench/ramlog.h>

#include <string.h>
#include <zephyr/kernel.h>
#include <zephyr/arch/arm64/lib_helpers.h>
#include <zephyr/device.h>
#include <zephyr/drivers/pm_cpu_ops.h>
#include <zephyr/init.h>
#include <zephyr/spinlock.h>
#include <zephyr/sys/atomic.h>
#include <zephyr/sys/barrier.h>
#include <zephyr/sys/device_mmio.h>
#include <zephyr/sys/libc-hooks.h>
#include <zephyr/sys/printk-hooks.h>
#include <zephyr/sys/reboot.h>

static struct k_spinlock ramlog_lock;
static volatile struct zvisor_ramlog_hdr *rl_hdr;
static volatile char *rl_buf;
static uint32_t rl_cap;
static printk_hook_fn_t orig_printk_fn;

static K_SEM_DEFINE(rl_done_sem, 0, 1);
static atomic_t rl_done_flag = ATOMIC_INIT(0);
static char rl_line[160];
static size_t rl_line_len;

static bool line_is_pass(const char *s)
{
	return strstr(s, "ZVISOR BENCHMARK COMPLETE") != NULL ||
	       strstr(s, "PROJECT EXECUTION SUCCESSFUL") != NULL ||
	       strstr(s, "COREMARK BENCHMARK COMPLETE") != NULL ||
	       strstr(s, "COREMARK_PRO BENCHMARK COMPLETE") != NULL ||
	       strstr(s, "COREMARK-PRO BENCHMARK COMPLETE") != NULL ||
	       strstr(s, "THREAD_METRIC COMPLETE") != NULL ||
	       strstr(s, "THREAD-METRIC BENCHMARK COMPLETE") != NULL ||
	       strstr(s, "VMEXIT BENCHMARK COMPLETE") != NULL ||
	       strstr(s, "MEM_IO BENCHMARK COMPLETE") != NULL ||
	       strstr(s, "IVSHMEM BENCHMARK COMPLETE") != NULL ||
	       strstr(s, "IVSHMEM_IPC BENCHMARK COMPLETE") != NULL ||
	       strstr(s, "LIFECYCLE_BOOT BENCHMARK COMPLETE") != NULL ||
	       strstr(s, "IRQ_LATENCY BENCHMARK COMPLETE") != NULL ||
	       strstr(s, "MULTI_VM BENCHMARK COMPLETE") != NULL ||
	       strstr(s, "SMP_GUEST BENCHMARK COMPLETE") != NULL ||
	       strstr(s, "HOST_REGRESSION BENCHMARK COMPLETE") != NULL ||
	       strstr(s, "HOST_INTERFERENCE BENCHMARK COMPLETE") != NULL;
}

static bool line_is_fail(const char *s)
{
	return strstr(s, "ZVISOR BENCHMARK FAILED") != NULL ||
	       strstr(s, "PROJECT EXECUTION FAILED") != NULL;
}

static int ramlog_char_out(int c)
{
	bool notify = false;
	k_spinlock_key_t key = k_spin_lock(&ramlog_lock);

	if (rl_hdr != NULL && rl_buf != NULL && c != '\r') {
		uint32_t len = rl_hdr->len;

		if (len < rl_cap - 1U) {
			rl_buf[len++] = (char)c;
			rl_buf[len] = '\0';
			rl_hdr->len = len;
		} else {
			rl_hdr->overflow = 1U;
		}
		rl_hdr->seq++;
		barrier_dsync_fence_full();

		if (c == '\n' || rl_line_len >= sizeof(rl_line) - 1U) {
			rl_line[rl_line_len] = '\0';
			if (line_is_pass(rl_line)) {
				rl_hdr->status = ZVISOR_RAMLOG_STAT_PASS;
				barrier_dsync_fence_full();
				if (atomic_cas(&rl_done_flag, 0, 1)) {
					notify = true;
				}
			} else if (line_is_fail(rl_line)) {
				rl_hdr->status = ZVISOR_RAMLOG_STAT_FAIL;
				barrier_dsync_fence_full();
				if (atomic_cas(&rl_done_flag, 0, 1)) {
					notify = true;
				}
			}
			rl_line_len = 0U;
		} else {
			rl_line[rl_line_len++] = (char)c;
		}
	}

	k_spin_unlock(&ramlog_lock, key);

	if (notify) {
		k_sem_give(&rl_done_sem);
	}
	if (orig_printk_fn != NULL) {
		return orig_printk_fn(c);
	}
	return c;
}

static int bench_ramlog_init(void)
{
	mm_reg_t va = 0;

	device_map(&va, CONFIG_ZVISOR_BENCH_RAMLOG_PHYS, CONFIG_ZVISOR_BENCH_RAMLOG_SIZE,
		   K_MEM_CACHE_NONE);
	rl_hdr = (volatile struct zvisor_ramlog_hdr *)va;
	rl_buf = (volatile char *)(va + sizeof(struct zvisor_ramlog_hdr));
	rl_cap = CONFIG_ZVISOR_BENCH_RAMLOG_SIZE - sizeof(struct zvisor_ramlog_hdr);

	rl_hdr->cap = rl_cap;
	rl_hdr->len = 0U;
	rl_hdr->overflow = 0U;
	rl_hdr->status = ZVISOR_RAMLOG_STAT_RUN;
	rl_hdr->seq = 1U;
	rl_hdr->current_el = (uint32_t)(read_currentel() >> 2);
	rl_hdr->mpidr = (uint32_t)(read_mpidr_el1() & 0xffffffULL);
	rl_buf[0] = '\0';
	barrier_dsync_fence_full();
	rl_hdr->magic = ZVISOR_RAMLOG_MAGIC;
	barrier_dsync_fence_full();

	orig_printk_fn = __printk_get_hook();
	__printk_hook_install(ramlog_char_out);
#if defined(CONFIG_STDOUT_CONSOLE)
	__stdout_hook_install(ramlog_char_out);
#endif
	return 0;
}

SYS_INIT(bench_ramlog_init, POST_KERNEL, 0);

static void ramlog_watchdog_thread(void *p1, void *p2, void *p3)
{
	ARG_UNUSED(p1);
	ARG_UNUSED(p2);
	ARG_UNUSED(p3);

	int ret = k_sem_take(&rl_done_sem, K_SECONDS(CONFIG_ZVISOR_BENCH_RAMLOG_TIMEOUT_SEC));

	if (ret == 0) {
		k_msleep(200);
	} else if (rl_hdr != NULL) {
		rl_hdr->status = ZVISOR_RAMLOG_STAT_TOUT;
		barrier_dsync_fence_full();
	}

	k_msleep(100);
#if defined(CONFIG_PM_CPU_OPS)
	(void)pm_system_reset(SYS_WARM_RESET);
#endif
#if defined(CONFIG_REBOOT)
	sys_reboot(SYS_REBOOT_COLD);
#endif
}

K_THREAD_DEFINE(zvisor_ramlog_wd_tid, 2048, ramlog_watchdog_thread,
		NULL, NULL, NULL, -10, 0, 0);
