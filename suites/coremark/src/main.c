/*
 * SPDX-FileCopyrightText: Copyright The Zephyr Project Contributors
 * SPDX-License-Identifier: Apache-2.0
 */

#include <zvisor_bench/host.h>

int main(void)
{
	static const char *const done_markers[] = {
		"COREMARK BENCHMARK COMPLETE",
	};
	const struct zvisor_bench_host_cfg cfg = {
		.done_markers = done_markers,
		.done_marker_count = 1U,
		.pass_substr = "Correct operation validated.",
		.timeout_ms = 120000,
	};

	return zvisor_bench_host_run(&cfg);
}
