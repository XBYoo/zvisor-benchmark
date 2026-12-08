/*
 * SPDX-FileCopyrightText: Copyright The Zephyr Project Contributors
 * SPDX-License-Identifier: Apache-2.0
 */

#include <stdio.h>
#include <stdlib.h>
#include <time.h>

#include <zephyr/kernel.h>
#include <zephyr/sys/printk.h>
#include <zvisor_bench/payload.h>

extern int coremark_pro_workload_main(int argc, char *argv[]);

static uint64_t cmpro_start_cycles;
static volatile int cmpro_exit_code;

clock_t clock(void)
{
	return (clock_t)0;
}

void al_signal_start(void)
{
	cmpro_start_cycles = sys_clock_cycle_get_64();
}

size_t al_signal_finished(void)
{
	return (size_t)(sys_clock_cycle_get_64() - cmpro_start_cycles);
}

size_t al_signal_now(void)
{
	return (size_t)(sys_clock_cycle_get_64() - cmpro_start_cycles);
}

size_t al_ticks_per_sec(void)
{
	return (size_t)sys_clock_hw_cycles_per_sec();
}

size_t al_tick_granularity(void)
{
	return 1U;
}

char *al_getenv(const char *key)
{
	ARG_UNUSED(key);
	return NULL;
}

int al_item_setaffinity(unsigned int kernel_id, unsigned int instance_id, unsigned int context_id)
{
	ARG_UNUSED(kernel_id);
	ARG_UNUSED(instance_id);
	ARG_UNUSED(context_id);
	return 0;
}

void al_set_hardware_info(char *pdescription)
{
	ARG_UNUSED(pdescription);
}

void al_exit(int exit_code)
{
	cmpro_exit_code = exit_code;
	(void)fflush(stdout);
	if (exit_code == 0) {
		printk("COREMARK_PRO BENCHMARK COMPLETE\n");
	} else {
		printk("COREMARK_PRO BENCHMARK FAILED: exit=%d\n", exit_code);
	}
	zvisor_bench_finish();
	k_sleep(K_FOREVER);
}

static int run_pass(const char *tag, const char *verify_flag, int iterations)
{
	char iter_arg[32];
	char *argv_buf[8];
	int argc = 0;
	int rc;

	(void)fflush(stdout);
	printk("CMPRO_PHASE,%s\n", tag);
	argv_buf[argc++] = "coremark-pro";
	argv_buf[argc++] = "-c1";
	argv_buf[argc++] = "-w1";
	argv_buf[argc++] = (char *)verify_flag;
	if (iterations > 0) {
		(void)snprintf(iter_arg, sizeof(iter_arg), "-i%d", iterations);
		argv_buf[argc++] = iter_arg;
	}
	argv_buf[argc] = NULL;

	rc = coremark_pro_workload_main(argc, argv_buf);
	(void)fflush(stdout);
	return rc;
}

int main(void)
{
	int rc;

	zvisor_bench_emit_metadata(CONFIG_ZVISOR_CMPRO_ITERATIONS, ZVISOR_CMPRO_FP_BITS);

	/* 1. Single-iteration numerical verification pass (-v1, asserts fails=0). */
	rc = run_pass("VERIFY", "-v1", 1);
	if (rc != 0 || cmpro_exit_code != 0) {
		printk("COREMARK_PRO BENCHMARK FAILED: verify rc=%d exit=%d\n", rc,
		       cmpro_exit_code);
		zvisor_bench_finish();
		return 1;
	}

	/* 2. Timed multi-iteration performance pass (-v0, checks per-iteration CRC). */
	rc = run_pass("PERF", "-v0", CONFIG_ZVISOR_CMPRO_ITERATIONS);
	if (rc == 0 && cmpro_exit_code == 0) {
		printk("COREMARK_PRO BENCHMARK COMPLETE\n");
	} else {
		printk("COREMARK_PRO BENCHMARK FAILED: perf rc=%d exit=%d\n", rc, cmpro_exit_code);
	}
	zvisor_bench_finish();
	return rc;
}
