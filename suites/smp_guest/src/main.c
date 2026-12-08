/*
 * SPDX-FileCopyrightText: Copyright The Zephyr Project Contributors
 * SPDX-License-Identifier: Apache-2.0
 */

#include <zvisor_bench/host.h>

int main(void)
{
	static const char *const done_markers[] = {
		"SMP_GUEST BENCHMARK COMPLETE",
		"SMP_GUEST BENCHMARK FAILED",
	};
	const struct zvisor_bench_host_cfg cfg = {
		.done_markers = done_markers,
		.done_marker_count = 2U,
		.pass_substr = "SMP_GUEST BENCHMARK COMPLETE",
		.timeout_ms = 180000,
	};

	return zvisor_bench_host_run(&cfg);
}
