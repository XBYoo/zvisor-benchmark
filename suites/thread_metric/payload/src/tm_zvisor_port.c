/*
 * SPDX-FileCopyrightText: Copyright The Zephyr Project Contributors
 * SPDX-License-Identifier: Apache-2.0
 */

#include <stdio.h>
#include <zephyr/kernel.h>
#include <zephyr/sys/printk.h>
#include <zvisor_bench/payload.h>

extern void zvisor_upstream_tm_initialize(void (*test_initialization_function)(void));
extern void zvisor_upstream_tm_thread_sleep(int seconds);

static int zvisor_tm_periods_completed;

void tm_initialize(void (*test_initialization_function)(void))
{
	zvisor_bench_emit_metadata(CONFIG_ZVISOR_TM_PERIODS, CONFIG_ZVISOR_TM_DURATION_SEC);
	zvisor_upstream_tm_initialize(test_initialization_function);
}

void tm_thread_sleep(int seconds)
{
	if (zvisor_tm_periods_completed >= CONFIG_ZVISOR_TM_PERIODS) {
		(void)fflush(stdout);
		printk("THREAD_METRIC COMPLETE\n");
		zvisor_bench_finish();
		k_sleep(K_FOREVER);
	}
	zvisor_tm_periods_completed++;
	zvisor_upstream_tm_thread_sleep(seconds);
}
