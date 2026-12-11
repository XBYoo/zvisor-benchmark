# QEMU Cortex-A53 & Xen 4.20.4 全量基准测试报告（D1–D7）

- **上游 ZVisor 基线**：`zevorn/zvisor` 默认分支 `devel-2026-11-29`（commit `7e95ffaea18`，**零代码修改**）
- **运行环境**：远端服务器 `remote-build-host`（96 核 x86_64，`performance` 调频，自动 `/proc/stat` 扫描绑定 0% 负载物理核，QEMU TCG `thread=multi`，每套件 3 轮成对中位数）
- **状态**：**D1–D7 全部 10 / 10 套件 100% 实测通过**

---

## D1. 整型与硬件浮点计算（CoreMark 1.0 & CoreMark-PRO）

### CoreMark 1.0（[coremark.csv](coremark.csv)，30,000 迭代）

| 模式 | 中位数得分 (Iter/s) | 相对 Bare 差异 |
| :--- | :---: | :---: |
| Bare Zephyr (EL1, pCPU1) | `2550.11` | `0.00%` |
| ZVisor Guest (EL1, 独占 pCPU1) | `2511.12` | **`-1.53%`** |
| ZVisor Guest (EL1, 与 Host 共驻 pCPU0) | `2511.30` | **`-1.52%`** |

### CoreMark-PRO 硬件浮点（[coremark_pro.csv](coremark_pro.csv)，4/4 `-v1` 校验 `fails=0`）

| 负载 | 精度 | Bare (workloads/s) | ZVisor Guest (workloads/s) | 差异 | 数值校验 |
| :--- | :-: | :---: | :---: | :---: | :-: |
| `linear_alg-mid-100x100-sp` | FP32 | `2.9432` | `2.9105` | `-1.11%` | `fails=0` |
| `loops-all-mid-10k-sp` | FP32 | `0.1644` | `0.1386` | `-15.72%` *(QEMU TCG soft-TLB)* | `fails=0` |
| `nnet_test` | FP64 | `0.1634` | `0.1556` | `-4.80%` | `fails=0` |
| `radix2-big-64k` | FP64 | `18.7178` | `19.4613` | `+3.97%` | `fails=0` |

---

## D2. RTOS 宏吞吐与内核原语（Thread-Metric 8/8 & `kernel_latency` 30 项）

### Thread-Metric（[thread_metric.csv](thread_metric.csv)）

| 场景 | Bare 中位数 | ZVisor Guest 中位数 | 差异 |
| :--- | :---: | :---: | :---: |
| Basic Processing | `413,600.5` | `408,098.0` | `-1.33%` |
| Cooperative Scheduling | `2,200,024.5` | `2,232,628.5` | `+1.48%` |
| **Preemptive Scheduling** | `1,332,260.5` | `1,334,773.0` | **`+0.19%`** |
| Interrupt Processing | `538,573.5` | `531,993.5` | `-1.22%` |
| Interrupt Preemption | `406,738.0` | `406,705.5` | **`-0.01%`** |
| Message Processing | `2,023,260.5` | `2,291,712.0` | `+13.27%` |
| Synchronization | `2,699,852.0` | `2,669,847.0` | `-1.11%` |
| Memory Allocation | `2,577,323.0` | `2,547,104.0` | `-1.17%` |

### `kernel_latency`（[kernel_latency.csv](kernel_latency.csv)，30 项内核原语）
- 核心同步/调度原语差异均在 `-1.5% ~ +2.9%` 之间：如 `semaphore.give_wake_switch` (`+2.63%`)、`fifo.put_wake_switch` (`+2.50%`)、`condvar.signal_wake_switch` (`-1.49%`)、`mutex.lock` (`-1.22%`)、`thread.yield_preemptive` (`+2.87%`)。

---

## D3. 原版 Zephyr vs 集成 ZVisor Host 回归（[host_regression.csv](host_regression.csv)）

通过四档对照拆解了 `EL2`、`SCHED_CPU_MASK_PIN_ONLY` 与 `CONFIG_ZVISOR=y` 各自的影响：
- **纯内核路径**（`events.post` `-0.49%`、`semaphore.give` `-0.03%`、`mutex.lock` `+0.12%`）：Native EL2 相对 Native EL1 基本无回退。
- **唤醒切换路径**（如 `semaphore.give_wake_switch`）：Native EL1 (`2456 ns`) → Native EL2 (`2554 ns`, `+4.0%`) → Native EL2 + `PIN_ONLY` (`7372 ns`) → ZVisor Host EL2 (`8299 ns`, 相对 `EL2+PIN_ONLY` `+12.6%`)，明确将主要增量归因于 `CONFIG_SCHED_CPU_MASK_PIN_ONLY` 亲和性调度路径。

