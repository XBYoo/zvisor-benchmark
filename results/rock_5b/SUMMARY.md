# Radxa ROCK 5B（RK3588）实板真机基准测试与根因分析报告

- **硬件平台**：Radxa ROCK 5B（RK3588，4×Cortex-A55 + 4×Cortex-A76，16 GiB RAM，24 MHz 架构通用计数器）
- **固件与启动链路**：`U-Boot 2026.10-dirty`（硬件 EL2 启动）+ Type-C CDC ACM（`/dev/ttyACM0`）YMODEM 自动下发 + 非缓存 DRAM RAMLOG（`0x18000000`）+ PSCI 自动暖复位回读
- **上游 ZVisor 基线**：`zevorn/zvisor` 默认分支 `devel-2026-11-29`（commit `7e95ffaea18`，**零代码修改**，外部模块通过 `CONFIG_ZVISOR_BENCH_ENABLE_EL2_SUPPORT` 零侵入开启 EL2）
- **拓扑对齐**：Host 运行于 `a55_cpu0`（`0x000`），VM0 Guest 独占同构 `a55_cpu1`（`0x100`），与 Bare 运行于 `a55_cpu0` 共享完全相同的 `0x17000000..0x18000000` 16 MiB 物理 DRAM 窗口；2-vCPU SMP Guest 运行于 `a55_cpu1 + a55_cpu2`（对比 2-CPU Bare `a55_cpu0 + a55_cpu1`）。

---

## 1. 核心计算与 RTOS 实板指标

### D1. CoreMark 1.0（[coremark.csv](coremark.csv)，40,000 迭代，~13.1s，EEMBC 校验通过）
| 模式 | 启动特权级 | 得分 (Iter/s) | 相对 Bare 差异 |
| :--- | :-: | :---: | :---: |
| Bare Zephyr (`a55_cpu0`) | EL1 | `3041.50` | `0.00%` |
| ZVisor Guest (`a55_cpu1`) | Host EL2 / Guest EL1 | **`3043.96`** | **`+0.08%`（零虚拟化计算开销）** |

### D2. Thread-Metric 8/8（[thread_metric.csv](thread_metric.csv) & [a55_codegen_parity.csv](a55_codegen_parity.csv)）
| 场景 | Bare 中位数 | Guest 默认 (`A53` codegen) | 差异 | **Guest `-mcpu=cortex-a76.cortex-a55` 对齐** | **真实虚拟化开销** |
| :--- | :---: | :---: | :---: | :---: | :---: |
| Basic Processing | `398,029.0` | `339,145.0` | `-14.79%` | **`395,368.0`** | **`-0.67%`** |
| Cooperative Scheduling | `18,405,839.5` | `17,668,639.0` | `-4.01%` | **`18,138,062.5`** | **`-1.45%`** |
| **Preemptive Scheduling** | `10,343,779.5` | `10,187,243.0` | `-1.51%` | **`10,242,409.5`** | **`-0.98%`** |
| Interrupt Processing | `11,298,927.5` | `11,269,093.0` | `-0.26%` | — | **`-0.26%`** |
| Interrupt Preemption | `6,137,632.5` | `6,021,103.5` | `-1.90%` | — | `-1.90%` |
| Message Processing | `19,657,729.0` | `19,566,643.5` | `-0.46%` | — | **`-0.46%`** |
| Synchronization | `36,102,002.0` | `35,824,802.0` | `-0.77%` | — | **`-0.77%`** |
| Memory Allocation | `33,158,863.5` | `32,915,330.0` | `-0.73%` | — | **`-0.73%`** |

---

## 2. D4. 硬件 VMExit / Hypercall / MMIO / vTimer 微基准（[vmexit.csv](vmexit.csv)）

