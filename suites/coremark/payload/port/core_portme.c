/*
 * SPDX-FileCopyrightText: Copyright The Zephyr Project Contributors
 * SPDX-License-Identifier: Apache-2.0
 */

#include "coremark.h"

#include <stdarg.h>
#include <zephyr/kernel.h>
#include <zephyr/sys/printk.h>
#include <zvisor_bench/payload.h>

#ifndef ITERATIONS
#define ITERATIONS 0
#endif

#if VALIDATION_RUN
volatile ee_s32 seed1_volatile = 0x3415;
volatile ee_s32 seed2_volatile = 0x3415;
volatile ee_s32 seed3_volatile = 0x66;
#endif
#if PERFORMANCE_RUN
volatile ee_s32 seed1_volatile = 0x0;
volatile ee_s32 seed2_volatile = 0x0;
volatile ee_s32 seed3_volatile = 0x66;
#endif
#if PROFILE_RUN
volatile ee_s32 seed1_volatile = 0x8;
volatile ee_s32 seed2_volatile = 0x8;
volatile ee_s32 seed3_volatile = 0x8;
#endif

volatile ee_s32 seed4_volatile = ITERATIONS;
volatile ee_s32 seed5_volatile = 0;

ee_u32 default_num_contexts = 1U;

static CORE_TICKS start_time_val;
static CORE_TICKS stop_time_val;

int ee_printf(const char *fmt, ...)
{
	va_list args;

	va_start(args, fmt);
	vprintk(fmt, args);
	va_end(args);
	return 0;
}

void start_time(void)
{
	start_time_val = k_cycle_get_64();
}

void stop_time(void)
{
	stop_time_val = k_cycle_get_64();
}

CORE_TICKS get_time(void)
{
	return stop_time_val - start_time_val;
}

secs_ret time_in_secs(CORE_TICKS ticks)
{
	return (secs_ret)ticks / (secs_ret)sys_clock_hw_cycles_per_sec();
}

void portable_init(core_portable *p, int *argc, char *argv[])
{
	ARG_UNUSED(argc);
	ARG_UNUSED(argv);

	zvisor_bench_emit_metadata((uint32_t)seed4_volatile, (uint32_t)TOTAL_DATA_SIZE);

	if (sizeof(ee_ptr_int) != sizeof(ee_u8 *)) {
		ee_printf("ERROR! Please define ee_ptr_int to a pointer-sized type!\n");
	}
	if (sizeof(ee_u32) != 4U) {
		ee_printf("ERROR! Please define ee_u32 to a 32-bit unsigned type!\n");
	}
	p->portable_id = 1U;
}

void portable_fini(core_portable *p)
{
	p->portable_id = 0U;
	printk("COREMARK BENCHMARK COMPLETE\n");
	zvisor_bench_finish();
}
