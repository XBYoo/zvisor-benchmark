/*
 * SPDX-FileCopyrightText: Copyright The Zephyr Project Contributors
 * SPDX-License-Identifier: Apache-2.0
 *
 * RFC #129322 Challenge 3 Guest Timing & Involuntary VMExit Detector.
 *
 * Runs two complementary measurements inside an isolated guest vCPU:
 *   1. Continuous CNTVCT_EL0 stall/preemption detector over a 2.0 s window
 *      with guest IRQs masked (DAIF.I=1), so ANY gap >= 2 us proves an
 *      involuntary EL2 preemption (host timer IRQ / host IPI / EL2 steal).
 *   2. Periodic 2 ms vTimer E2E wakeup latency (500 samples) measuring
 *      real-time guest response time & P99/max jitter under host load.
 */

#include <inttypes.h>
#include <stdlib.h>
#include <zephyr/kernel.h>
#include <zephyr/arch/arm64/lib_helpers.h>
#include <zephyr/sys/printk.h>
#include <zvisor_bench/payload.h>

#define STALL_WINDOW_MS 2000U
#define STALL_THRESH_US 2U
#define MAX_STALL_CAP   4096U

#define IRQ_WARMUP      20U
#define IRQ_SAMPLES     500U
#define PERIOD_MS       2U

static uint64_t stall_ticks_buf[MAX_STALL_CAP];
static uint64_t e2e_ticks_buf[IRQ_SAMPLES];

static K_SEM_DEFINE(rt_wake_sem, 0, 1);
static struct k_timer rt_timer;
static uint64_t period_hw_ticks;
static volatile uint64_t expected_hw_tick;
static volatile uint64_t last_isr_tick;
static volatile uint64_t last_isr_lat;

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

static uint64_t ticks_to_ns(uint64_t ticks, uint64_t freq)
{
	return (uint64_t)(((unsigned __int128)ticks * 1000000000ULL) / freq);
}

static void emit_metric_stats(const char *metric, uint64_t *ticks_arr, size_t count,
			      uint64_t freq)
{
	if (count == 0U) {
		printk("BENCH_METRIC|category=vmexit_irq|suite=host_interference|metric=%s"
		       "|unit=ns|better=lower|paired=0|value=0|min=0|p50=0|mean=0|p99=0|max=0\n",
		       metric);
		return;
	}

	uint64_t sum = 0U;

	for (size_t i = 0U; i < count; i++) {
		sum += ticks_arr[i];
	}
	qsort(ticks_arr, count, sizeof(ticks_arr[0]), cmp_u64);

	uint64_t min_ns = ticks_to_ns(ticks_arr[0], freq);
	uint64_t p50_ns = ticks_to_ns(ticks_arr[count / 2U], freq);
	uint64_t mean_ns = ticks_to_ns(sum, freq) / count;
	uint64_t p99_ns = ticks_to_ns(ticks_arr[(count * 99U) / 100U], freq);
	uint64_t max_ns = ticks_to_ns(ticks_arr[count - 1U], freq);

	printk("BENCH_METRIC|category=vmexit_irq|suite=host_interference|metric=%s"
	       "|unit=ns|better=lower|paired=0|value=%" PRIu64 "|min=%" PRIu64
	       "|p50=%" PRIu64 "|mean=%" PRIu64 "|p99=%" PRIu64 "|max=%" PRIu64 "\n",
	       metric, p50_ns, min_ns, p50_ns, mean_ns, p99_ns, max_ns);
}

