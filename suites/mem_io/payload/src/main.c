/*
 * SPDX-FileCopyrightText: Copyright The Zephyr Project Contributors
 * SPDX-License-Identifier: Apache-2.0
 */

#include <inttypes.h>
#include <string.h>
#include <zephyr/kernel.h>
#include <zephyr/arch/arm64/cpu.h>
#include <zephyr/arch/arm64/lib_helpers.h>
#include <zephyr/device.h>
#include <zephyr/devicetree.h>
#include <zephyr/sys/device_mmio.h>
#include <zephyr/sys/printk.h>
#include <zephyr/sys/sys_io.h>
#include <zvisor_bench/payload.h>

/*
 * Working-set buffers inside 16 MiB SRAM window:
 * 8 MiB unified mem_pool (2,048 x 4 KiB pages) serves:
 *   - STREAM Copy/Triad: 3 arrays x 2 MiB + prime page skew (~6.08 MiB)
 *   - Cache-line pointer chase: 4 MiB (65,536 x 64B lines)
 *   - Stage-2 / 2D TLB page-walk torture: 8 MiB (2,048 distinct 4 KiB pages,
 *     2x Cortex-A55 1024-entry L2 uTLB and 4x Cortex-A53 512-entry L2 uTLB)
 */
#define MAX_ELEMS       (2U * 1024U * 1024U / sizeof(uint64_t)) /* 262,144 u64 = 2 MiB */
#define PAD_AB_ELEMS    (7U * 4096U / sizeof(uint64_t))         /* 28 KiB prime page skew */
#define PAD_BC_ELEMS    (13U * 4096U / sizeof(uint64_t))        /* 52 KiB prime page skew */
#define TLB_PAGES       2048U                                   /* 2,048 x 4 KiB = 8 MiB */
#define POOL_ELEMS      (TLB_PAGES * (4096U / sizeof(uint64_t)))
#define CHASE_LINES     (4U * 1024U * 1024U / 64U) /* 65,536 x 64B = 4 MiB */
#define CHASE_WARMUP    100000U
#define CHASE_HOPS      2000000U
#define TLB_WARMUP_HOPS 20000U
#define TLB_HOPS        500000U
#define TLBI_ITERS      1000U
#define TLBI_TOUCH_PGS  32U
#define ALLOC_ITERS     50000U
#define IO_EMU_ITERS    2000U
#define IO_PASS_ITERS   200000U

BUILD_ASSERT(POOL_ELEMS >= (3U * MAX_ELEMS + PAD_AB_ELEMS + PAD_BC_ELEMS),
	     "mem_pool must hold STREAM arrays and 8 MiB TLB pool");

#if defined(CONFIG_ZVISOR_MEM_IO_XEN_MODE)
#define GICD_PHYS_BASE 0x03001000UL
#elif DT_HAS_COMPAT_STATUS_OKAY(arm_gic_v3)
#define GICD_PHYS_BASE DT_REG_ADDR_BY_IDX(DT_INST(0, arm_gic_v3), 0)
#else
#define GICD_PHYS_BASE 0x08000000UL
#endif

#if DT_HAS_COMPAT_STATUS_OKAY(arm_pl031) && !defined(CONFIG_ZVISOR_MEM_IO_XEN_MODE)
#define HAS_PL031       1
#define PL031_PHYS_BASE DT_REG_ADDR(DT_INST(0, arm_pl031))
#elif defined(CONFIG_BOARD_QEMU_CORTEX_A53) && !defined(CONFIG_ZVISOR_MEM_IO_XEN_MODE)
#define HAS_PL031       1
#define PL031_PHYS_BASE 0x09010000UL
#else
#define HAS_PL031 0
#endif

#if DT_HAS_COMPAT_STATUS_OKAY(qemu_ivshmem_flat)
#define HAS_IVSHMEM       1
#define IVSHMEM_MMR_PHYS  DT_REG_ADDR_BY_NAME(DT_INST(0, qemu_ivshmem_flat), mmr)
#define IVSHMEM_REG_MASK  0x00U
#define IVSHMEM_REG_IVPOS 0x08U
#else
#define HAS_IVSHMEM 0
#endif

