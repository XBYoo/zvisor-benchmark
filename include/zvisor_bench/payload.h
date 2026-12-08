/*
 * SPDX-FileCopyrightText: Copyright The Zephyr Project Contributors
 * SPDX-License-Identifier: Apache-2.0
 */

#ifndef ZVISOR_BENCH_PAYLOAD_H_
#define ZVISOR_BENCH_PAYLOAD_H_

#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

void zvisor_bench_emit_metadata(uint32_t param0, uint32_t param1);

static inline uint64_t zvisor_bench_now_ticks(void)
{
	uint64_t v;

	__asm__ volatile("isb\n\tmrs %0, cntvct_el0" : "=r"(v)::"memory");
	return v;
}

void zvisor_bench_finish(void);

#ifdef __cplusplus
}
#endif

#endif /* ZVISOR_BENCH_PAYLOAD_H_ */
