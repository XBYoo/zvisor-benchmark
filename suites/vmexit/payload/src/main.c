/*
 * SPDX-FileCopyrightText: Copyright The Zephyr Project Contributors
 * SPDX-License-Identifier: Apache-2.0
 */

#include <inttypes.h>
#include <stdlib.h>
#include <zephyr/kernel.h>
#include <zephyr/arch/arm64/lib_helpers.h>
#include <zephyr/device.h>
#include <zephyr/devicetree.h>
#include <zephyr/sys/device_mmio.h>
#include <zephyr/sys/printk.h>
#include <zephyr/sys/sys_io.h>
#include <zvisor_bench/payload.h>

#define WARMUP_ITERS 100U
#define SAMPLES      CONFIG_ZVISOR_VMEXIT_SAMPLES

#define PSCI_FN_VERSION      0x84000000UL
#define PSCI_FN_MIGRATE_TYPE 0x84000006UL
#define HVC_FN_NULL_NOSYS    0x8400FFFFUL

#if defined(CONFIG_ZVISOR_VMEXIT_XEN_MODE)
#define GICD_PHYS_BASE 0x03001000UL
#elif DT_HAS_COMPAT_STATUS_OKAY(arm_gic_v3)
#define GICD_PHYS_BASE DT_REG_ADDR_BY_IDX(DT_INST(0, arm_gic_v3), 0)
#else
#define GICD_PHYS_BASE 0x08000000UL
#endif

#if DT_HAS_COMPAT_STATUS_OKAY(arm_pl031) && !defined(CONFIG_ZVISOR_VMEXIT_XEN_MODE)
#define HAS_PL031       1
#define PL031_PHYS_BASE DT_REG_ADDR(DT_INST(0, arm_pl031))
#elif defined(CONFIG_BOARD_QEMU_CORTEX_A53) && !defined(CONFIG_ZVISOR_VMEXIT_XEN_MODE)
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
#define UART_STATUS_OFF 0x18U
#elif DT_NODE_HAS_COMPAT(DT_CHOSEN(zephyr_console), ns16550) ||                                    \
	DT_NODE_HAS_COMPAT(DT_CHOSEN(zephyr_console), snps_dw_apb_uart)
#define HAS_UART_MMIO   1
#define UART_PHYS_BASE  DT_REG_ADDR(DT_CHOSEN(zephyr_console))
#define UART_STATUS_OFF 0x14U
#else
#define HAS_UART_MMIO 0
#endif
#else
#define HAS_UART_MMIO 0
#endif

static uint64_t sample_buf[SAMPLES];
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

static ALWAYS_INLINE uint64_t read_cntvct_ordered(void)
{
	return zvisor_bench_now_ticks();
}

static ALWAYS_INLINE uint64_t do_hvc0(uint64_t fid)
{
	register uint64_t x0 __asm__("x0") = fid;

	__asm__ volatile("hvc #0" : "+r"(x0) : : "x1", "x2", "x3", "memory");
	return x0;
}

static int cmp_u64(const void *a, const void *b)
{
	uint64_t va = *(const uint64_t *)a;
	uint64_t vb = *(const uint64_t *)b;

	return (va > vb) - (va < vb);
}

static void emit_stats(const char *name, size_t count)
{
	uint64_t sum = 0U;

	for (size_t i = 0U; i < count; i++) {
		sum += sample_buf[i];
	}
	qsort(sample_buf, count, sizeof(sample_buf[0]), cmp_u64);

	uint64_t min_v = sample_buf[0];
	uint64_t p50_v = sample_buf[count / 2U];
	uint64_t p99_v = sample_buf[(count * 99U) / 100U];
	uint64_t max_v = sample_buf[count - 1U];
	uint64_t mean_x100 = (sum * 100ULL) / count;

	printk("V,%s,%zu,%" PRIu64 ",%" PRIu64 ",%" PRIu64 ".%02" PRIu64 ",%" PRIu64 ",%" PRIu64
	       "\n",
	       name, count, min_v, p50_v, mean_x100 / 100ULL, mean_x100 % 100ULL, p99_v, max_v);
}

#define RUN_BENCH(name_str, body)                                                                  \
	do {                                                                                       \
		for (uint32_t _i = 0U; _i < WARMUP_ITERS; _i++) {                                  \
			body;                                                                      \
		}                                                                                  \
		for (uint32_t _i = 0U; _i < SAMPLES; _i++) {                                       \
			uint64_t _t0 = read_cntvct_ordered();                                      \
			body;                                                                      \
			uint64_t _t1 = read_cntvct_ordered();                                      \
			sample_buf[_i] = _t1 - _t0;                                                \
		}                                                                                  \
		emit_stats((name_str), SAMPLES);                                                   \
	} while (0)

