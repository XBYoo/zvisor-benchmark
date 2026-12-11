/*
 * SPDX-FileCopyrightText: Copyright The Zephyr Project Contributors
 * SPDX-License-Identifier: Apache-2.0
 */

#include <stdint.h>
#include <zephyr/cache.h>
#include <zephyr/devicetree.h>
#include <zephyr/kernel.h>
#include <zephyr/kernel/internal/mm.h>
#include <zephyr/sys/barrier.h>
#include <zephyr/sys/util.h>
#include <zvisor_bench/payload.h>

#define BOOT_MAGIC     0x5A424F54U /* "ZBOT" */
#define BENCH_SHM_NODE DT_ALIAS(bench_shm)
#define BENCH_SHM_PHYS DT_REG_ADDR(BENCH_SHM_NODE)
#define BENCH_SHM_SIZE DT_REG_SIZE(BENCH_SHM_NODE)

struct boot_beacon {
	uint32_t magic;
	uint32_t seq;
	uint64_t guest_ready_ticks;
};

int main(void)
{
	uint64_t t_ready = zvisor_bench_now_ticks();
	uint8_t *base = NULL;
	volatile struct boot_beacon *b;

	k_mem_map_phys_bare(&base, BENCH_SHM_PHYS, BENCH_SHM_SIZE,
			    K_MEM_CACHE_WB | K_MEM_PERM_RW);
	b = (volatile struct boot_beacon *)base;

	b->guest_ready_ticks = t_ready;
	b->seq++;
	barrier_dmem_fence_full();
	b->magic = BOOT_MAGIC;
	barrier_dmem_fence_full();
#if defined(CONFIG_CACHE_MANAGEMENT)
	size_t line = CONFIG_DCACHE_LINE_SIZE;

	(void)sys_cache_data_flush_range((void *)ROUND_DOWN((uintptr_t)b, line), line * 2U);
#endif
	k_sleep(K_FOREVER);
	return 0;
}
