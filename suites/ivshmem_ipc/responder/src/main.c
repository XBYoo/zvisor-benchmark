/*
 * SPDX-FileCopyrightText: Copyright The Zephyr Project Contributors
 * SPDX-License-Identifier: Apache-2.0
 */

#include <stdint.h>
#include <zephyr/devicetree.h>
#include <zephyr/irq.h>
#include <zephyr/kernel.h>
#include <zephyr/kernel/internal/mm.h>
#include <zephyr/sys/barrier.h>
#include <zephyr/sys/device_mmio.h>
#include <zephyr/sys/sys_io.h>

#include "ipc_proto.h"

#define IVSHMEM_NODE     DT_COMPAT_GET_ANY_STATUS_OKAY(qemu_ivshmem_flat)
#define IVSHMEM_MMR_PHYS DT_REG_ADDR_BY_NAME(IVSHMEM_NODE, mmr)
#define IVSHMEM_MMR_SIZE DT_REG_SIZE_BY_NAME(IVSHMEM_NODE, mmr)
#define IVSHMEM_SHM_PHYS DT_REG_ADDR_BY_NAME(IVSHMEM_NODE, shmem)
#define IVSHMEM_SHM_SIZE DT_REG_SIZE_BY_NAME(IVSHMEM_NODE, shmem)
#define IVSHMEM_IRQ      DT_IRQN(IVSHMEM_NODE)
#define IVSHMEM_PRIO     DT_IRQ(IVSHMEM_NODE, priority)
#define IVSHMEM_FLAGS    DT_IRQ(IVSHMEM_NODE, flags)

static K_SEM_DEFINE(doorbell_sem, 0, 16);
static mm_reg_t mmr_va;

static void ivshmem_isr(const void *arg)
{
	ARG_UNUSED(arg);
	k_sem_give(&doorbell_sem);
}

static ALWAYS_INLINE void ring_doorbell(uint16_t peer_id, uint16_t vector)
{
	sys_write32(((uint32_t)peer_id << 16) | (uint32_t)vector, mmr_va + IVSHMEM_REG_DOORBELL);
}

int main(void)
{
	uint8_t *shm_va = NULL;
	volatile struct ipc_shm_layout *shm;
	uint32_t last_seq = 0U;

	device_map(&mmr_va, IVSHMEM_MMR_PHYS, IVSHMEM_MMR_SIZE, K_MEM_CACHE_NONE);
	k_mem_map_phys_bare(&shm_va, IVSHMEM_SHM_PHYS, IVSHMEM_SHM_SIZE,
			    K_MEM_CACHE_WB | K_MEM_PERM_RW);
	shm = (volatile struct ipc_shm_layout *)shm_va;

	IRQ_CONNECT(IVSHMEM_IRQ, IVSHMEM_PRIO, ivshmem_isr, NULL, IVSHMEM_FLAGS);
	irq_enable(IVSHMEM_IRQ);
	sys_write32(1U, mmr_va + IVSHMEM_REG_INTMASK);

	while (shm->vm0_ready != IPC_MAGIC) {
		k_msleep(1);
	}
	shm->vm1_ready = IPC_MAGIC;
	barrier_dmem_fence_full();

	/* Phase 1: Spin-poll ping-pong until phase changes to DOORBELL */
	while (1) {
		uint32_t seq = shm->req_seq;

		if (seq != last_seq) {
			barrier_dmem_fence_full();
			uint32_t phase = shm->phase;

			last_seq = seq;
			shm->ack_seq = seq;
			barrier_dmem_fence_full();
			if (phase != IPC_PHASE_POLL) {
				break;
			}
		}
		__asm__ volatile("yield" ::: "memory");
	}

	/* Phase 2 & 3: Interrupt-driven doorbell responder */
	while (1) {
		(void)k_sem_take(&doorbell_sem, K_FOREVER);
		barrier_dmem_fence_full();
		uint32_t seq = shm->req_seq;

		if (seq == last_seq) {
			continue;
		}
		uint32_t phase = shm->phase;

		last_seq = seq;
		if (phase == IPC_PHASE_DONE) {
			break;
		}
		if (phase == IPC_PHASE_COPY) {
			shm->ack_sum = ipc_checksum_u64(shm->buf, shm->payload_len);
		}
		barrier_dmem_fence_full();
		shm->ack_seq = seq;
		barrier_dmem_fence_full();
		ring_doorbell(0U, 0U);
	}

	k_sleep(K_FOREVER);
	return 0;
}
