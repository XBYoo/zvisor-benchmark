/*
 * SPDX-FileCopyrightText: Copyright The Zephyr Project Contributors
 * SPDX-License-Identifier: Apache-2.0
 */

#include <zvisor_bench/host.h>
#include <zvisor_bench/shm_console.h>

#include <errno.h>
#include <inttypes.h>
#include <stdbool.h>
#include <string.h>
#include <zephyr/cache.h>
#include <zephyr/devicetree.h>
#include <zephyr/kernel.h>
#include <zephyr/kernel/internal/mm.h>
#include <zephyr/sys/barrier.h>
#include <zephyr/sys/printk.h>
#include <zephyr/sys/util.h>
#include <zephyr/zvisor/zvisor.h>

#if !DT_NODE_EXISTS(DT_NODELABEL(host_vm0_bench_shm))
#error "CONFIG_ZVISOR_BENCH_HOST requires reserved-memory node label 'host_vm0_bench_shm'"
#endif

#define HOST_BENCH_SHM_NODE DT_NODELABEL(host_vm0_bench_shm)
#define HOST_BENCH_SHM_PHYS DT_REG_ADDR(HOST_BENCH_SHM_NODE)
#define HOST_BENCH_SHM_SIZE DT_REG_SIZE(HOST_BENCH_SHM_NODE)

static void invd_range_safe(void *addr, size_t size)
{
#if defined(CONFIG_CACHE_MANAGEMENT)
	if (size > 0U) {
		size_t line = CONFIG_DCACHE_LINE_SIZE;
		uintptr_t start = ROUND_DOWN((uintptr_t)addr, line);
		uintptr_t end = ROUND_UP((uintptr_t)addr + size, line);

		(void)sys_cache_data_invd_range((void *)start, end - start);
	}
#else
	ARG_UNUSED(addr);
	ARG_UNUSED(size);
#endif
}

struct vm_summary {
	size_t vm_count;
	size_t total_vcpus;
	size_t vm0_vcpus;
	bool faulted;
	bool all_stopped;
};

static int inspect_vm_cb(const struct zvisor_vm *vm, void *user_data)
{
	struct vm_summary *sum = user_data;
	struct zvisor_vm_status st;

	if (zvisor_vm_status_get(vm, &st) != 0) {
		sum->faulted = true;
		return 0;
	}
	sum->vm_count++;
	sum->total_vcpus += st.vcpu_count;
	if (st.id == 0U) {
		sum->vm0_vcpus = st.vcpu_count;
	}
	if (st.state == ZVISOR_VM_FAULTED || st.fault_pending) {
		sum->faulted = true;
	}
	if (st.state != ZVISOR_VM_STOPPED) {
		sum->all_stopped = false;
	}
	return 0;
}

static int stop_vm_cb(const struct zvisor_vm *vm, void *user_data)
{
	int *first_err = user_data;
	struct zvisor_vm_status st;

	if (zvisor_vm_status_get(vm, &st) == 0 && st.state == ZVISOR_VM_RUNNING) {
		int ret = zvisor_vm_stop(vm);

		if (*first_err == 0 && ret != 0) {
			*first_err = ret;
		}
	}
	return 0;
}

static bool has_done_marker(const char *buf, size_t len, const struct zvisor_bench_host_cfg *cfg)
{
	if (len == 0U || cfg == NULL) {
		return false;
	}
	for (size_t i = 0U; i < cfg->done_marker_count; i++) {
		if (cfg->done_markers[i] != NULL && strstr(buf, cfg->done_markers[i]) != NULL) {
			return true;
		}
	}
	return false;
}

static void print_captured_output(const char *buf, size_t len)
{
	size_t pos = 0U;
	char chunk[129];

	while (pos < len) {
		size_t n = MIN(len - pos, sizeof(chunk) - 1U);

		memcpy(chunk, buf + pos, n);
		chunk[n] = '\0';
		printk("%s", chunk);
		pos += n;
	}
	if (len == 0U || buf[len - 1U] != '\n') {
		printk("\n");
	}
}

