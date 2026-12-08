/*
 * SPDX-FileCopyrightText: Copyright The Zephyr Project Contributors
 * SPDX-License-Identifier: Apache-2.0
 */

#include <inttypes.h>
#include <zephyr/arch/arm64/lib_helpers.h>
#include <zephyr/kernel.h>
#include <zephyr/sys/atomic.h>
#include <zephyr/sys/printk.h>
#include <zvisor_bench/payload.h>

#define IPI_PINGPONGS  2000U
#define SPIN_ITERS     40000U
#define ALU_WORK_EACH  20000000U
#define MEM_ELEMS_EACH (64U * 1024U) /* 512 KiB per thread */
#define PAD_ELEMS      (7U * 4096U / sizeof(uint64_t))
#define MEM_PASSES     40U

static uint64_t mem_a[2][MEM_ELEMS_EACH + PAD_ELEMS] __aligned(4096);
static uint64_t mem_b[2][MEM_ELEMS_EACH + PAD_ELEMS] __aligned(4096);
static volatile uint64_t sinks[2];

static K_SEM_DEFINE(ipi_ping, 0, 1);
static K_SEM_DEFINE(ipi_pong, 0, 1);
static K_SEM_DEFINE(start_sem, 0, 2);
static K_SEM_DEFINE(done_sem, 0, 2);
static struct k_spinlock shared_lock;
static volatile uint64_t shared_counter;
static atomic_t cpu1_seen;

static K_THREAD_STACK_DEFINE(t0_stack, 8192);
static K_THREAD_STACK_DEFINE(t1_stack, 8192);
static struct k_thread t0_obj;
static struct k_thread t1_obj;

static void ipi_worker_cpu1(void *a, void *b, void *c)
{
	ARG_UNUSED(a);
	ARG_UNUSED(b);
	ARG_UNUSED(c);

	atomic_set(&cpu1_seen, (atomic_val_t)arch_curr_cpu()->id);
	for (uint32_t i = 0U; i < IPI_PINGPONGS; i++) {
		k_sem_take(&ipi_ping, K_FOREVER);
		k_sem_give(&ipi_pong);
	}
}

static void spin_worker(void *idx_p, void *b, void *c)
{
	ARG_UNUSED(idx_p);
	ARG_UNUSED(b);
	ARG_UNUSED(c);

	k_sem_take(&start_sem, K_FOREVER);
	for (uint32_t i = 0U; i < SPIN_ITERS; i++) {
		k_spinlock_key_t key = k_spin_lock(&shared_lock);

		shared_counter++;
		k_spin_unlock(&shared_lock, key);
	}
	k_sem_give(&done_sem);
}

static void alu_worker(void *idx_p, void *b, void *c)
{
	uintptr_t idx = (uintptr_t)idx_p;

	ARG_UNUSED(b);
	ARG_UNUSED(c);

	k_sem_take(&start_sem, K_FOREVER);
	uint64_t acc = 0x123456789abcdef0ULL + idx;

	for (uint32_t i = 0U; i < ALU_WORK_EACH; i++) {
		acc = (acc * 6364136223846793005ULL) + 1442695040888963407ULL;
		acc ^= (acc >> 17);
	}
	sinks[idx] = acc;
	k_sem_give(&done_sem);
}

static void mem_worker(void *idx_p, void *b, void *c)
{
	uintptr_t idx = (uintptr_t)idx_p;

	ARG_UNUSED(b);
	ARG_UNUSED(c);

	k_sem_take(&start_sem, K_FOREVER);
	for (uint32_t p = 0U; p < MEM_PASSES; p++) {
		for (size_t i = 0U; i < MEM_ELEMS_EACH; i++) {
			mem_b[idx][i] = mem_a[idx][i];
		}
		sinks[idx] = mem_b[idx][p % MEM_ELEMS_EACH];
	}
	k_sem_give(&done_sem);
}