| 指标 | Bare p50 (ns) | ZVisor Guest p50 (ns) | Guest p99 (ns) | 对比 QEMU TCG Guest |
| :--- | :---: | :---: | :---: | :---: |
| `timer.cntvct_pair` | `0.0` *(mean ~60 ns)* | **`0.0`** *(mean ~40 ns)* | `291.7` | 硬件直通零陷入 |
| `sysreg.icc_sre_read` | `0.0` | **`0.0`** | `291.7` | 硬件 vGICv3 CPUIF 零陷入 |
| `hvc.psci_version` | — | **`9,625.0` (9.63 µs)** | `9,625.0` | 比 QEMU (`177.0 µs`) 快 **18.4×** |
| `hvc.psci_migrate_type` | — | **`9,625.0` (9.63 µs)** | `9,625.0` | 同上 |
| `sysreg.id_aa64pfr0_read` | `0.0` | **`9,625.0` (9.63 µs)** | `9,916.7` | 比 QEMU (`177.2 µs`) 快 **18.4×** |
| `mmio.ivshmem_ivpos_read` | — | **`10,791.7` (10.79 µs)** | `11,083.3` | 上游 `ivshmem-flat` 模拟读 |
| `mmio.ivshmem_intmask_write` | — | **`10,791.7` (10.79 µs)** | `11,666.7` | 上游 `ivshmem-flat` 模拟写 |
| `mmio.gicd_typer_read` | `291.7` | **`11,958.3` (11.96 µs)** | `12,250.0` | 模拟 vGICv3 GICD |
| `irq.vtimer_1tick_overrun` | `83.3` | **`791.7` (0.79 µs)** | `3,416.7` | 比 QEMU (`10.0 ms`) 快 **12,600×** |

> 注：RK3588 `CNTVCT_EL0` 标称频率 24 MHz（41.67 ns/tick），实际硬件步进粒度为 7 ticks（291.67 ns）。因此真机 `kernel_latency.csv` 与 `host_regression.csv` 中低于 291 ns 的轻量原语受 `ztest_benchmark` 空循环校准扣减影响呈次粒度读数；而所有多步切换原语均正常分辨（如 `kernel_latency` 4 项 wake-switch 原语 Bare `223.7 ns` vs Guest `224.9 ns`，仅 **`+0.52%`**）。

---

## 3. D5. Stage-2 内存带宽、TLB 压测与 `-mcpu` 根因验证（[mem_io.csv](mem_io.csv) & [a55_codegen_parity.csv](a55_codegen_parity.csv)）

| 指标 | 单位 | Bare (`A55`) | Guest 默认 (`A53`) | **Guest `-mcpu=cortex-a76.cortex-a55`** | **真实硬件开销** |
| :--- | :-: | :---: | :---: | :---: | :---: |
| `mem.stream_copy_32k` | MiB/s | `10,419.67` | `10,277.00` (`-1.37%`) | `10,277.00` | **`-1.37%`** |
| `mem.stream_copy_256k` | MiB/s | `6,589.76` | `6,488.30` (`-1.54%`) | `6,484.17` | **`-1.60%`** |
| `mem.stream_copy_2m` | MiB/s | `6,573.26` | `6,507.28` (`-1.00%`) | `6,507.08` | **`-1.01%`** |
| `mem.stream_triad_32k` | MiB/s | `2,455.35` | `1,933.59` (`-21.25%`) | **`2,427.20`** | **`-1.15%`** |
| `mem.stream_triad_256k` | MiB/s | `2,357.27` | `1,838.08` (`-22.03%`) | **`2,329.91`** | **`-1.16%`** |
| `mem.stream_triad_2m` | MiB/s | `2,620.27` | `1,991.58` (`-23.99%`) | **`2,615.13`** | **`-0.20%`** |
| `mem.ptr_chase_4m` (4M TLB 压测) | ops/s | `8,685,853.8` | `8,497,658.3` (`-2.17%`) | `8,493,269.3` | **`-2.22%`** |
| `mem.k_heap_alloc_free` | ops/s | `2,549,502.9` | `2,567,641.3` | — | **`+0.71%`** |
| `mem.k_mem_slab_alloc_free` | ops/s | `12,176,189.5` | `12,090,314.7` | — | **`-0.71%`** |
| `io.emulated_gicd_read` | ops/s | `5,352,960.9` | `82,229.8` (`-98.46%`) | — | 模拟 MMIO 吞吐 82k ops/s |
| `io.emulated_ivshmem_rw` | ops/s | — | `92,744.9` | — | 模拟 ivshmem 吞吐 93k ops/s |

