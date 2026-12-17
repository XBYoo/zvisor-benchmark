/*
 * SPDX-FileCopyrightText: Copyright The Zephyr Project Contributors
 * SPDX-License-Identifier: Apache-2.0
 *
 * Batched high-precision Host regression benchmark.
 *
 * Compares unmodified upstream vanilla Zephyr (EL1) against ZVisor-integrated
 * Zephyr (EL1 with ZVisor disabled, EL2 with ZVisor disabled, and ZVisor Host
 * EL2) using batched iterations (BATCH=1000 per sample) so sub-microsecond
 * kernel primitives are immune to 24 MHz counter quantization on RK3588.
 */

#include <inttypes.h>
#include <stdlib.h>
#include <string.h>
#include <zephyr/kernel.h>
#include <zephyr/arch/arm64/lib_helpers.h>
#include <zephyr/sys/printk.h>
#include <zvisor_bench/payload.h>

#define HR_WARMUP  5U
#define HR_SAMPLES 30U
#define HR_BATCH   1000U
#define SWITCH_BATCH 250U

static uint64_t sample_ns_x100[HR_SAMPLES];
static volatile uint64_t sink_u64 __aligned(64);

/*
 * Pin every kernel object to its own 64-byte cache line so linker layout
 * differences between unmodified vanilla Zephyr and ZVisor-integrated builds
 * never introduce cache-line-straddling artifacts on Cortex-A55/A76.
 */
static struct k_sem hr_sem __aligned(64);
static struct k_mutex hr_mutex __aligned(64);
static struct k_fifo hr_fifo __aligned(64);
static struct k_lifo hr_lifo __aligned(64);
static struct k_event hr_event __aligned(64);
K_HEAP_DEFINE(hr_heap, 16384);
K_MEM_SLAB_DEFINE_STATIC(hr_slab, 64, 16, 64);

struct hr_item {
	void *fifo_reserved;
	uint32_t val;
};

static struct hr_item hr_node __aligned(64) = { .val = 42U };

/* Cooperative peer for yield & semaphore ping-pong context switch */
K_THREAD_STACK_DEFINE(peer_stack, 4096);
static struct k_thread peer_thread __aligned(64);
static struct k_sem pp_ping __aligned(64);
static struct k_sem pp_pong __aligned(64);
static struct k_sem yield_start __aligned(64);
static struct k_sem yield_done __aligned(64);
static volatile uint32_t peer_mode __aligned(64); /* 0 = exit, 1 = pingpong, 2 = yield */
static volatile uint32_t peer_iters;

static void peer_entry(void *p1, void *p2, void *p3)
{
	ARG_UNUSED(p1);
	ARG_UNUSED(p2);
	ARG_UNUSED(p3);

	for (;;) {
		k_sem_take(&yield_start, K_FOREVER);
		uint32_t mode = peer_mode;
		uint32_t n = peer_iters;

		if (mode == 0U) {
			break;
		} else if (mode == 1U) {
			for (uint32_t i = 0U; i < n; i++) {
				k_sem_take(&pp_ping, K_FOREVER);
				k_sem_give(&pp_pong);
			}
		} else if (mode == 2U) {
			/* Hand back to main right before main starts timing */
			k_yield();
			for (uint32_t i = 0U; i < n; i++) {
				k_yield();
			}
		}
		k_sem_give(&yield_done);
	}
}

static int cmp_u64(const void *a, const void *b)
{
	uint64_t va = *(const uint64_t *)a;
	uint64_t vb = *(const uint64_t *)b;

	return (va > vb) - (va < vb);
}

static uint64_t ticks_to_op_ns_x100(uint64_t ticks, uint64_t freq, uint32_t batch)
{
	/* ns_per_op * 100 = ticks * 100_000_000_000 / (freq * batch) using 128-bit math */
	unsigned __int128 num = (unsigned __int128)ticks * 100000000000ULL;
	unsigned __int128 den = (unsigned __int128)freq * (unsigned __int128)batch;

	return (uint64_t)((num + (den / 2U)) / den);
}

