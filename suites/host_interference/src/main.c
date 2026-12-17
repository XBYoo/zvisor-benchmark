/*
 * SPDX-FileCopyrightText: Copyright The Zephyr Project Contributors
 * SPDX-License-Identifier: Apache-2.0
 *
 * RFC #129322 Challenge 3 Host Interference & Guest Timing Benchmark (Host).
 *
 * Measures how host scheduler/timer/IPI activity affects a guest pinned to a
 * separate physical CPU (idle_host vs active_host), and how EL2 system timer
 * handling affects a guest placed on boot CPU 0 (cpu0_guest).
 */

#include <zephyr/kernel.h>
#include <zephyr/sys/atomic.h>
#include <zephyr/sys/printk.h>
#include <zvisor_bench/host.h>

#if defined(CONFIG_ZVISOR_BENCH_HOST_LOAD)

K_THREAD_STACK_DEFINE(stress_a_stack, 4096);
K_THREAD_STACK_DEFINE(stress_b_stack, 4096);
static struct k_thread stress_a_thread;
static struct k_thread stress_b_thread;
static K_SEM_DEFINE(stress_tick_sem, 0, 64);
static K_MUTEX_DEFINE(stress_mtx);
static K_HEAP_DEFINE(stress_heap, 8192);
static struct k_timer stress_timer;
static atomic_t stress_stop = ATOMIC_INIT(0);
static atomic_t stress_ticks = ATOMIC_INIT(0);
static atomic_t stress_ops = ATOMIC_INIT(0);

static void stress_timer_expiry(struct k_timer *timer)
{
	ARG_UNUSED(timer);
	if (atomic_get(&stress_stop) == 0) {
		atomic_inc(&stress_ticks);
		k_sem_give(&stress_tick_sem);
	}
}

static void stress_a_entry(void *p1, void *p2, void *p3)
{
	ARG_UNUSED(p1);
	ARG_UNUSED(p2);
	ARG_UNUSED(p3);

	while (atomic_get(&stress_stop) == 0) {
		if (k_sem_take(&stress_tick_sem, K_MSEC(5)) == 0) {
			k_mutex_lock(&stress_mtx, K_FOREVER);
			uint8_t *p = k_heap_alloc(&stress_heap, 128U, K_NO_WAIT);

			if (p != NULL) {
				p[0] = (uint8_t)atomic_get(&stress_ticks);
				k_heap_free(&stress_heap, p);
			}
			k_mutex_unlock(&stress_mtx);
			atomic_inc(&stress_ops);
			k_yield();
		}
	}
}

static void stress_b_entry(void *p1, void *p2, void *p3)
{
	ARG_UNUSED(p1);
	ARG_UNUSED(p2);
	ARG_UNUSED(p3);

	while (atomic_get(&stress_stop) == 0) {
		k_mutex_lock(&stress_mtx, K_FOREVER);
		atomic_inc(&stress_ops);
		k_mutex_unlock(&stress_mtx);
		k_busy_wait(150);
		k_yield();
	}
}

#endif /* CONFIG_ZVISOR_BENCH_HOST_LOAD */

int main(void)
{
	static const char *const done_markers[] = {
		"HOST_INTERFERENCE BENCHMARK COMPLETE",
		"HOST_INTERFERENCE BENCHMARK FAILED",
	};
	const struct zvisor_bench_host_cfg cfg = {
		.done_markers = done_markers,
		.done_marker_count = 2U,
		.pass_substr = "HOST_INTERFERENCE BENCHMARK COMPLETE",
		.timeout_ms = 120000,
	};
	int ret;

#if defined(CONFIG_ZVISOR_BENCH_HOST_LOAD)
	int host_cpu = arch_curr_cpu()->id;

	k_tid_t tid_a = k_thread_create(&stress_a_thread, stress_a_stack,
					K_THREAD_STACK_SIZEOF(stress_a_stack),
					stress_a_entry, NULL, NULL, NULL,
					K_PRIO_PREEMPT(10), 0, K_FOREVER);
	k_tid_t tid_b = k_thread_create(&stress_b_thread, stress_b_stack,
					K_THREAD_STACK_SIZEOF(stress_b_stack),
					stress_b_entry, NULL, NULL, NULL,
					K_PRIO_PREEMPT(11), 0, K_FOREVER);
#if defined(CONFIG_SCHED_CPU_MASK)
	(void)k_thread_cpu_pin(tid_a, host_cpu);
	(void)k_thread_cpu_pin(tid_b, host_cpu);
#endif
	k_timer_init(&stress_timer, stress_timer_expiry, NULL);
	k_timer_start(&stress_timer, K_MSEC(1), K_MSEC(1));
	k_thread_start(tid_a);
	k_thread_start(tid_b);
#endif

	ret = zvisor_bench_host_run(&cfg);

#if defined(CONFIG_ZVISOR_BENCH_HOST_LOAD)
	atomic_set(&stress_stop, 1);
	k_timer_stop(&stress_timer);
	k_sem_give(&stress_tick_sem);
	(void)k_thread_join(tid_a, K_SECONDS(2));
	(void)k_thread_join(tid_b, K_SECONDS(2));
	printk("HOST_LOAD,cpu=%d,timer_irqs=%ld,ops=%ld\n",
	       host_cpu, (long)atomic_get(&stress_ticks), (long)atomic_get(&stress_ops));
#endif

	return ret;
}