int zvisor_bench_host_run(const struct zvisor_bench_host_cfg *cfg)
{
	uint8_t *mapped = NULL;
	volatile struct zvisor_bench_shm_hdr *hdr;
	char *buf;
	size_t max_buf;
	struct vm_summary sum;
	int32_t remaining_ms;
	int ret;
	uint32_t captured_len = 0U;
	uint32_t overflow = 0U;
	uint32_t guest_cpu_mask = 0U;

	if (cfg == NULL || cfg->done_markers == NULL || cfg->done_marker_count == 0U ||
	    cfg->pass_substr == NULL || cfg->timeout_ms <= 0) {
		return -EINVAL;
	}

	ret = zvisor_boot_status_get();
	if (ret != 0) {
		printk("ZVISOR BENCHMARK FAILED: boot_status=%d\n", ret);
		return ret;
	}

	k_mem_map_phys_bare(&mapped, HOST_BENCH_SHM_PHYS, HOST_BENCH_SHM_SIZE,
			    K_MEM_CACHE_WB | K_MEM_PERM_RW);
	hdr = (volatile struct zvisor_bench_shm_hdr *)mapped;
	buf = (char *)(mapped + ZVISOR_BENCH_SHM_HDR_SIZE);
	max_buf = HOST_BENCH_SHM_SIZE - ZVISOR_BENCH_SHM_HDR_SIZE;

	ret = -ETIMEDOUT;
	remaining_ms = cfg->timeout_ms;
	while (remaining_ms > 0) {
		int32_t step_ms = MIN(remaining_ms, 20);

		invd_range_safe((void *)hdr, sizeof(*hdr));
		barrier_dmem_fence_full();

		if (hdr->magic == ZVISOR_BENCH_SHM_MAGIC) {
			uint32_t cur_len = MIN(hdr->len, (uint32_t)(max_buf - 1U));

			if (cur_len > 0U) {
				invd_range_safe(buf, cur_len + 1U);
				barrier_dmem_fence_full();
				buf[cur_len] = '\0';
			}
			if (hdr->done != 0U || has_done_marker(buf, cur_len, cfg)) {
				ret = 0;
				break;
			}
		}

		memset(&sum, 0, sizeof(sum));
		sum.all_stopped = true;
		(void)zvisor_vm_foreach(inspect_vm_cb, &sum);
		if (sum.faulted) {
			ret = -EFAULT;
			break;
		}
		if (sum.vm_count > 0U && sum.all_stopped) {
			/* Guest stopped cleanly; do one final check of the SHM buffer. */
			invd_range_safe((void *)hdr, sizeof(*hdr));
			if (hdr->magic == ZVISOR_BENCH_SHM_MAGIC) {
				uint32_t cur_len = MIN(hdr->len, (uint32_t)(max_buf - 1U));

				invd_range_safe(buf, cur_len + 1U);
				buf[cur_len] = '\0';
				if (hdr->done != 0U || has_done_marker(buf, cur_len, cfg)) {
					ret = 0;
					break;
				}
			}
			ret = -EIO;
			break;
		}

		k_msleep(step_ms);
		remaining_ms -= step_ms;
	}

	/* Allow final trailing lines to settle before stopping VMs. */
	if (ret == 0) {
		k_msleep(10);
	}

	int stop_err = 0;

	(void)zvisor_vm_foreach(stop_vm_cb, &stop_err);

	invd_range_safe((void *)mapped, HOST_BENCH_SHM_SIZE);
	barrier_dmem_fence_full();

	memset(&sum, 0, sizeof(sum));
	sum.all_stopped = true;
	(void)zvisor_vm_foreach(inspect_vm_cb, &sum);

	if (hdr->magic == ZVISOR_BENCH_SHM_MAGIC) {
		captured_len = MIN(hdr->len, (uint32_t)(max_buf - 1U));
		buf[captured_len] = '\0';
		overflow = hdr->overflow;
		guest_cpu_mask = hdr->cpu_mask;
	}

	printk("H,%zu,%zu,%zu,0x%" PRIx32 "\n", sum.vm_count, sum.total_vcpus, sum.vm0_vcpus,
	       guest_cpu_mask);
	if (captured_len > 0U) {
		print_captured_output(buf, captured_len);
	}

	if (ret != 0 || stop_err != 0 || overflow != 0U || sum.faulted ||
	    hdr->magic != ZVISOR_BENCH_SHM_MAGIC || strstr(buf, cfg->pass_substr) == NULL) {
		printk("ZVISOR BENCHMARK FAILED: ret=%d stop=%d ovf=%" PRIu32
		       " fault=%d magic=0x%" PRIx32 " len=%" PRIu32 "\n",
		       ret, stop_err, overflow, sum.faulted ? 1 : 0, hdr->magic, captured_len);
		return -EIO;
	}

	printk("ZVISOR BENCHMARK COMPLETE\n");
	return 0;
}
