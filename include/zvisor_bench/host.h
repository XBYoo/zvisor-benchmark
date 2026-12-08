/*
 * SPDX-FileCopyrightText: Copyright The Zephyr Project Contributors
 * SPDX-License-Identifier: Apache-2.0
 */

#ifndef ZVISOR_BENCH_HOST_H_
#define ZVISOR_BENCH_HOST_H_

#include <stddef.h>
#include <stdint.h>

struct zvisor_bench_host_cfg {
	const char *const *done_markers;
	size_t done_marker_count;
	const char *pass_substr;
	int32_t timeout_ms;
};

#ifdef __cplusplus
extern "C" {
#endif

int zvisor_bench_host_run(const struct zvisor_bench_host_cfg *cfg);

#ifdef __cplusplus
}
#endif

#endif /* ZVISOR_BENCH_HOST_H_ */
