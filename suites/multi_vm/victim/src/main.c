/*
 * SPDX-FileCopyrightText: Copyright The Zephyr Project Contributors
 * SPDX-License-Identifier: Apache-2.0
 */

#include <inttypes.h>
#include <zephyr/arch/arm64/lib_helpers.h>
#include <zephyr/kernel.h>
#include <zephyr/sys/printk.h>
#include <zvisor_bench/payload.h>

#define MEM_ELEMS   (128U * 1024U) /* 1 MiB */
#define PAD_ELEMS   (7U * 4096U / sizeof(uint64_t))
#define ALU_ITERS   25000000U
#define MEM_PASSES  40U
#define SCHED_ITERS 40000U

static uint64_t mem_pool[2U * MEM_ELEMS + PAD_ELEMS] __aligned(4096);
static uint64_t *const buf_src = &mem_pool[0];
static uint64_t *const buf_dst = &mem_pool[MEM_ELEMS + PAD_ELEMS];
static volatile uint64_t sink;

static K_SEM_DEFINE(ping_sem, 0, 1);
static K_SEM_DEFINE(pong_sem, 0, 1);
static K_THREAD_STACK_DEFINE(worker_stack, 4096);
static struct k_thread worker_thread;

static void worker_entry(void *a, void *b, void *c)
{
	ARG_UNUSED(a);
	ARG_UNUSED(b);
	ARG_UNUSED(c);

	for (uint32_t i = 0U; i < SCHED_ITERS; i++) {
		k_sem_take(&ping_sem, K_FOREVER);
		k_sem_give(&pong_sem);
	}
}

int main(void)
{
	zvisor_bench_emit_metadata(ALU_ITERS, SCHED_ITERS);

	/* Give neighbor VM a short startup window so stress is active during all measurements */
	k_sleep(K_MSEC(150));

	/* 1. Compute throughput (deterministic ALU/CRC-like loop) */
	uint64_t acc = 0x123456789abcdef0ULL;
	uint64_t t0 = zvisor_bench_now_ticks();

	for (uint32_t i = 0U; i < ALU_ITERS; i++) {
		acc = (acc * 6364136223846793005ULL) + 1442695040888963407ULL;
		acc ^= (acc >> 17);
	}
	uint64_t dt_alu = zvisor_bench_now_ticks() - t0;

	sink = acc;
	printk("MV,vm0.alu_compute,ops,%" PRIu64 ",%" PRIu64 "\n", dt_alu, (uint64_t)ALU_ITERS);

	/* 2. Memory streaming copy (1 MiB x 40 passes = 80 MiB moved) */
	for (size_t i = 0U; i < MEM_ELEMS; i++) {
		buf_src[i] = i * 5U + 1U;
	}
	t0 = zvisor_bench_now_ticks();
	for (uint32_t p = 0U; p < MEM_PASSES; p++) {
		for (size_t i = 0U; i < MEM_ELEMS; i++) {
			buf_dst[i] = buf_src[i];
		}
		sink = buf_dst[p % MEM_ELEMS];
	}
	uint64_t dt_mem = zvisor_bench_now_ticks() - t0;

	printk("MV,vm0.mem_stream_1m,bytes,%" PRIu64 ",%" PRIu64 "\n", dt_mem,
	       (uint64_t)MEM_PASSES * (uint64_t)MEM_ELEMS * sizeof(uint64_t) * 2ULL);

	/* 3. RTOS preemptive scheduling ping-pong */
	k_thread_create(&worker_thread, worker_stack, K_THREAD_STACK_SIZEOF(worker_stack),
			worker_entry, NULL, NULL, NULL, K_PRIO_PREEMPT(1), 0, K_NO_WAIT);
	t0 = zvisor_bench_now_ticks();
	for (uint32_t i = 0U; i < SCHED_ITERS; i++) {
		k_sem_give(&ping_sem);
		k_sem_take(&pong_sem, K_FOREVER);
	}
	uint64_t dt_sched = zvisor_bench_now_ticks() - t0;

	k_thread_join(&worker_thread, K_FOREVER);
	printk("MV,vm0.rtos_preempt_pingpong,ops,%" PRIu64 ",%" PRIu64 "\n", dt_sched,
	       (uint64_t)SCHED_ITERS * 2ULL);

	printk("MULTI_VM BENCHMARK COMPLETE\n");
	zvisor_bench_finish();
	return 0;
}
