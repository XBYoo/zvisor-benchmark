/*
 * SPDX-FileCopyrightText: Copyright The Zephyr Project Contributors
 * SPDX-License-Identifier: Apache-2.0
 */

#include <zvisor_bench/shm_console.h>

#include <string.h>
#include <zephyr/arch/cpu.h>
#include <zephyr/cache.h>
#include <zephyr/devicetree.h>
#include <zephyr/init.h>
#include <zephyr/kernel.h>
#include <zephyr/spinlock.h>
#include <zephyr/sys/barrier.h>
#include <zephyr/sys/libc-hooks.h>
#include <zephyr/sys/printk-hooks.h>
#include <zephyr/sys/util.h>

#if defined(CONFIG_ARM_MMU)
#include <zephyr/kernel/internal/mm.h>
#endif

#if !DT_HAS_ALIAS(bench_shm)
#error "CONFIG_ZVISOR_BENCH_GUEST_SHM_CONSOLE requires devicetree alias 'bench-shm'"
#endif

#define BENCH_SHM_NODE DT_ALIAS(bench_shm)
#define BENCH_SHM_PHYS DT_REG_ADDR(BENCH_SHM_NODE)
#define BENCH_SHM_SIZE DT_REG_SIZE(BENCH_SHM_NODE)

static struct k_spinlock shm_lock;
static volatile struct zvisor_bench_shm_hdr *shm_hdr;
static char *shm_buf;
static uint32_t shm_cap;
static uint32_t shm_flushed_len;

static void flush_range_safe(void *addr, size_t size)
{
#if defined(CONFIG_CACHE_MANAGEMENT)
	if (size > 0U) {
		size_t line = CONFIG_DCACHE_LINE_SIZE;
		uintptr_t start = ROUND_DOWN((uintptr_t)addr, line);
		uintptr_t end = ROUND_UP((uintptr_t)addr + size, line);

		(void)sys_cache_data_flush_range((void *)start, end - start);
	}
#else
	ARG_UNUSED(addr);
	ARG_UNUSED(size);
#endif
}

static void flush_pending_locked(void)
{
	uint32_t cur_len;

	if (shm_hdr == NULL || shm_buf == NULL) {
		return;
	}
	cur_len = shm_hdr->len;
	if (cur_len > shm_flushed_len) {
		flush_range_safe(shm_buf + shm_flushed_len, cur_len - shm_flushed_len);
		shm_flushed_len = cur_len;
	}
	barrier_dmem_fence_full();
	flush_range_safe((void *)shm_hdr, sizeof(*shm_hdr));
}

static int shm_char_out(int c)
{
	k_spinlock_key_t key = k_spin_lock(&shm_lock);

	if (shm_hdr != NULL && shm_buf != NULL) {
		uint32_t len = shm_hdr->len;

		shm_hdr->cpu_mask |= (uint32_t)BIT(arch_curr_cpu()->id);
		if (c != '\r') {
			if (len < shm_cap - 1U) {
				shm_buf[len++] = (char)c;
				shm_buf[len] = '\0';
				shm_hdr->len = len;
			} else {
				shm_hdr->overflow = 1U;
			}
			shm_hdr->seq++;
			if (c == '\n') {
				flush_pending_locked();
			}
		}
	}

	k_spin_unlock(&shm_lock, key);
	return c;
}

void zvisor_bench_shm_flush(void)
{
	k_spinlock_key_t key = k_spin_lock(&shm_lock);

	flush_pending_locked();
	k_spin_unlock(&shm_lock, key);
}

void zvisor_bench_shm_mark_done(void)
{
	k_spinlock_key_t key = k_spin_lock(&shm_lock);

	if (shm_hdr != NULL) {
		flush_pending_locked();
		shm_hdr->done = 1U;
		barrier_dmem_fence_full();
		flush_range_safe((void *)shm_hdr, sizeof(*shm_hdr));
	}
	k_spin_unlock(&shm_lock, key);
}

static int bench_guest_shm_init(void)
{
	uint8_t *base;

	if (BENCH_SHM_SIZE <= ZVISOR_BENCH_SHM_HDR_SIZE + 64U) {
		return -ENOSPC;
	}

#if defined(CONFIG_ARM_MMU)
	k_mem_map_phys_bare(&base, BENCH_SHM_PHYS, BENCH_SHM_SIZE,
			    K_MEM_CACHE_WB | K_MEM_PERM_RW);
#else
	base = (uint8_t *)(uintptr_t)BENCH_SHM_PHYS;
#endif

	memset(base, 0, ZVISOR_BENCH_SHM_HDR_SIZE + 16U);
	shm_hdr = (volatile struct zvisor_bench_shm_hdr *)base;
	shm_buf = (char *)(base + ZVISOR_BENCH_SHM_HDR_SIZE);
	shm_cap = (uint32_t)(BENCH_SHM_SIZE - ZVISOR_BENCH_SHM_HDR_SIZE);
	shm_flushed_len = 0U;

	shm_hdr->version = ZVISOR_BENCH_SHM_VERSION;
	shm_hdr->cap = shm_cap;
	shm_hdr->len = 0U;
	shm_hdr->overflow = 0U;
	shm_hdr->done = 0U;
	shm_hdr->cpu_mask = (uint32_t)BIT(arch_curr_cpu()->id);
	shm_hdr->seq = 1U;
	shm_buf[0] = '\0';
	barrier_dmem_fence_full();
	shm_hdr->magic = ZVISOR_BENCH_SHM_MAGIC;
	barrier_dmem_fence_full();
	flush_range_safe((void *)shm_hdr, ZVISOR_BENCH_SHM_HDR_SIZE + 64U);

	__printk_hook_install(shm_char_out);
#if defined(CONFIG_STDOUT_CONSOLE)
	__stdout_hook_install(shm_char_out);
#endif
	return 0;
}

SYS_INIT(bench_guest_shm_init, POST_KERNEL, 0);