static void emit_hr(const char *name, uint32_t batch)
{
	uint64_t sum = 0U;

	for (uint32_t i = 0U; i < HR_SAMPLES; i++) {
		sum += sample_ns_x100[i];
	}
	qsort(sample_ns_x100, HR_SAMPLES, sizeof(sample_ns_x100[0]), cmp_u64);

	uint64_t min_v = sample_ns_x100[0];
	uint64_t p50_v = sample_ns_x100[HR_SAMPLES / 2U];
	uint64_t mean_v = sum / HR_SAMPLES;
	uint64_t p99_v = sample_ns_x100[(HR_SAMPLES * 99U) / 100U];
	uint64_t max_v = sample_ns_x100[HR_SAMPLES - 1U];

	printk("HR,%s,%u,%u,%" PRIu64 ".%02" PRIu64 ",%" PRIu64 ".%02" PRIu64
	       ",%" PRIu64 ".%02" PRIu64 ",%" PRIu64 ".%02" PRIu64 ",%" PRIu64 ".%02" PRIu64 "\n",
	       name, HR_SAMPLES, batch,
	       min_v / 100ULL, min_v % 100ULL,
	       p50_v / 100ULL, p50_v % 100ULL,
	       mean_v / 100ULL, mean_v % 100ULL,
	       p99_v / 100ULL, p99_v % 100ULL,
	       max_v / 100ULL, max_v % 100ULL);
}

#define RUN_BATCHED(name_str, batch_cnt, body)                                                     \
	do {                                                                                       \
		for (uint32_t _s = 0U; _s < HR_WARMUP + HR_SAMPLES; _s++) {                        \
			uint64_t _t0 = zvisor_bench_now_ticks();                                   \
			for (uint32_t _b = 0U; _b < (batch_cnt); _b++) {                           \
				body;                                                              \
			}                                                                          \
			uint64_t _dt = zvisor_bench_now_ticks() - _t0;                             \
			if (_s >= HR_WARMUP) {                                                     \
				sample_ns_x100[_s - HR_WARMUP] =                                   \
					ticks_to_op_ns_x100(_dt, freq, (batch_cnt));               \
			}                                                                          \
		}                                                                                  \
		emit_hr((name_str), (batch_cnt));                                                  \
	} while (0)