int main(void)
{
	uint64_t freq = read_cntfrq_el0();

	zvisor_bench_emit_metadata(SAMPLES, IS_ENABLED(CONFIG_ZVISOR_VMEXIT_GUEST_MODE) ? 1U : 0U);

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

	/* 1. Timer read overhead baseline */
	RUN_BENCH("timer.cntvct_pair", { __asm__ volatile("" ::: "memory"); });

#if defined(CONFIG_ZVISOR_VMEXIT_GUEST_MODE)
	/* 2. Minimal Null Hypercall: HVC #0 unknown FID (pure VMExit/VMEntry floor) */
	RUN_BENCH("hvc.null_nosys", { sink_u64 = do_hvc0(HVC_FN_NULL_NOSYS); });

	/* 3. Hypercall: HVC #0 PSCI_VERSION (EL1 -> EL2 -> EL1) */
	uint64_t psci_ver = do_hvc0(PSCI_FN_VERSION);

	if (psci_ver == 0UL || psci_ver == (uint64_t)-1) {
		printk("VMEXIT BENCHMARK FAILED: bad psci_version=0x%" PRIx64 "\n", psci_ver);
		zvisor_bench_finish();
		return 1;
	}
	RUN_BENCH("hvc.psci_version", { sink_u64 = do_hvc0(PSCI_FN_VERSION); });

	/* 4. Second Hypercall: HVC #0 PSCI_MIGRATE_TYPE */
	RUN_BENCH("hvc.psci_migrate_type", { sink_u64 = do_hvc0(PSCI_FN_MIGRATE_TYPE); });
#endif

	/* 5. Trapped ID system register reads (HCR_EL2.TID3=1 in ZVisor, direct in Bare) */
	RUN_BENCH("sysreg.id_aa64pfr0_read", {
		uint64_t _v;

		__asm__ volatile("mrs %0, id_aa64pfr0_el1" : "=r"(_v));
		sink_u64 = _v;
	});

	RUN_BENCH("sysreg.id_aa64mmfr0_read", {
		uint64_t _v;

		__asm__ volatile("mrs %0, id_aa64mmfr0_el1" : "=r"(_v));
		sink_u64 = _v;
	});

	/* 6. GICv3 CPUIF system register read (ICC_SRE_EL1 - direct / non-trapping) */
	RUN_BENCH("sysreg.icc_sre_read", {
		uint64_t _v;

		__asm__ volatile("mrs %0, S3_0_C12_C12_5" : "=r"(_v));
		sink_u64 = _v;
	});

	/* 7. GICv3 ICC_SGI1R_EL1 write with TargetList=0 (traps into vGIC SGI handler in Guest) */
	RUN_BENCH("sysreg.icc_sgi1r_noop", {
		__asm__ volatile("msr S3_0_C12_C11_5, xzr\n\tisb" ::: "memory");
	});

	/* 8. Emulated GICD_TYPER MMIO read (Stage-2 trap in Guest vs direct in Bare) */
	RUN_BENCH("mmio.gicd_typer_read", { sink_u64 = sys_read32(gicd_va + 0x04U); });

#if HAS_UART_MMIO
	/* 9. Emulated UART status MMIO read (Stage-2 trap into UART vdev vs direct in Bare) */
	RUN_BENCH("mmio.uart_status_read", { sink_u64 = sys_read32(uart_va + UART_STATUS_OFF); });
#endif

#if HAS_IVSHMEM
	/* 10. Emulated qemu,ivshmem-flat MMIO read & write traps */
	RUN_BENCH("mmio.ivshmem_ivpos_read", { sink_u64 = sys_read32(ivshmem_va + IVSHMEM_REG_IVPOS); });
	RUN_BENCH("mmio.ivshmem_intmask_write", { sys_write32(0U, ivshmem_va + IVSHMEM_REG_MASK); });
#endif

#if HAS_PL031
	/* 11. Passthrough pl031 RTC MMIO read (direct Stage-2 mapping, 0 VMExit in ZVisor) */
	RUN_BENCH("mmio.passthrough_pl031_read", { sink_u64 = sys_read32(pl031_va + 0x00U); });
#endif

	/* 12. Virtual timer wakeup overrun jitter (tick-aligned 1-tick, 50 samples) */
	uint64_t tick_cycles = freq / CONFIG_SYS_CLOCK_TICKS_PER_SEC;
	const size_t timer_samples = 50U;
	int64_t next_tick = k_uptime_ticks() + 2;

	k_sleep(K_TIMEOUT_ABS_TICKS(next_tick));
	for (size_t i = 0U; i < timer_samples; i++) {
		uint64_t t0 = read_cntvct_ordered();

		next_tick += 1;
		k_sleep(K_TIMEOUT_ABS_TICKS(next_tick));
		uint64_t dt = read_cntvct_ordered() - t0;

		sample_buf[i] = (dt > tick_cycles) ? (dt - tick_cycles) : (tick_cycles - dt);
	}
	emit_stats("irq.vtimer_1tick_overrun", timer_samples);

	printk("VMEXIT BENCHMARK COMPLETE\n");
	zvisor_bench_finish();
	return 0;
}
