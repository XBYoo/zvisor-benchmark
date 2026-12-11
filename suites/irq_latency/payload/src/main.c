/*
 * SPDX-FileCopyrightText: Copyright The Zephyr Project Contributors
 * SPDX-License-Identifier: Apache-2.0
 *
 * Hard real-time hardware timer interrupt latency & WCET benchmark (aligned with ZVM irqtest).
 *
 * Measures at 1 kHz (1 ms period, 500 samples after 20 warmup ticks):
 *   1. irq.vtimer_isr_latency    : hardware timer expiry -> ISR callback entry (CNTVCT - target)
 *   2. irq.vtimer_isr_to_thread  : ISR k_sem_give() -> high-prio RT thread wakeup
 *   3. irq.vtimer_e2e_wakeup     : hardware timer expiry -> RT thread execution (WCET)
 */

#include <inttypes.h>
#include <stdlib.h>
#include <zephyr/arch/arm64/lib_helpers.h>
#include <zephyr/kernel.h>
#include <zephyr/sys/printk.h>
#include <zvisor_bench/payload.h>

#define IRQ_WARMUP  20U
#define IRQ_SAMPLES 500U
#define PERIOD_MS   2U

static K_SEM_DEFINE(rt_wake_sem, 0, 1);
static struct k_timer rt_timer;

static uint64_t period_hw_ticks;
static volatile uint64_t expected_hw_tick;
static volatile uint64_t last_isr_tick;
static volatile uint64_t last_isr_lat;
static volatile uint32_t sample_idx;

static uint64_t isr_lat_buf[IRQ_SAMPLES];
static uint64_t isr_to_thr_buf[IRQ_SAMPLES];
static uint64_t e2e_lat_buf[IRQ_SAMPLES];

static void rt_timer_expiry(struct k_timer *timer)
{
	uint64_t t_isr = zvisor_bench_now_ticks();
	uint64_t exp = expected_hw_tick;

	ARG_UNUSED(timer);
	last_isr_tick = t_isr;
	last_isr_lat = (t_isr >= exp) ? (t_isr - exp) : 0ULL;
	expected_hw_tick = exp + period_hw_ticks;
	k_sem_give(&rt_wake_sem);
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

	printk("IRQ,%s,%zu,%" PRIu64 ",%" PRIu64 ",%" PRIu64 ".%02" PRIu64 ",%" PRIu64 ",%" PRIu64
	       "\n",
	       name, count, arr[0], arr[count / 2U], mean_x100 / 100ULL, mean_x100 % 100ULL,
	       arr[(count * 99U) / 100U], arr[count - 1U]);
}

int main(void)
{
	uint64_t freq = read_cntfrq_el0();

	zvisor_bench_emit_metadata(IRQ_SAMPLES, PERIOD_MS);
	period_hw_ticks = (freq * PERIOD_MS) / 1000ULL;

	/* Elevate main thread to highest preemptive RT priority */
	k_thread_priority_set(k_current_get(), K_PRIO_PREEMPT(0));

	/* Align to exact tick boundary before starting periodic timer */
	int64_t start_tick = k_uptime_ticks() + 2;

	k_sleep(K_TIMEOUT_ABS_TICKS(start_tick));
	expected_hw_tick = zvisor_bench_now_ticks() + period_hw_ticks;

	k_timer_init(&rt_timer, rt_timer_expiry, NULL);
	k_timer_start(&rt_timer, K_MSEC(PERIOD_MS), K_MSEC(PERIOD_MS));

	for (uint32_t i = 0U; i < IRQ_WARMUP + IRQ_SAMPLES; i++) {
		if (k_sem_take(&rt_wake_sem, K_SECONDS(5)) != 0) {
			k_timer_stop(&rt_timer);
			printk("IRQ_LATENCY BENCHMARK FAILED: timeout at %u\n", i);
			zvisor_bench_finish();
			return 1;
		}
		uint64_t t_thr = zvisor_bench_now_ticks();
		uint64_t t_isr = last_isr_tick;
		uint64_t isr_lat = last_isr_lat;
		uint64_t isr_to_thr = (t_thr >= t_isr) ? (t_thr - t_isr) : 0ULL;

		if (i == IRQ_WARMUP - 1U) {
			/* Re-anchor expected_hw_tick cleanly after warmup to eliminate start phase offset */
			expected_hw_tick = t_isr + period_hw_ticks;
		} else if (i >= IRQ_WARMUP) {
			uint32_t idx = i - IRQ_WARMUP;

			isr_lat_buf[idx] = isr_lat;
			isr_to_thr_buf[idx] = isr_to_thr;
			e2e_lat_buf[idx] = isr_lat + isr_to_thr;
		}
		sample_idx = i;
	}

	k_timer_stop(&rt_timer);

	emit_stats("irq.vtimer_isr_latency", isr_lat_buf, IRQ_SAMPLES);
	emit_stats("irq.vtimer_isr_to_thread", isr_to_thr_buf, IRQ_SAMPLES);
	emit_stats("irq.vtimer_e2e_wakeup", e2e_lat_buf, IRQ_SAMPLES);

	printk("IRQ_LATENCY BENCHMARK COMPLETE\n");
	zvisor_bench_finish();
	return 0;
}
