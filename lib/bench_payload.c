/*
 * SPDX-FileCopyrightText: Copyright The Zephyr Project Contributors
 * SPDX-License-Identifier: Apache-2.0
 */

#include <zvisor_bench/payload.h>
#include <zvisor_bench/shm_console.h>

#include <inttypes.h>
#include <zephyr/kernel.h>
#include <zephyr/arch/arm64/lib_helpers.h>
#include <zephyr/sys/printk.h>

void zvisor_bench_emit_metadata(uint32_t param0, uint32_t param1)
{
	uint64_t mpidr = read_mpidr_el1() & 0xffffffULL;
	uint64_t el = read_currentel() >> 2;
	uint64_t freq = read_cntfrq_el0();

	printk("B,1,%" PRIu64 ",%" PRIu64 ",%" PRIu64 ",%" PRIu32 ",%" PRIu32 ",%d\n", freq, mpidr,
	       el, param0, param1, CONFIG_MP_MAX_NUM_CPUS);
}

void zvisor_bench_finish(void)
{
#if defined(CONFIG_ZVISOR_BENCH_GUEST_SHM_CONSOLE)
	zvisor_bench_shm_mark_done();
#endif
}
