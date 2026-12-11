/*
 * SPDX-FileCopyrightText: Copyright The Zephyr Project Contributors
 * SPDX-License-Identifier: Apache-2.0
 */

#include <inttypes.h>
#include <stdlib.h>
#include <string.h>
#include <zephyr/devicetree.h>
#include <zephyr/irq.h>
#include <zephyr/kernel.h>
#include <zephyr/kernel/internal/mm.h>
#include <zephyr/sys/barrier.h>
#include <zephyr/sys/device_mmio.h>
#include <zephyr/sys/printk.h>
#include <zephyr/sys/sys_io.h>
#include <zvisor_bench/payload.h>

#include "ipc_proto.h"

#define IVSHMEM_NODE      DT_COMPAT_GET_ANY_STATUS_OKAY(qemu_ivshmem_flat)
#define IVSHMEM_MMR_PHYS  DT_REG_ADDR_BY_NAME(IVSHMEM_NODE, mmr)
#define IVSHMEM_MMR_SIZE  DT_REG_SIZE_BY_NAME(IVSHMEM_NODE, mmr)
#define IVSHMEM_SHM_PHYS  DT_REG_ADDR_BY_NAME(IVSHMEM_NODE, shmem)
#define IVSHMEM_SHM_SIZE  DT_REG_SIZE_BY_NAME(IVSHMEM_NODE, shmem)
#define IVSHMEM_IRQ       DT_IRQN(IVSHMEM_NODE)
#define IVSHMEM_PRIO      DT_IRQ(IVSHMEM_NODE, priority)
#define IVSHMEM_FLAGS     DT_IRQ(IVSHMEM_NODE, flags)

#define POLL_WARMUP     100U
#define POLL_SAMPLES    1000U
#define DB_WARMUP       50U
#define DB_SAMPLES      500U
#define COPY_ROUNDS     200U

static K_SEM_DEFINE(doorbell_sem, 0, 16);
static mm_reg_t mmr_va;
static uint64_t sample_buf[POLL_SAMPLES];
static uint8_t local_tx[IPC_BUF_SIZE] __aligned(64);

static void ivshmem_isr(const void *arg)
{
	ARG_UNUSED(arg);
	k_sem_give(&doorbell_sem);
}

static ALWAYS_INLINE void ring_doorbell(uint16_t peer_id, uint16_t vector)
{
	sys_write32(((uint32_t)peer_id << 16) | (uint32_t)vector, mmr_va + IVSHMEM_REG_DOORBELL);
}

static int cmp_u64(const void *a, const void *b)
{
	uint64_t va = *(const uint64_t *)a;
	uint64_t vb = *(const uint64_t *)b;

	return (va > vb) - (va < vb);
}

static void emit_lat_stats(const char *name, size_t count)
{
	uint64_t sum = 0U;

	for (size_t i = 0U; i < count; i++) {
		sum += sample_buf[i];
	}
	qsort(sample_buf, count, sizeof(sample_buf[0]), cmp_u64);
	uint64_t mean_x100 = (sum * 100ULL) / count;

	printk("IPC_L,%s,%zu,%" PRIu64 ",%" PRIu64 ",%" PRIu64 ".%02" PRIu64 ",%" PRIu64 ",%" PRIu64
	       "\n",
	       name, count, sample_buf[0], sample_buf[count / 2U], mean_x100 / 100ULL,
	       mean_x100 % 100ULL, sample_buf[(count * 99U) / 100U], sample_buf[count - 1U]);
}