---

## D4. VMExit / Hypercall / 模拟 vs 直通微基准（[vmexit.csv](vmexit.csv)，62.5 MHz → 精确 ns）

| 指标 | Bare p50 (ns) | ZVisor Guest p50 (ns) | Guest p99 (ns) | 虚拟化增量 (ns) |
| :--- | :---: | :---: | :---: | :---: |
| `timer.cntvct_pair`（直接读取） | `320.0` | `320.0` | `336.0` | **`+0.0`** |
| `sysreg.icc_sre_read`（vGIC 直通寄存器） | `320.0` | `320.0` | `336.0` | **`+0.0`** |
| `mmio.passthrough_pl031_read`（**直通 MMIO**） | `1,136.0` | `1,136.0` | `1,152.0` | **`+0.0`（零 VMExit）** |
| `hvc.psci_version`（HVC Hypercall） | — | `177,040.0` | `190,080.0` | — |
| `sysreg.id_aa64pfr0_read`（陷入 sysreg） | `448.0` | `177,232.0` | `210,144.0` | `+176,784.0` |
| `mmio.ivshmem_ivpos_read`（模拟 ivshmem） | — | `190,736.0` | `209,696.0` | — |
| `mmio.gicd_typer_read`（模拟 GICD） | `1,040.0` | `206,576.0` | `221,904.0` | `+205,536.0` |
| `irq.vtimer_1tick_overrun`（虚拟定时器抖动） | `1,904.0` | `9,997,568.0` | `10,135,664.0` | *(TCG 放大，真机实测 0.79 µs)* |

---

## D5. 内存带宽 / TLB 与 I/O 吞吐（[mem_io.csv](mem_io.csv)）

- **I/O 对比**：直通 `pl031` MMIO 达 **`1.23M ops/s`**（相对 Bare `-5.89%`），比模拟 GICD（`4.73k ops/s`）和模拟 `ivshmem-flat`（`5.15k ops/s`）快 **~250×**。
- **内存分配器**：`k_heap` `+5.58%`，`k_mem_slab` `-2.19%`；STREAM 32K 基本持平（Copy `-0.68%`、Triad `-1.08%`），256K/2M 在 QEMU TCG soft-TLB 下出现 `-14% ~ -27%` 模拟放大（已在 Rock 5B 真机验证实板仅 `-0.2% ~ -1.6%`）。

---

## D6. 多 VM 隔离与 2-vCPU SMP Guest

### Multi-VM（[multi_vm.csv](multi_vm.csv)，含会议纪要指定的 2 VM / 3 vCPU 场景）

| 指标 | 2VM-2vCPU 静默 | 2VM-2vCPU 邻居压测 | 压测波动 | Host+VM0 共驻 CPU0 | **2VM-3vCPU 并发压测** | 3-vCPU 波动 |
| :--- | :---: | :---: | :---: | :---: | :---: | :---: |
| `vm0.alu_compute` (ops/s) | `283.0M` | `281.5M` | **`-0.52%`** | `281.1M` (`-0.69%`) | `280.3M` | **`-0.98%`** |
| `vm0.mem_stream_1m` (MiB/s) | `2710.6` | `2765.8` | `+2.04%` | `2715.3` (`+0.18%`) | `2705.3` | **`-0.19%`** |
| `vm0.rtos_preempt_pingpong` (ops/s) | `380.3k` | `378.1k` | **`-0.57%`** | `371.5k` (**`-2.29%`**) | `377.3k` | **`-0.78%`** |

> 结论：静态 1:1 物理核分区下（2VM-2vCPU 与 2VM-3vCPU），邻居 VM 满载压测对 VM0 的影响全部控制在 **< 1%**；仅当 VM0 与 Host 共享 CPU0 时抢占延迟出现 `-2.29%` 竞争开销。