#if defined(CONFIG_SERIAL) && DT_HAS_CHOSEN(zephyr_console) &&                                     \
	DT_NODE_HAS_STATUS_OKAY(DT_CHOSEN(zephyr_console))
#if DT_NODE_HAS_COMPAT(DT_CHOSEN(zephyr_console), arm_pl011)
#define HAS_UART_MMIO   1
#define UART_PHYS_BASE  DT_REG_ADDR(DT_CHOSEN(zephyr_console))
#define UART_STATUS_OFF 0x18U /* PL011 UARTFR (read-only) */
#elif DT_NODE_HAS_COMPAT(DT_CHOSEN(zephyr_console), ns16550) ||                                    \
	DT_NODE_HAS_COMPAT(DT_CHOSEN(zephyr_console), snps_dw_apb_uart)
#define HAS_UART_MMIO   1
#define UART_PHYS_BASE  DT_REG_ADDR(DT_CHOSEN(zephyr_console))
#define UART_STATUS_OFF 0x14U /* 32-bit aligned LSR (read-only) */
#else
#define HAS_UART_MMIO 0
#endif
#else
#define HAS_UART_MMIO 0
#endif

static uint64_t mem_pool[POOL_ELEMS] __aligned(4096);
static uint32_t chase_next[CHASE_LINES] __aligned(64);

static uint64_t *const arr_a = &mem_pool[0];
static uint64_t *const arr_b = &mem_pool[MAX_ELEMS + PAD_AB_ELEMS];
static uint64_t *const arr_c = &mem_pool[2U * MAX_ELEMS + PAD_AB_ELEMS + PAD_BC_ELEMS];

K_HEAP_DEFINE(bench_heap, 262144);
K_MEM_SLAB_DEFINE_STATIC(bench_slab, 128, 512, 8);

static volatile uint64_t sink_u64;
static mm_reg_t gicd_va;
#if HAS_PL031
static mm_reg_t pl031_va;
#endif
#if HAS_IVSHMEM
static mm_reg_t ivshmem_va;
#endif
#if HAS_UART_MMIO
static mm_reg_t uart_va;
#endif

static void emit_metric(const char *name, const char *unit, uint64_t ticks, uint64_t work_units)
{
	printk("M,%s,%s,%" PRIu64 ",%" PRIu64 "\n", name, unit, ticks, work_units);
}

static void run_stream_tier(const char *tag, size_t bytes, uint32_t passes)
{
	size_t n = bytes / sizeof(uint64_t);

	for (size_t i = 0U; i < n; i++) {
		arr_a[i] = i + 1U;
		arr_b[i] = i * 3U + 7U;
		arr_c[i] = 0U;
	}

	/* Warmup 1 pass before timing to equalize TLB/cache state */
	for (size_t i = 0U; i < n; i++) {
		arr_c[i] = arr_a[i];
	}
	sink_u64 = arr_c[0];

	/* STREAM Copy: c[i] = a[i] (2 * bytes moved per pass) */
	uint64_t t0 = zvisor_bench_now_ticks();

	for (uint32_t p = 0U; p < passes; p++) {
		for (size_t i = 0U; i < n; i++) {
			arr_c[i] = arr_a[i];
		}
		sink_u64 = arr_c[p % n];
	}
	uint64_t dt_copy = zvisor_bench_now_ticks() - t0;
	char name_copy[48];

	snprintk(name_copy, sizeof(name_copy), "mem.stream_copy_%s", tag);
	emit_metric(name_copy, "bytes", dt_copy, (uint64_t)passes * (uint64_t)bytes * 2ULL);

	/* Warmup 1 pass of Triad before timing */
	for (size_t i = 0U; i < n; i++) {
		arr_a[i] = arr_b[i] + 3ULL * arr_c[i];
	}
	sink_u64 = arr_a[0];

	/* STREAM Triad: a[i] = b[i] + 3 * c[i] (3 * bytes moved per pass) */
	t0 = zvisor_bench_now_ticks();
	for (uint32_t p = 0U; p < passes; p++) {
		for (size_t i = 0U; i < n; i++) {
			arr_a[i] = arr_b[i] + 3ULL * arr_c[i];
		}
		sink_u64 = arr_a[p % n];
	}
	uint64_t dt_triad = zvisor_bench_now_ticks() - t0;
	char name_triad[48];

	snprintk(name_triad, sizeof(name_triad), "mem.stream_triad_%s", tag);
	emit_metric(name_triad, "bytes", dt_triad, (uint64_t)passes * (uint64_t)bytes * 3ULL);
}

