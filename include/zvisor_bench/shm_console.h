/*
 * SPDX-FileCopyrightText: Copyright The Zephyr Project Contributors
 * SPDX-License-Identifier: Apache-2.0
 */

#ifndef ZVISOR_BENCH_SHM_CONSOLE_H_
#define ZVISOR_BENCH_SHM_CONSOLE_H_

#include <stdint.h>

#define ZVISOR_BENCH_SHM_MAGIC    0x5A425348U /* "ZBSH" */
#define ZVISOR_BENCH_SHM_VERSION  1U
#define ZVISOR_BENCH_SHM_HDR_SIZE 64U

struct zvisor_bench_shm_hdr {
	uint32_t magic;
	uint32_t version;
	uint32_t cap;
	uint32_t len;
	uint32_t overflow;
	uint32_t done;
	uint32_t cpu_mask;
	uint32_t seq;
	uint32_t reserved[8];
};

_Static_assert(sizeof(struct zvisor_bench_shm_hdr) == ZVISOR_BENCH_SHM_HDR_SIZE,
	       "zvisor_bench_shm_hdr must be 64-byte cacheline aligned");

#ifdef __cplusplus
extern "C" {
#endif

/**
 * @brief Flush pending Guest shared-memory console output to DRAM.
 */
void zvisor_bench_shm_flush(void);

/**
 * @brief Mark Guest benchmark output complete and flush to DRAM.
 */
void zvisor_bench_shm_mark_done(void);

#ifdef __cplusplus
}
#endif

#endif /* ZVISOR_BENCH_SHM_CONSOLE_H_ */
