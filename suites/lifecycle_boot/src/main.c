/*
 * SPDX-FileCopyrightText: Copyright The Zephyr Project Contributors
 * SPDX-License-Identifier: Apache-2.0
 *
 * Host-driven VM lifecycle & boot-time benchmark using only the public
 * <zephyr/zvisor/zvisor.h> API (CONFIG_ZVISOR_AUTO_START=n).
 */

#include <inttypes.h>
#include <stdlib.h>
#include <string.h>
#include <zephyr/cache.h>
#include <zephyr/devicetree.h>
#include <zephyr/kernel.h>
#include <zephyr/kernel/internal/mm.h>
#include <zephyr/sys/barrier.h>
#include <zephyr/sys/printk.h>
#include <zephyr/sys/util.h>
#include <zephyr/zvisor/zvisor.h>
#include <zvisor_bench/payload.h>

#define BOOT_MAGIC   0x5A424F54U /* "ZBOT" */
#define BOOT_ROUNDS  10U
#define WAIT_TIMEOUT K_SECONDS(5)

#define HOST_SHM_NODE DT_NODELABEL(host_vm0_bench_shm)
#define HOST_SHM_PHYS DT_REG_ADDR(HOST_SHM_NODE)
#define HOST_SHM_SIZE DT_REG_SIZE(HOST_SHM_NODE)

struct boot_beacon {
	uint32_t magic;
	uint32_t seq;
	uint64_t guest_ready_ticks;
};

static uint64_t s_create[BOOT_ROUNDS];
static uint64_t s_start_api[BOOT_ROUNDS];
static uint64_t s_start_to_main[BOOT_ROUNDS];
static uint64_t s_cold_boot[BOOT_ROUNDS];
static uint64_t s_stop[BOOT_ROUNDS];
static uint64_t s_reset[BOOT_ROUNDS];
static uint64_t s_warm_reboot[BOOT_ROUNDS];
static uint64_t s_destroy[BOOT_ROUNDS];

static void flush_beacon(void *addr)
{
#if defined(CONFIG_CACHE_MANAGEMENT)
	size_t line = CONFIG_DCACHE_LINE_SIZE;
	uintptr_t start = ROUND_DOWN((uintptr_t)addr, line);

	(void)sys_cache_data_flush_and_invd_range((void *)start, line * 2U);
#else
	ARG_UNUSED(addr);
#endif
}

static void invd_beacon(void *addr)
{
#if defined(CONFIG_CACHE_MANAGEMENT)
	size_t line = CONFIG_DCACHE_LINE_SIZE;
	uintptr_t start = ROUND_DOWN((uintptr_t)addr, line);

	(void)sys_cache_data_invd_range((void *)start, line * 2U);
#else
	ARG_UNUSED(addr);
#endif
}

static int wait_guest_ready(volatile struct boot_beacon *b, uint64_t *ready_ticks)
{
	k_timepoint_t dl = sys_timepoint_calc(WAIT_TIMEOUT);

	while (!sys_timepoint_expired(dl)) {
		invd_beacon((void *)b);
		barrier_dmem_fence_full();
		if (b->magic == BOOT_MAGIC) {
			*ready_ticks = b->guest_ready_ticks;
			return 0;
		}
		__asm__ volatile("yield" ::: "memory");
	}
	return -ETIMEDOUT;
}

static int cmp_u64(const void *a, const void *b)
{
	uint64_t va = *(const uint64_t *)a;
	uint64_t vb = *(const uint64_t *)b;

	return (va > vb) - (va < vb);
}

static void emit_stats(const char *name, uint64_t *arr, size_t count)
{
	uint64_t sum = 0U;

	for (size_t i = 0U; i < count; i++) {
		sum += arr[i];
	}
	qsort(arr, count, sizeof(arr[0]), cmp_u64);
	uint64_t mean_x100 = (sum * 100ULL) / count;

	printk("L,%s,%zu,%" PRIu64 ",%" PRIu64 ",%" PRIu64 ".%02" PRIu64 ",%" PRIu64 ",%" PRIu64 "\n",
	       name, count, arr[0], arr[count / 2U], mean_x100 / 100ULL, mean_x100 % 100ULL,
	       arr[(count * 99U) / 100U], arr[count - 1U]);
}