static void run_pointer_chase(void)
{
	/* Build deterministic Sattolo single-cycle permutation across 65,536 x 64B lines (4 MiB) */
	for (uint32_t i = 0U; i < CHASE_LINES; i++) {
		chase_next[i] = i;
	}
	uint64_t rng = 0x9e3779b97f4a7c15ULL;

	for (uint32_t i = CHASE_LINES - 1U; i > 0U; i--) {
		rng = rng * 6364136223846793005ULL + 1442695040888963407ULL;
		uint32_t j = (uint32_t)((rng >> 32) % i);
		uint32_t tmp = chase_next[i];

		chase_next[i] = chase_next[j];
		chase_next[j] = tmp;
	}

	/* Place each line's next-index into contiguous 4 MiB mem_pool strided by 64B (8 u64s) */
	for (uint32_t i = 0U; i < CHASE_LINES; i++) {
		mem_pool[i * 8U] = chase_next[i];
	}

	uint32_t cur = 0U;

	for (uint32_t h = 0U; h < CHASE_WARMUP; h++) {
		cur = (uint32_t)mem_pool[cur * 8U];
	}

	uint64_t t0 = zvisor_bench_now_ticks();

	for (uint32_t h = 0U; h < CHASE_HOPS; h++) {
		cur = (uint32_t)mem_pool[cur * 8U];
	}
	uint64_t dt = zvisor_bench_now_ticks() - t0;

	sink_u64 = cur;
	emit_metric("mem.ptr_chase_4m", "ops", dt, CHASE_HOPS);
}

static void run_tlb_page_walk(void)
{
	/*
	 * Cross-4KiB-page random pointer chase across 2,048 distinct 4 KiB pages (8 MiB).
	 * Each hop lands on a different 4 KiB page and rotated 64B cache-line offset,
	 * overflowing L1/L2 TLBs to expose Stage-1 + Stage-2 2D page-table walk cost.
	 */
	for (uint32_t i = 0U; i < TLB_PAGES; i++) {
		chase_next[i] = i;
	}
	uint64_t rng = 0xd1b54a32d192ed03ULL;

	for (uint32_t i = TLB_PAGES - 1U; i > 0U; i--) {
		rng = rng * 6364136223846793005ULL + 1442695040888963407ULL;
		uint32_t j = (uint32_t)((rng >> 32) % i);
		uint32_t tmp = chase_next[i];

		chase_next[i] = chase_next[j];
		chase_next[j] = tmp;
	}

	/* Store encoded u64 index into mem_pool so each hop is a single dependent load */
	for (uint32_t p = 0U; p < TLB_PAGES; p++) {
		uint32_t np = chase_next[p];
		uint32_t cur_off = (p * 512U) + (((p * 7U) & 63U) * 8U);
		uint32_t next_off = (np * 512U) + (((np * 7U) & 63U) * 8U);

		mem_pool[cur_off] = next_off;
	}

	uint32_t idx = 0U;

	for (uint32_t h = 0U; h < TLB_WARMUP_HOPS; h++) {
		idx = (uint32_t)mem_pool[idx];
	}

	uint64_t t0 = zvisor_bench_now_ticks();

	for (uint32_t h = 0U; h < TLB_HOPS; h++) {
		idx = (uint32_t)mem_pool[idx];
	}
	uint64_t dt = zvisor_bench_now_ticks() - t0;

	sink_u64 = idx;
	emit_metric("mem.tlb_page_walk_8m", "ops", dt, TLB_HOPS);
}