static k_tid_t spawn_pinned(struct k_thread *obj, k_thread_stack_t *stk, size_t sz,
			    k_thread_entry_t fn, void *arg, int cpu)
{
	k_tid_t tid =
		k_thread_create(obj, stk, sz, fn, arg, NULL, NULL, K_PRIO_PREEMPT(2), 0, K_FOREVER);

	(void)k_thread_cpu_pin(tid, cpu);
	k_thread_start(tid);
	return tid;
}

int main(void)
{
	zvisor_bench_emit_metadata(IPI_PINGPONGS, arch_num_cpus());

	if (arch_num_cpus() < 2U) {
		printk("SMP_GUEST BENCHMARK FAILED: num_cpus=%u\n", arch_num_cpus());
		zvisor_bench_finish();
		return 1;
	}

	/* Pin main to CPU0 explicitly and wait briefly for CPU1 to finish secondary boot */
	(void)k_thread_cpu_pin(k_current_get(), 0);
	k_sleep(K_MSEC(50));

	/* 1. Cross-CPU semaphore ping-pong (exercises ICC_SGI1R_EL1 + vGIC SGI injection) */
	k_tid_t w1 = spawn_pinned(&t1_obj, t1_stack, K_THREAD_STACK_SIZEOF(t1_stack),
				  ipi_worker_cpu1, NULL, 1);
	k_sleep(K_MSEC(10));
	uint64_t t0 = zvisor_bench_now_ticks();

	for (uint32_t i = 0U; i < IPI_PINGPONGS; i++) {
		k_sem_give(&ipi_ping);
		k_sem_take(&ipi_pong, K_FOREVER);
	}
	uint64_t dt_ipi = zvisor_bench_now_ticks() - t0;

	k_thread_join(w1, K_FOREVER);
	if (atomic_get(&cpu1_seen) != 1) {
		printk("SMP_GUEST BENCHMARK FAILED: worker ran on cpu=%ld\n",
		       (long)atomic_get(&cpu1_seen));
		zvisor_bench_finish();
		return 1;
	}
	printk("SMP,smp.cross_cpu_ipi_pingpong,ops,%" PRIu64 ",%" PRIu64 "\n", dt_ipi,
	       (uint64_t)IPI_PINGPONGS * 2ULL);

	/* 2. Dual-CPU spinlock contention */
	shared_counter = 0U;
	k_tid_t s0 = spawn_pinned(&t0_obj, t0_stack, K_THREAD_STACK_SIZEOF(t0_stack), spin_worker,
				  (void *)0, 0);
	k_tid_t s1 = spawn_pinned(&t1_obj, t1_stack, K_THREAD_STACK_SIZEOF(t1_stack), spin_worker,
				  (void *)1, 1);
	k_sleep(K_MSEC(10));
	t0 = zvisor_bench_now_ticks();
	k_sem_give(&start_sem);
	k_sem_give(&start_sem);
	k_sem_take(&done_sem, K_FOREVER);
	k_sem_take(&done_sem, K_FOREVER);
	uint64_t dt_spin = zvisor_bench_now_ticks() - t0;

	k_thread_join(s0, K_FOREVER);
	k_thread_join(s1, K_FOREVER);
	if (shared_counter != SPIN_ITERS * 2U) {
		printk("SMP_GUEST BENCHMARK FAILED: spin count=%" PRIu64 "\n", shared_counter);
		zvisor_bench_finish();
		return 1;
	}
	printk("SMP,smp.spinlock_2cpu,ops,%" PRIu64 ",%" PRIu64 "\n", dt_spin,
	       (uint64_t)SPIN_ITERS * 2ULL);

	/* 3. ALU scaling: 1-thread (CPU0) vs 2-thread parallel (CPU0 + CPU1) */
	k_tid_t a0 = spawn_pinned(&t0_obj, t0_stack, K_THREAD_STACK_SIZEOF(t0_stack), alu_worker,
				  (void *)0, 0);
	k_sleep(K_MSEC(5));
	t0 = zvisor_bench_now_ticks();
	k_sem_give(&start_sem);
	k_sem_take(&done_sem, K_FOREVER);
	uint64_t dt_alu1 = zvisor_bench_now_ticks() - t0;

	k_thread_join(a0, K_FOREVER);
	printk("SMP,smp.alu_1vcpu,ops,%" PRIu64 ",%" PRIu64 "\n", dt_alu1, (uint64_t)ALU_WORK_EACH);

	a0 = spawn_pinned(&t0_obj, t0_stack, K_THREAD_STACK_SIZEOF(t0_stack), alu_worker, (void *)0,
			  0);
	k_tid_t a1 = spawn_pinned(&t1_obj, t1_stack, K_THREAD_STACK_SIZEOF(t1_stack), alu_worker,
				  (void *)1, 1);
	k_sleep(K_MSEC(5));
	t0 = zvisor_bench_now_ticks();
	k_sem_give(&start_sem);
	k_sem_give(&start_sem);
	k_sem_take(&done_sem, K_FOREVER);
	k_sem_take(&done_sem, K_FOREVER);
	uint64_t dt_alu2 = zvisor_bench_now_ticks() - t0;

	k_thread_join(a0, K_FOREVER);
	k_thread_join(a1, K_FOREVER);
	printk("SMP,smp.alu_2vcpu,ops,%" PRIu64 ",%" PRIu64 "\n", dt_alu2,
	       (uint64_t)ALU_WORK_EACH * 2ULL);

	/* 4. Memory copy scaling: 1-thread vs 2-thread parallel */
	for (size_t i = 0U; i < MEM_ELEMS_EACH; i++) {
		mem_a[0][i] = i + 1U;
		mem_a[1][i] = i + 2U;
	}
	k_tid_t m0 = spawn_pinned(&t0_obj, t0_stack, K_THREAD_STACK_SIZEOF(t0_stack), mem_worker,
				  (void *)0, 0);
	k_sleep(K_MSEC(5));
	t0 = zvisor_bench_now_ticks();
	k_sem_give(&start_sem);
	k_sem_take(&done_sem, K_FOREVER);
	uint64_t dt_mem1 = zvisor_bench_now_ticks() - t0;

	k_thread_join(m0, K_FOREVER);
	printk("SMP,smp.mem_copy_1vcpu,bytes,%" PRIu64 ",%" PRIu64 "\n", dt_mem1,
	       (uint64_t)MEM_PASSES * (uint64_t)MEM_ELEMS_EACH * sizeof(uint64_t) * 2ULL);

	m0 = spawn_pinned(&t0_obj, t0_stack, K_THREAD_STACK_SIZEOF(t0_stack), mem_worker, (void *)0,
			  0);
	k_tid_t m1 = spawn_pinned(&t1_obj, t1_stack, K_THREAD_STACK_SIZEOF(t1_stack), mem_worker,
				  (void *)1, 1);
	k_sleep(K_MSEC(5));
	t0 = zvisor_bench_now_ticks();
	k_sem_give(&start_sem);
	k_sem_give(&start_sem);
	k_sem_take(&done_sem, K_FOREVER);
	k_sem_take(&done_sem, K_FOREVER);
	uint64_t dt_mem2 = zvisor_bench_now_ticks() - t0;

	k_thread_join(m0, K_FOREVER);
	k_thread_join(m1, K_FOREVER);
	printk("SMP,smp.mem_copy_2vcpu,bytes,%" PRIu64 ",%" PRIu64 "\n", dt_mem2,
	       (uint64_t)MEM_PASSES * (uint64_t)MEM_ELEMS_EACH * sizeof(uint64_t) * 4ULL);

	printk("SMP_GUEST BENCHMARK COMPLETE\n");
	zvisor_bench_finish();
	return 0;
}