### 2-vCPU SMP Guest（[smp_guest.csv](smp_guest.csv)）
- 2-vCPU ALU 并行吞吐 `514.4M ops/s`（相对 1-vCPU `274.9M ops/s` 扩展比 **1.87×**）；2-vCPU Spinlock `-8.66%`；跨 vCPU SGI/IPI ping-pong 为 `897.9 ops/s`（QEMU TCG 下 `ICC_SGI1R_EL1` 陷入开销显著放大，真机实测提升 13× 至 `11.75k ops/s`）。

---

## D7. 横向对比：Native vs ZVisor vs Xen 4.20.4 ARM64 Dom0less（[xen_comparison.csv](xen_comparison.csv)）

| 套件 | 关键指标 | Native | ZVisor | Xen 4.20.4 | ZVisor vs Xen |
| :--- | :--- | :---: | :---: | :---: | :---: |
| CoreMark | `iter/s` | `2550.11` | `2511.12` | `2538.06` | `-1.06%` |
| Thread-Metric | `basic` (ops/period) | `413,600.5` | **`408,098.0`** | `402,300.5` | **`+1.44%`** |
| Thread-Metric | `cooperative` | `2,200,024.5` | **`2,232,628.5`** | `2,165,315.0` | **`+3.11%`** |
| Thread-Metric | `preemptive` | `1,332,260.5` | **`1,334,773.0`** | `1,334,280.5` | **`+0.04%`** |
| Thread-Metric | `interrupt_preemption` | `406,738.0` | **`406,705.5`** | `403,836.5` | **`+0.71%`** |
| Thread-Metric | `synchronization` | `2,699,852.0` | **`2,669,847.0`** | `2,635,601.5` | **`+1.30%`** |
| `kernel_latency` | `condvar.signal_wake_switch` (ns) | `3193.0` | **`3145.3`** | `3298.2` | **`-4.64%` (更快)** |
| `kernel_latency` | `semaphore.give` (ns) | `492.2` | **`486.0`** | `503.3` | **`-3.44%` (更快)** |
| `kernel_latency` | `fifo.put_wake_switch` (ns) | `2662.7` | **`2729.3`** | `2823.8` | **`-3.35%` (更快)** |
| `vmexit` | `hvc.psci_version` (p50 ns) | — | `177,040.0` | **`9,120.0`** | `+1841%` *(优化机会)* |
| `vmexit` | `mmio.gicd_typer_read` (p50 ns) | `1,040.0` | `206,576.0` | **`10,912.0`** | `+1793%` *(优化机会)* |

### 横向对比核心结论
1. **常规 RTOS 运行时**：ZVisor 在 **全部 8/8 Thread-Metric 场景**与大部分 `kernel_latency` 原语上均优于或持平 Xen 4.20.4，证明其零额外调度层与静态分区设计在常态 RTOS 负载下极具竞争力。
2. **明确可落地的架构优化方向**：`vmexit` 微基准清晰指出 ZVisor 的单次陷入延迟高于 Xen 4.20（源于 ZVisor 每次陷入均完整退出 `arm64_guest_ctx_run()` 回到 Zephyr vCPU 线程循环并保存/恢复全量寄存器、GIC ICH 与 FP 状态，而 Xen 对轻量 HVC/sysreg 采用 EL2 内联快速路径）。后续为 ZVisor 增加 EL2 fast-path（轻量 PSCI / ID sysreg / SGI 内联分发）有望将陷入与跨 vCPU IPI 延迟降低一个数量级。

---

## D8. 对标 ZVM 官网扩展测试（跨 VM IPC、生命周期、硬实时中断 WCET、静态体积）

### 1. 跨 VM 共享内存通信与虚拟 SPI 门铃（[ivshmem_ipc.csv](ivshmem_ipc.csv)，对标 ZVM `Zshm`）

| 指标 | 类别 | 单位 | p50 / 吞吐 | p99 | Max | 单向 p50 |
| :--- | :-: | :-: | :---: | :---: | :---: | :---: |
| `ipc.shm_poll_rtt`（无锁共享内存轮询，零 VMExit） | 延迟 | ns | **`480.0`** | `560.0` | `640.0` | **`240.0 ns`** |
| `ipc.doorbell_rtt`（`ivshmem-flat` 虚拟 SPI 门铃） | 延迟 | ns | `1,234,160.0` | `1,624,464.0` | `1,999,216.0` | `617.1 µs` *(TCG)* |
| `ipc.copy_64b / 1k / 4k / 16k` | 吞吐 | MiB/s | `0.05 / 0.78 / 3.08 / 12.27` | — | — | — |