int main(void)
{
	uint64_t freq = read_cntfrq_el0();

	k_sem_init(&hr_sem, 0, 1);
	k_mutex_init(&hr_mutex);
	k_fifo_init(&hr_fifo);
	k_lifo_init(&hr_lifo);
	k_event_init(&hr_event);
	k_sem_init(&pp_ping, 0, 1);
	k_sem_init(&pp_pong, 0, 1);
	k_sem_init(&yield_start, 0, 1);
	k_sem_init(&yield_done, 0, 1);

	zvisor_bench_emit_metadata(HR_SAMPLES, HR_BATCH);

	/* Ensure deterministic cooperative priority for single-core scheduling tests */
	k_thread_priority_set(k_current_get(), K_PRIO_COOP(4));
	k_tid_t peer_tid = k_thread_create(&peer_thread, peer_stack,
					   K_THREAD_STACK_SIZEOF(peer_stack),
					   peer_entry, NULL, NULL, NULL,
					   K_PRIO_COOP(4), 0, K_FOREVER);

#if defined(CONFIG_SCHED_CPU_MASK)
	(void)k_thread_cpu_pin(k_current_get(), 0);
	(void)k_thread_cpu_pin(peer_tid, 0);
#endif
	k_thread_start(peer_tid);

	/* 1. Semaphore uncontended give + take */
	RUN_BATCHED("reg.sem_give_take", HR_BATCH, {
		k_sem_give(&hr_sem);
		(void)k_sem_take(&hr_sem, K_NO_WAIT);
	});

	/* 2. Mutex uncontended lock + unlock */
	RUN_BATCHED("reg.mutex_lock_unlock", HR_BATCH, {
		(void)k_mutex_lock(&hr_mutex, K_NO_WAIT);
		(void)k_mutex_unlock(&hr_mutex);
	});

	/* 3. FIFO put + get */
	RUN_BATCHED("reg.fifo_put_get", HR_BATCH, {
		k_fifo_put(&hr_fifo, &hr_node);
		sink_u64 = (uintptr_t)k_fifo_get(&hr_fifo, K_NO_WAIT);
	});

	/* 4. LIFO put + get */
	RUN_BATCHED("reg.lifo_put_get", HR_BATCH, {
		k_lifo_put(&hr_lifo, &hr_node);
		sink_u64 = (uintptr_t)k_lifo_get(&hr_lifo, K_NO_WAIT);
	});

	/* 5. k_heap alloc + touch + free */
	RUN_BATCHED("reg.k_heap_alloc_free", HR_BATCH, {
		uint8_t *p = k_heap_alloc(&hr_heap, 128U, K_NO_WAIT);

		p[0] = (uint8_t)_b;
		sink_u64 = p[0];
		k_heap_free(&hr_heap, p);
	});

	/* 6. k_mem_slab alloc + touch + free */
	RUN_BATCHED("reg.k_mem_slab_alloc_free", HR_BATCH, {
		void *blk = NULL;

		(void)k_mem_slab_alloc(&hr_slab, &blk, K_NO_WAIT);
		((uint8_t *)blk)[0] = (uint8_t)_b;
		sink_u64 = ((uint8_t *)blk)[0];
		k_mem_slab_free(&hr_slab, blk);
	});

	/* 7. IRQ lock + unlock (direct DAIF / EL2 vs EL1 path) */
	RUN_BATCHED("reg.irq_lock_unlock", HR_BATCH, {
		unsigned int key = irq_lock();

		__asm__ volatile("" ::: "memory");
		irq_unlock(key);
	});

	/* 8. Event post + wait (satisfied) */
	RUN_BATCHED("reg.event_post_wait", HR_BATCH, {
		k_event_set(&hr_event, 0x1U);
		sink_u64 = k_event_wait(&hr_event, 0x1U, false, K_NO_WAIT);
	});

	/* 9. Cooperative thread yield round-trip (2 threads, 2 yields per iter) */
	for (uint32_t s = 0U; s < HR_WARMUP + HR_SAMPLES; s++) {
		peer_mode = 2U;
		peer_iters = SWITCH_BATCH;
		k_sem_give(&yield_start);
		k_yield(); /* let peer enter loop */
		uint64_t t0 = zvisor_bench_now_ticks();

		for (uint32_t b = 0U; b < SWITCH_BATCH; b++) {
			k_yield();
		}
		uint64_t dt = zvisor_bench_now_ticks() - t0;

		k_sem_take(&yield_done, K_FOREVER);
		if (s >= HR_WARMUP) {
			/* 2 context switches per loop iteration */
			sample_ns_x100[s - HR_WARMUP] =
				ticks_to_op_ns_x100(dt, freq, SWITCH_BATCH * 2U);
		}
	}
	emit_hr("reg.thread_yield_switch", SWITCH_BATCH * 2U);

	/* 10. Semaphore wake + context switch ping-pong (2 switches per iter) */
	for (uint32_t s = 0U; s < HR_WARMUP + HR_SAMPLES; s++) {
		peer_mode = 1U;
		peer_iters = SWITCH_BATCH;
		k_sem_give(&yield_start);
		k_yield();
		uint64_t t0 = zvisor_bench_now_ticks();

		for (uint32_t b = 0U; b < SWITCH_BATCH; b++) {
			k_sem_give(&pp_ping);
			k_sem_take(&pp_pong, K_FOREVER);
		}
		uint64_t dt = zvisor_bench_now_ticks() - t0;

		k_sem_take(&yield_done, K_FOREVER);
		if (s >= HR_WARMUP) {
			sample_ns_x100[s - HR_WARMUP] =
				ticks_to_op_ns_x100(dt, freq, SWITCH_BATCH * 2U);
		}
	}
	emit_hr("reg.sem_ctx_switch", SWITCH_BATCH * 2U);

	/* Shut down peer cleanly */
	peer_mode = 0U;
	peer_iters = 0U;
	k_sem_give(&yield_start);
	(void)k_thread_join(peer_tid, K_SECONDS(2));

	printk("HOST_REGRESSION BENCHMARK COMPLETE\n");
	zvisor_bench_finish();
	return 0;
}
