/*
 * SPDX-FileCopyrightText: Copyright The Zephyr Project Contributors
 * SPDX-License-Identifier: Apache-2.0
 */

#include <stdint.h>
#include <zephyr/kernel.h>

#define STRESS_ELEMS (64U * 1024U) /* 512 KiB per worker */

static uint64_t stress_a[2][STRESS_ELEMS] __aligned(64);
static uint64_t stress_b[2][STRESS_ELEMS] __aligned(64);
static volatile uint64_t stress_sink[2];

#if defined(CONFIG_ZVISOR_NEIGHBOR_STRESS) && defined(CONFIG_SMP)
static K_THREAD_STACK_DEFINE(stress1_stack, 4096);
static struct k_thread stress1_thread;
#endif

static ALWAYS_INLINE uint64_t psci_version_hvc(void)
{
	register uint64_t x0 __asm__("x0") = 0x84000000UL;

	__asm__ volatile("hvc #0" : "+r"(x0) : : "x1", "x2", "x3", "memory");
	return x0;
}

#if defined(CONFIG_ZVISOR_NEIGHBOR_STRESS)
static void stress_loop(uintptr_t idx)
{
	uint64_t acc = 0xdeadbeefcafebabeULL ^ (idx * 0x9e3779b97f4a7c15ULL);
	uint32_t round = 0U;

	for (size_t i = 0U; i < STRESS_ELEMS; i++) {
		stress_a[idx][i] = i + 1U + idx;
	}
	while (1) {
		for (size_t i = 0U; i < STRESS_ELEMS; i++) {
			acc = (acc * 6364136223846793005ULL) + stress_a[idx][i];
			stress_b[idx][i] = acc;
		}
		stress_sink[idx] = stress_b[idx][round % STRESS_ELEMS];
		if ((round & 3U) == 0U) {
			stress_sink[idx] ^= psci_version_hvc();
		}
		round++;
	}
}

#if defined(CONFIG_SMP)
static void stress1_entry(void *a, void *b, void *c)
{
	ARG_UNUSED(a);
	ARG_UNUSED(b);
	ARG_UNUSED(c);
	stress_loop(1U);
}
#endif
#endif

int main(void)
{
#if !defined(CONFIG_ZVISOR_NEIGHBOR_STRESS)
	k_sleep(K_FOREVER);
	return 0;
#else
#if defined(CONFIG_SMP)
	if (arch_num_cpus() >= 2U) {
		k_thread_create(&stress1_thread, stress1_stack,
				K_THREAD_STACK_SIZEOF(stress1_stack), stress1_entry, NULL, NULL,
				NULL, K_PRIO_PREEMPT(2), 0, K_NO_WAIT);
	}
#endif
	stress_loop(0U);
	return 0;
#endif
}