int main(void)
{
	const struct zvisor_vm *vm;
	uint8_t *mapped = NULL;
	volatile struct boot_beacon *beacon;
	int ret;

	zvisor_bench_emit_metadata(BOOT_ROUNDS, 0U);

	ret = zvisor_boot_status_get();
	if (ret != 0) {
		printk("LIFECYCLE_BOOT BENCHMARK FAILED: boot_status=%d\n", ret);
		return ret;
	}

	vm = zvisor_vm_get_by_id(0U);
	if (vm == NULL) {
		printk("LIFECYCLE_BOOT BENCHMARK FAILED: vm0 not found\n");
		return -ENODEV;
	}

	k_mem_map_phys_bare(&mapped, HOST_SHM_PHYS, HOST_SHM_SIZE,
			    K_MEM_CACHE_WB | K_MEM_PERM_RW);
	beacon = (volatile struct boot_beacon *)mapped;

	for (uint32_t i = 0U; i < BOOT_ROUNDS; i++) {
		uint64_t t0, t1, t2, t_ready = 0U;

		/* Clear beacon before cold boot */
		beacon->magic = 0U;
		beacon->seq = 0U;
		beacon->guest_ready_ticks = 0U;
		barrier_dmem_fence_full();
		flush_beacon((void *)beacon);

		/* 1. Cold boot: create -> start -> Guest main() */
		t0 = zvisor_bench_now_ticks();
		ret = zvisor_vm_create(vm);
		t1 = zvisor_bench_now_ticks();
		if (ret != 0) {
			printk("LIFECYCLE_BOOT BENCHMARK FAILED: create=%d iter=%u\n", ret, i);
			return ret;
		}
		s_create[i] = t1 - t0;

		ret = zvisor_vm_start(vm);
		t2 = zvisor_bench_now_ticks();
		if (ret != 0) {
			printk("LIFECYCLE_BOOT BENCHMARK FAILED: start=%d iter=%u\n", ret, i);
			return ret;
		}
		s_start_api[i] = t2 - t1;

		ret = wait_guest_ready(beacon, &t_ready);
		if (ret != 0) {
			printk("LIFECYCLE_BOOT BENCHMARK FAILED: cold wait=%d iter=%u\n", ret, i);
			return ret;
		}
		uint64_t t_obs = zvisor_bench_now_ticks();

		s_start_to_main[i] = (t_ready > t1) ? (t_ready - t1) : (t_obs - t1);
		s_cold_boot[i] = (t_ready > t0) ? (t_ready - t0) : (t_obs - t0);

		/* 2. Stop */
		t0 = zvisor_bench_now_ticks();
		ret = zvisor_vm_stop(vm);
		t1 = zvisor_bench_now_ticks();
		if (ret != 0) {
			printk("LIFECYCLE_BOOT BENCHMARK FAILED: stop=%d iter=%u\n", ret, i);
			return ret;
		}
		s_stop[i] = t1 - t0;

		/* 3. Warm reboot: reset -> start -> Guest main() */
		beacon->magic = 0U;
		beacon->guest_ready_ticks = 0U;
		barrier_dmem_fence_full();
		flush_beacon((void *)beacon);

		t0 = zvisor_bench_now_ticks();
		ret = zvisor_vm_reset(vm);
		t1 = zvisor_bench_now_ticks();
		if (ret != 0) {
			printk("LIFECYCLE_BOOT BENCHMARK FAILED: reset=%d iter=%u\n", ret, i);
			return ret;
		}
		s_reset[i] = t1 - t0;

		ret = zvisor_vm_start(vm);
		if (ret != 0) {
			printk("LIFECYCLE_BOOT BENCHMARK FAILED: warm start=%d iter=%u\n", ret, i);
			return ret;
		}
		ret = wait_guest_ready(beacon, &t_ready);
		if (ret != 0) {
			printk("LIFECYCLE_BOOT BENCHMARK FAILED: warm wait=%d iter=%u\n", ret, i);
			return ret;
		}
		t_obs = zvisor_bench_now_ticks();
		s_warm_reboot[i] = (t_ready > t0) ? (t_ready - t0) : (t_obs - t0);

		/* 4. Stop & destroy */
		ret = zvisor_vm_stop(vm);
		if (ret != 0) {
			printk("LIFECYCLE_BOOT BENCHMARK FAILED: stop2=%d iter=%u\n", ret, i);
			return ret;
		}
		t0 = zvisor_bench_now_ticks();
		ret = zvisor_vm_destroy(vm);
		t1 = zvisor_bench_now_ticks();
		if (ret != 0) {
			printk("LIFECYCLE_BOOT BENCHMARK FAILED: destroy=%d iter=%u\n", ret, i);
			return ret;
		}
		s_destroy[i] = t1 - t0;
	}

	emit_stats("lifecycle.vm_create", s_create, BOOT_ROUNDS);
	emit_stats("lifecycle.vm_start_api", s_start_api, BOOT_ROUNDS);
	emit_stats("lifecycle.start_to_main", s_start_to_main, BOOT_ROUNDS);
	emit_stats("lifecycle.cold_boot_to_main", s_cold_boot, BOOT_ROUNDS);
	emit_stats("lifecycle.vm_stop", s_stop, BOOT_ROUNDS);
	emit_stats("lifecycle.vm_reset", s_reset, BOOT_ROUNDS);
	emit_stats("lifecycle.warm_reboot_to_main", s_warm_reboot, BOOT_ROUNDS);
	emit_stats("lifecycle.vm_destroy", s_destroy, BOOT_ROUNDS);

	printk("LIFECYCLE_BOOT BENCHMARK COMPLETE\n");
	printk("ZVISOR BENCHMARK COMPLETE\n");
	return 0;
}