static void run_mmu_tlbi_workload(void)
{
	/*
	 * Measure full TLB invalidation + mandatory 32-page refill across 8 MiB.
	 * Uses TLBI ALLE2IS when running natively at EL2 and TLBI VMALLE1IS at EL1
	 * so both Bare EL2 and Guest EL1 invalidate their active translation regime.
	 */
	bool is_el2 = (GET_EL(read_currentel()) == MODE_EL2);
	uint64_t acc = 0U;

	/* Warmup */
	for (uint32_t i = 0U; i < 16U; i++) {
		if (is_el2) {
			__asm__ volatile("tlbi alle2is\n\tdsb ish\n\tisb" ::: "memory");
		} else {
			__asm__ volatile("tlbi vmalle1is\n\tdsb ish\n\tisb" ::: "memory");
		}
		for (uint32_t p = 0U; p < TLBI_TOUCH_PGS; p++) {
			acc += mem_pool[(p * 64U) * 512U];
		}
	}

	uint64_t t0 = zvisor_bench_now_ticks();

	for (uint32_t i = 0U; i < TLBI_ITERS; i++) {
		if (is_el2) {
			__asm__ volatile("tlbi alle2is\n\tdsb ish\n\tisb" ::: "memory");
		} else {
			__asm__ volatile("tlbi vmalle1is\n\tdsb ish\n\tisb" ::: "memory");
		}
		for (uint32_t p = 0U; p < TLBI_TOUCH_PGS; p++) {
			acc += mem_pool[(p * 64U) * 512U];
		}
	}
	uint64_t dt = zvisor_bench_now_ticks() - t0;

	sink_u64 = acc;
	emit_metric("mmu.tlbi_refill_32p", "ops", dt, TLBI_ITERS);
}

static int run_allocators(void)
{
	/* k_heap alloc/touch/free */
	uint64_t t0 = zvisor_bench_now_ticks();

	for (uint32_t i = 0U; i < ALLOC_ITERS; i++) {
		size_t sz = 64U + ((i & 7U) * 64U);
		uint8_t *p = k_heap_alloc(&bench_heap, sz, K_NO_WAIT);

		if (p == NULL) {
			printk("MEM_IO BENCHMARK FAILED: k_heap_alloc null\n");
			return -ENOMEM;
		}
		p[0] = (uint8_t)i;
		p[sz - 1U] = (uint8_t)(i >> 1);
		sink_u64 = p[sz - 1U];
		k_heap_free(&bench_heap, p);
	}
	emit_metric("mem.k_heap_alloc_free", "ops", zvisor_bench_now_ticks() - t0, ALLOC_ITERS);

	/* k_mem_slab alloc/touch/free */
	t0 = zvisor_bench_now_ticks();
	for (uint32_t i = 0U; i < ALLOC_ITERS; i++) {
		void *blk = NULL;
		int rc = k_mem_slab_alloc(&bench_slab, &blk, K_NO_WAIT);

		if (rc != 0 || blk == NULL) {
			printk("MEM_IO BENCHMARK FAILED: k_mem_slab_alloc=%d\n", rc);
			return rc;
		}
		((uint8_t *)blk)[0] = (uint8_t)i;
		sink_u64 = ((uint8_t *)blk)[0];
		k_mem_slab_free(&bench_slab, blk);
	}
	emit_metric("mem.k_mem_slab_alloc_free", "ops", zvisor_bench_now_ticks() - t0, ALLOC_ITERS);
	return 0;
}