int main(void)
{
	uint8_t *shm_va = NULL;
	volatile struct ipc_shm_layout *shm;
	uint32_t seq = 0U;

	zvisor_bench_emit_metadata(DB_SAMPLES, POLL_SAMPLES);

	device_map(&mmr_va, IVSHMEM_MMR_PHYS, IVSHMEM_MMR_SIZE, K_MEM_CACHE_NONE);
	k_mem_map_phys_bare(&shm_va, IVSHMEM_SHM_PHYS, IVSHMEM_SHM_SIZE,
			    K_MEM_CACHE_WB | K_MEM_PERM_RW);
	shm = (volatile struct ipc_shm_layout *)shm_va;

	IRQ_CONNECT(IVSHMEM_IRQ, IVSHMEM_PRIO, ivshmem_isr, NULL, IVSHMEM_FLAGS);
	irq_enable(IVSHMEM_IRQ);
	sys_write32(1U, mmr_va + IVSHMEM_REG_INTMASK);

	shm->phase = IPC_PHASE_POLL;
	shm->req_seq = 0U;
	shm->ack_seq = 0U;
	barrier_dmem_fence_full();
	shm->vm0_ready = IPC_MAGIC;
	barrier_dmem_fence_full();

	k_timepoint_t deadline = sys_timepoint_calc(K_SECONDS(10));

	while (shm->vm1_ready != IPC_MAGIC) {
		if (sys_timepoint_expired(deadline)) {
			printk("IVSHMEM_IPC BENCHMARK FAILED: peer vm1 timeout\n");
			zvisor_bench_finish();
			return 1;
		}
		k_msleep(2);
	}

	/* Phase 1: Lock-free shared-memory polling ping-pong (zero VMExit baseline) */
	for (uint32_t i = 0U; i < POLL_WARMUP + POLL_SAMPLES; i++) {
		seq++;
		uint64_t t0 = zvisor_bench_now_ticks();

		shm->req_seq = seq;
		barrier_dmem_fence_full();
		while (shm->ack_seq != seq) {
			__asm__ volatile("yield" ::: "memory");
		}
		barrier_dmem_fence_full();
		uint64_t dt = zvisor_bench_now_ticks() - t0;

		if (i >= POLL_WARMUP) {
			sample_buf[i - POLL_WARMUP] = dt;
		}
	}
	emit_lat_stats("ipc.shm_poll_rtt", POLL_SAMPLES);

	/* Switch peer to Phase 2: Interrupt-driven virtual SPI doorbell ping-pong */
	shm->phase = IPC_PHASE_DOORBELL;
	barrier_dmem_fence_full();
	seq++;
	shm->req_seq = seq;
	barrier_dmem_fence_full();
	while (shm->ack_seq != seq) {
		__asm__ volatile("yield" ::: "memory");
	}
	k_sem_reset(&doorbell_sem);

	for (uint32_t i = 0U; i < DB_WARMUP + DB_SAMPLES; i++) {
		seq++;
		uint64_t t0 = zvisor_bench_now_ticks();

		shm->req_seq = seq;
		barrier_dmem_fence_full();
		ring_doorbell(1U, 0U);
		if (k_sem_take(&doorbell_sem, K_SECONDS(5)) != 0) {
			printk("IVSHMEM_IPC BENCHMARK FAILED: doorbell timeout at %u\n", i);
			zvisor_bench_finish();
			return 1;
		}
		barrier_dmem_fence_full();
		if (shm->ack_seq != seq) {
			printk("IVSHMEM_IPC BENCHMARK FAILED: bad ack %u != %u\n", shm->ack_seq,
			       seq);
			zvisor_bench_finish();
			return 1;
		}
		uint64_t dt = zvisor_bench_now_ticks() - t0;

		if (i >= DB_WARMUP) {
			sample_buf[i - DB_WARMUP] = dt;
		}
	}
	emit_lat_stats("ipc.doorbell_rtt", DB_SAMPLES);

	/* Phase 3: Payload copy + doorbell throughput across 64B, 1KB, 4KB, 16KB */
	for (uint32_t i = 0U; i < IPC_BUF_SIZE; i++) {
		local_tx[i] = (uint8_t)((i * 131U) ^ 0x5AU);
	}
	shm->phase = IPC_PHASE_COPY;
	barrier_dmem_fence_full();

	static const uint32_t sizes[] = {64U, 1024U, 4096U, 16384U};
	static const char *const names[] = {"ipc.copy_64b", "ipc.copy_1k", "ipc.copy_4k",
					    "ipc.copy_16k"};

	for (size_t s = 0U; s < ARRAY_SIZE(sizes); s++) {
		uint32_t sz = sizes[s];
		uint32_t expected_sum = ipc_checksum_u64(local_tx, sz);

		shm->payload_len = sz;
		barrier_dmem_fence_full();

		uint64_t t0 = zvisor_bench_now_ticks();

		for (uint32_t r = 0U; r < COPY_ROUNDS; r++) {
			memcpy((void *)shm->buf, local_tx, sz);
			seq++;
			shm->req_sum = expected_sum;
			barrier_dmem_fence_full();
			shm->req_seq = seq;
			barrier_dmem_fence_full();
			ring_doorbell(1U, 0U);
			if (k_sem_take(&doorbell_sem, K_SECONDS(5)) != 0) {
				printk("IVSHMEM_IPC BENCHMARK FAILED: copy timeout sz=%u\n", sz);
				zvisor_bench_finish();
				return 1;
			}
			barrier_dmem_fence_full();
			if (shm->ack_seq != seq || shm->ack_sum != expected_sum) {
				printk("IVSHMEM_IPC BENCHMARK FAILED: sum mismatch sz=%u\n", sz);
				zvisor_bench_finish();
				return 1;
			}
		}
		uint64_t dt = zvisor_bench_now_ticks() - t0;

		printk("IPC_T,%s,bytes,%" PRIu64 ",%" PRIu64 "\n", names[s], dt,
		       (uint64_t)COPY_ROUNDS * (uint64_t)sz);
	}

	shm->phase = IPC_PHASE_DONE;
	seq++;
	shm->req_seq = seq;
	barrier_dmem_fence_full();
	ring_doorbell(1U, 0U);

	printk("IVSHMEM_IPC BENCHMARK COMPLETE\n");
	zvisor_bench_finish();
	return 0;
}