int main(void)
{
	uint64_t freq = read_cntfrq_el0();

	zvisor_bench_emit_metadata(STALL_WINDOW_MS, IRQ_SAMPLES);

	/* Give host stress workers a short startup window before measuring */
	k_sleep(K_MSEC(150));

	/*
	 * Probe 1: Involuntary EL2 Preemption / Stall Detector.
	 * Mask guest-local EL1 IRQs (irq_lock) so guest timer ticks cannot fire;
	 * only EL2 physical IRQs / host IPIs can cause a gap >= STALL_THRESH_US.
	 */
	uint64_t window_ticks = (freq * STALL_WINDOW_MS) / 1000ULL;
	uint64_t thresh_ticks = (freq * STALL_THRESH_US) / 1000000ULL;
	if (thresh_ticks < 2ULL) {
		thresh_ticks = 2ULL;
	}

	uint64_t total_stalls = 0U;
	uint64_t stolen_ticks = 0U;
	size_t cap_idx = 0U;

	unsigned int key = irq_lock();
	uint64_t t_start = zvisor_bench_now_ticks();
	uint64_t t_prev = t_start;
	uint64_t t_end = t_start + window_ticks;

	for (;;) {
		uint64_t t_now = zvisor_bench_now_ticks();
		uint64_t dt = (t_now >= t_prev) ? (t_now - t_prev) : 0ULL;

		if (dt >= thresh_ticks) {
			total_stalls++;
			stolen_ticks += dt;
			if (cap_idx < MAX_STALL_CAP) {
				stall_ticks_buf[cap_idx++] = dt;
			}
		}
		t_prev = t_now;
		if (t_now >= t_end) {
			break;
		}
	}
	uint64_t elapsed_ticks = t_prev - t_start;
	irq_unlock(key);

	uint64_t exits_per_sec_x100 =
		(elapsed_ticks > 0U)
			? (uint64_t)(((unsigned __int128)total_stalls * freq * 100ULL) /
				     elapsed_ticks)
			: 0ULL;
	uint64_t steal_ppm =
		(elapsed_ticks > 0U)
			? (uint64_t)(((unsigned __int128)stolen_ticks * 1000000ULL) /
				     elapsed_ticks)
			: 0ULL;

	printk("INTRF,stalls,%" PRIu64 ",%" PRIu64 ".%02" PRIu64 ",%" PRIu64 "\n",
	       total_stalls, exits_per_sec_x100 / 100ULL, exits_per_sec_x100 % 100ULL,
	       steal_ppm);
	printk("BENCH_METRIC|category=vmexit_irq|suite=host_interference"
	       "|metric=intrf.involuntary_exits_per_sec|unit=exits/s|better=lower|paired=0"
	       "|value=%" PRIu64 ".%02" PRIu64 "\n",
	       exits_per_sec_x100 / 100ULL, exits_per_sec_x100 % 100ULL);
	printk("BENCH_METRIC|category=vmexit_irq|suite=host_interference"
	       "|metric=intrf.cpu_steal_ppm|unit=ppm|better=lower|paired=0|value=%" PRIu64 "\n",
	       steal_ppm);
	emit_metric_stats("intrf.stall_duration_ns", stall_ticks_buf, cap_idx, freq);

	/*
	 * Probe 2: Guest Real-Time vTimer E2E Wakeup Latency & Jitter (500 samples).
	 */
	period_hw_ticks = (freq * PERIOD_MS) / 1000ULL;
	k_thread_priority_set(k_current_get(), K_PRIO_PREEMPT(0));

	int64_t start_tick = k_uptime_ticks() + 2;

	k_sleep(K_TIMEOUT_ABS_TICKS(start_tick));
	expected_hw_tick = zvisor_bench_now_ticks() + period_hw_ticks;

	k_timer_init(&rt_timer, rt_timer_expiry, NULL);
	k_timer_start(&rt_timer, K_MSEC(PERIOD_MS), K_MSEC(PERIOD_MS));

	for (uint32_t i = 0U; i < IRQ_WARMUP + IRQ_SAMPLES; i++) {
		if (k_sem_take(&rt_wake_sem, K_SECONDS(5)) != 0) {
			k_timer_stop(&rt_timer);
			printk("HOST_INTERFERENCE BENCHMARK FAILED: vtimer timeout at %u\n", i);
			zvisor_bench_finish();
			return 1;
		}
		uint64_t t_thr = zvisor_bench_now_ticks();
		uint64_t t_isr = last_isr_tick;
		uint64_t isr_lat = last_isr_lat;
		uint64_t isr_to_thr = (t_thr >= t_isr) ? (t_thr - t_isr) : 0ULL;

		if (i == IRQ_WARMUP - 1U) {
			expected_hw_tick = t_isr + period_hw_ticks;
		} else if (i >= IRQ_WARMUP) {
			e2e_ticks_buf[i - IRQ_WARMUP] = isr_lat + isr_to_thr;
		}
	}
	k_timer_stop(&rt_timer);

	emit_metric_stats("intrf.vtimer_e2e_wakeup", e2e_ticks_buf, IRQ_SAMPLES, freq);

	printk("HOST_INTERFERENCE BENCHMARK COMPLETE\n");
	zvisor_bench_finish();
	return 0;
}
