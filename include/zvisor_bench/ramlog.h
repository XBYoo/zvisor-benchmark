/*
 * SPDX-FileCopyrightText: Copyright The Zephyr Project Contributors
 * SPDX-License-Identifier: Apache-2.0
 */

#ifndef ZVISOR_BENCH_RAMLOG_H_
#define ZVISOR_BENCH_RAMLOG_H_

#include <stdint.h>

#define ZVISOR_RAMLOG_MAGIC     0x5A524C47U /* "ZRLG" */
#define ZVISOR_RAMLOG_STAT_RUN  0x52554E20U /* "RUN " */
#define ZVISOR_RAMLOG_STAT_PASS 0x50415353U /* "PASS" */
#define ZVISOR_RAMLOG_STAT_FAIL 0x4641494CU /* "FAIL" */
#define ZVISOR_RAMLOG_STAT_TOUT 0x544F5554U /* "TOUT" */

struct zvisor_ramlog_hdr {
	uint32_t magic;
	uint32_t cap;
	uint32_t len;
	uint32_t overflow;
	uint32_t status;
	uint32_t seq;
	uint32_t current_el;
	uint32_t mpidr;
};

#endif /* ZVISOR_BENCH_RAMLOG_H_ */