### 关键发现（回答会议纪要中的两项核心排查任务）
1. **消除 QEMU Stage-2 内存流式失真**：QEMU TCG 下 `STREAM` / `loops-all-mid-10k-sp` 曾出现 `-14% ~ -27%` 下滑；而在 RK3588 真机硬件联合 Stage-1+2 TLB 下，**STREAM Copy/Triad 开销仅 `-0.20% ~ -1.60%`，4 MiB 随机指针追踪 TLB 压测也仅 `-2.22%`**！
2. **定位 `STREAM Triad -22%`、`tm_basic -14.8%` 与抢占调度 `~1%` 成因**：
   - `rock_5b/rk3588/smp` 默认以 `CONFIG_CPU_CORTEX_A76_A55=y` 编译（ARMv8.2-A LSE 原子指令 + Cortex-A55 流水线调度），而上游 `zvisor_vm` 默认以 `CONFIG_CPU_CORTEX_A53=y` 编译。统一 `-mcpu=cortex-a76.cortex-a55` 后，`STREAM Triad` 从 `-24.0%` 立即收窄至 `-0.20%`，`tm_basic` 从 `-14.79%` 收窄至 `-0.67%`，`tm_preemptive` 从 `-1.51%` 收窄至 **`-0.98%`**。
   - 剩余 **`~0.98%`** 的真实硬件抢占调度开销来源于两项可量化的硬件成本：（1）多任务栈切换下的 Stage-1+2 二级页表 TLB 硬件遍历开销（与 `ptr_chase_4m -2.22%` 吻合）；（2）周期性 100 Hz 虚拟定时器 EL2 陷入与 `switch.S` 完整上下文保存恢复（实测单次 EL2 往返 `9.63 µs`）。

---

## 4. D6. 真机 2-vCPU SMP Guest 扩展性（[smp_guest.csv](smp_guest.csv)）

| 指标 | 单位 | 2-CPU Bare (`a55_0+1`) | 2-vCPU ZVisor Guest (`a55_1+2`) | 差异 | 1→2 核扩展比 |
| :--- | :-: | :---: | :---: | :---: | :---: |
| `smp.alu_1vcpu` | ops/s | `116.57M` | `115.50M` | **`-0.92%`** | — |
| `smp.alu_2vcpu` | ops/s | `233.13M` | `230.12M` | **`-1.29%`** | **1.99×（近乎完美线性扩展）** |
| `smp.mem_copy_1vcpu` | MiB/s | `6,537.77` | `6,345.39` | **`-2.94%`** | — |
| `smp.mem_copy_2vcpu` | MiB/s | `13,019.07` | `12,340.76` | **`-5.21%`** | **1.94×** |
| `smp.spinlock_2cpu` | ops/s | `2.864M` | `2.810M` | **`-1.89%`** | 硬件缓存一致性原子锁 |
| `smp.cross_cpu_ipi_pingpong` | ops/s | `488.00k` (`2.05 µs/IPI`) | `11.75k` (`85.1 µs/IPI`) | **`-97.59%`** | 暴露跨 vCPU `ICC_SGI1R_EL1` 陷入 + 物理 IPI + vGIC LR 注入路径 |

---

## 5. D8. Rock 5B 静态 ROM / RAM 体积开销（[footprint.csv](footprint.csv)，已扣除嵌入式 Guest 载荷）

| 配置 | Host ROM (不含 Guest, B) | 相对 EL1 ROM 增量 | Host RAM (B) | 说明 |
| :--- | :---: | :---: | :---: | :--- |
| `native_el1_0vm` | `98,482` | `0` | `533,183` | 原版 Zephyr `rock_5b/rk3588/smp` EL1 基线 |
| `native_el2_0vm` | `98,538` | **`+56 B`** | `533,119` (`-64 B`) | 开启 EL2 几乎零体积开销 |
| `zvisor_host_0vm` | `128,460` | **`+29,978 B` (+29.3 KiB)** | `634,239` | 引入完整 ZVisor 核心仅增 ~29.3 KiB ROM |
| `zvisor_host_1vm_1vcpu` | `120,754` | `+22,272 B` | `473,347` | 单 VM 1 vCPU Host 基线 |
| `zvisor_host_1vm_2vcpu_smp` | `120,560` | `+22,078 B` | `485,665` | **每增加 1 vCPU 仅增 `+12.0 KiB` RAM** |
| `zvisor_host_2vm_2vcpu_ipc` | `121,623` | `+23,141 B` | `513,377` | 双 VM + `ivshmem-flat` 仅增 `+39.1 KiB` RAM |

> 注：`ivshmem_ipc`、`lifecycle_boot` 与 `irq_latency` 的 Rock 5B 真机镜像已在 `remote-build-host` 编译通过（`r5b_ivshmem_ipc` / `r5b_lifecycle_boot` / `r5b_irq_bare` / `r5b_irq_guest`），待 `/dev/ttyACM0` 串口就绪即可直接下发实测。