static void run_io_workloads(void)
{
	device_map(&gicd_va, GICD_PHYS_BASE, 0x1000U, K_MEM_CACHE_NONE);
#if HAS_PL031
	device_map(&pl031_va, PL031_PHYS_BASE, 0x1000U, K_MEM_CACHE_NONE);
#endif
#if HAS_IVSHMEM
	device_map(&ivshmem_va, IVSHMEM_MMR_PHYS, 0x1000U, K_MEM_CACHE_NONE);
#endif
#if HAS_UART_MMIO
	device_map(&uart_va, UART_PHYS_BASE, 0x1000U, K_MEM_CACHE_NONE);
#endif

	/* 1. Sustained GICD_TYPER MMIO reads (emulated trap-and-emulate in Guest vs direct in Bare)
	 */
	uint64_t t0 = zvisor_bench_now_ticks();

	for (uint32_t i = 0U; i < IO_EMU_ITERS; i++) {
		sink_u64 = sys_read32(gicd_va + 0x04U);
	}
	emit_metric("io.emulated_gicd_read", "ops", zvisor_bench_now_ticks() - t0, IO_EMU_ITERS);

#if HAS_UART_MMIO
	/* 2. Sustained console UART status register MMIO reads (emulated UART vdev trap in Guest) */
	t0 = zvisor_bench_now_ticks();
	for (uint32_t i = 0U; i < IO_EMU_ITERS; i++) {
		sink_u64 = sys_read32(uart_va + UART_STATUS_OFF);
	}
	emit_metric("io.emulated_uart_status_read", "ops", zvisor_bench_now_ticks() - t0,
		    IO_EMU_ITERS);
#endif

#if HAS_IVSHMEM
	/* 3. Sustained ivshmem-flat MMR write+read (emulated vdev trap path in upstream ZVisor) */
	t0 = zvisor_bench_now_ticks();
	for (uint32_t i = 0U; i < IO_EMU_ITERS; i++) {
		sys_write32(i & 1U, ivshmem_va + IVSHMEM_REG_MASK);
		sink_u64 = sys_read32(ivshmem_va + IVSHMEM_REG_IVPOS);
	}
	emit_metric("io.emulated_ivshmem_rw", "ops", zvisor_bench_now_ticks() - t0,
		    IO_EMU_ITERS * 2ULL);
#endif

#if HAS_PL031
	/* 4. Sustained Passthrough PL031 RTC MMIO reads (ZERO VMExit in ZVisor!) */
	t0 = zvisor_bench_now_ticks();
	for (uint32_t i = 0U; i < IO_PASS_ITERS; i++) {
		sink_u64 = sys_read32(pl031_va + 0x00U);
	}
	emit_metric("io.passthrough_pl031_read", "ops", zvisor_bench_now_ticks() - t0,
		    IO_PASS_ITERS);
#endif
}

int main(void)
{
	zvisor_bench_emit_metadata(4U, CHASE_HOPS);

	/* Memory bandwidth sweep across L1 (32K), L2 (256K), and multi-block (2M) tiers */
	run_stream_tier("32k", 32U * 1024U, 2000U);
	run_stream_tier("256k", 256U * 1024U, 250U);
	run_stream_tier("2m", 2U * 1024U * 1024U, 32U);

	/* Random 4 MiB cache-line pointer-chasing latency */
	run_pointer_chase();

	/* Cross-4KiB-page 8 MiB 2D Stage-1/Stage-2 TLB page-walk torture */
	run_tlb_page_walk();

	/* Full TLBI invalidation + 32-page translation refill */
	run_mmu_tlbi_workload();

	/* Zephyr memory allocators */
	if (run_allocators() != 0) {
		zvisor_bench_finish();
		return 1;
	}

	/* Emulated vs Passthrough MMIO sustained I/O */
	run_io_workloads();

	printk("MEM_IO BENCHMARK COMPLETE\n");
	zvisor_bench_finish();
	return 0;
}
