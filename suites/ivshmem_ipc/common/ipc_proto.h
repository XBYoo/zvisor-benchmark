/*
 * SPDX-FileCopyrightText: Copyright The Zephyr Project Contributors
 * SPDX-License-Identifier: Apache-2.0
 */

#ifndef ZVISOR_BENCH_IVSHMEM_IPC_PROTO_H_
#define ZVISOR_BENCH_IVSHMEM_IPC_PROTO_H_

#include <stdint.h>

#define IPC_MAGIC            0x5A495043U /* "ZIPC" */
#define IPC_PHASE_POLL       1U
#define IPC_PHASE_DOORBELL   2U
#define IPC_PHASE_COPY       3U
#define IPC_PHASE_DONE       4U

#define IVSHMEM_REG_INTMASK   0x00U
#define IVSHMEM_REG_INTSTATUS 0x04U
#define IVSHMEM_REG_IVPOS     0x08U
#define IVSHMEM_REG_DOORBELL  0x0cU

#define IPC_BUF_SIZE 16384U

struct ipc_shm_layout {
	uint32_t vm0_ready;
	uint32_t vm1_ready;
	uint32_t phase;
	uint32_t payload_len;
	uint32_t pad0[12]; /* cacheline 0 (64B) */

	uint32_t req_seq;
	uint32_t req_sum;
	uint32_t pad1[14]; /* cacheline 1 (64B) */

	uint32_t ack_seq;
	uint32_t ack_sum;
	uint32_t pad2[14]; /* cacheline 2 (64B) */

	uint32_t pad3[16]; /* cacheline 3 (64B) -> offset 256 */

	uint8_t buf[IPC_BUF_SIZE];
};

static inline uint32_t ipc_checksum_u64(const volatile uint8_t *buf, uint32_t len)
{
	const volatile uint64_t *p = (const volatile uint64_t *)buf;
	uint32_t n = len / sizeof(uint64_t);
	uint64_t acc = 0U;

	for (uint32_t i = 0U; i < n; i++) {
		acc ^= p[i];
	}
	return (uint32_t)(acc ^ (acc >> 32));
}

#endif /* ZVISOR_BENCH_IVSHMEM_IPC_PROTO_H_ */