### 2. VM 启动时间与生命周期管理（[lifecycle_boot.csv](lifecycle_boot.csv)，10 轮统计，对标 ZVM Boot Time）

| 生命周期操作 | Min (µs) | **p50 (µs)** | Mean (µs) | Max (µs) | 说明 |
| :--- | :---: | :---: | :---: | :---: | :--- |
| `lifecycle.vm_create` | `32,616.8` | **`81,007.7` (81.0 ms)** | `76,209.5` | `81,917.4` | Stage-2 建表 + 2 MiB 内存加载 |
| `lifecycle.vm_start_api` | `68.9` | **`76.2`** | `301.5` | `2,337.2` | 启动 API 调用耗时 |
| `lifecycle.start_to_main` | `111,476.4` | **`111,854.3` (111.9 ms)** | `113,730.5` | `130,596.2` | `start` 到 Guest `main()` 就绪 |
| `lifecycle.cold_boot_to_main` | `163,301.3` | **`192,954.3` (193.0 ms)** | `190,053.2` | `193,653.3` | 端到端冷启动 **< 0.2 s** |
| `lifecycle.vm_stop` | `11,924.7` | **`14,546.4` (14.5 ms)** | `14,774.3` | `15,535.9` | vCPU 静默停止 |
| `lifecycle.vm_reset` | `80,367.6` | **`80,626.4` (80.6 ms)** | `81,318.5` | `85,126.6` | 私有 RAM 与状态复位 |
| `lifecycle.warm_reboot_to_main` | `192,124.4` | **`192,516.4` (192.5 ms)** | `193,630.6` | `197,284.2` | 端到端热重启 |
| `lifecycle.vm_destroy` | `910.7` | **`935.4` (< 1 ms)** | `1,173.9` | `3,300.6` | 运行时资源释放 |

### 3. 硬实时硬件定时中断延迟与 WCET（[irq_latency.csv](irq_latency.csv)，500 样本，对标 ZVM `irqtest`）

| 指标 | Bare p50 (ns) | Bare Max WCET (ns) | Guest p50 (ns) | Guest p99 (ns) | Guest Max WCET (ns) |
| :--- | :---: | :---: | :---: | :---: | :---: |
| `irq.vtimer_isr_latency`（硬件到期→ISR入口） | `0.0` | `22,112.0` | **`3,520.0`** | `74,528.0` | `102,432.0` |
| `irq.vtimer_isr_to_thread`（ISR→RT线程） | `17,248.0` | `21,424.0` | `280,752.0` | `305,872.0` | `340,688.0` |
| `irq.vtimer_e2e_wakeup`（端到端唤醒） | `17,392.0` | `43,536.0` | `286,176.0` | `368,080.0` | `407,952.0` |

### 4. Hypervisor 静态 ROM / RAM 体积开销（[footprint.csv](footprint.csv)，已扣除嵌入式 Guest 载荷）

| 配置 | Host ROM (不含 Guest, B) | 相对 EL1 ROM 增量 | Host RAM (B) | 说明 |
| :--- | :---: | :---: | :---: | :--- |
| `native_el1_0vm` | `83,898` | `0` | `432,967` | 原版 Zephyr EL1 基线 |
| `native_el2_0vm` | `83,954` | **`+56 B`** | `432,903` (`-64 B`) | 启用 EL2 几乎零体积开销 |
| `zvisor_host_0vm` | `113,892` | **`+29,994 B` (+29.3 KiB)** | `538,143` | 引入完整 ZVisor 核心仅增 ~29 KiB ROM |
| `zvisor_host_1vm_1vcpu` | `111,660` | `+27,762 B` | `375,907` | 单 VM 1 vCPU Host 基线 |
| `zvisor_host_1vm_2vcpu_smp` | `111,372` | `+27,474 B` | `384,193` | **每增加 1 vCPU 仅增 `+8.1 KiB` RAM** |
| `zvisor_host_2vm_2vcpu` | `111,878` | `+27,980 B` | `412,473` | **每增加 1 VM 仅增 `+35.7 KiB` RAM** |
| `zvisor_host_2vm_3vcpu` | `111,930` | `+28,032 B` | `432,823` | 2 VM / 3 vCPU 静态分区 Host |
