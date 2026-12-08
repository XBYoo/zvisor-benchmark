/*
 * SPDX-FileCopyrightText: Copyright The Zephyr Project Contributors
 * SPDX-License-Identifier: Apache-2.0
 */

#include <zephyr/init.h>
#include <zephyr/kernel.h>
#include <zvisor_bench/payload.h>

static int emit_bench_metadata(void)
{
	zvisor_bench_emit_metadata(CONFIG_KERNEL_BENCH_NUM_SAMPLES, CONFIG_ZTEST_BENCHMARK_WARMUP);
	return 0;
}

SYS_INIT(emit_bench_metadata, APPLICATION, 0);
