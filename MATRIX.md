# ZVisor Benchmark 测试矩阵与评估方法论（D1–D7）

本文档对应项目周会评审决议，围绕核心问题设计评估矩阵：**向 Zephyr 上游证明引入 ZVisor 不会导致原版 Zephyr 性能退化，且虚拟化与隔离开销清晰、可控、可复现。**

## 1. 测试矩阵总览

| 维度 | 目标问题 | 套件路径 | 对比配置 | QEMU 状态 | Rock 5B 真机状态 |
| :-: | :--- | :--- | :--- | :-: | :-: |
| **D1** | 纯计算与硬件 FP32/FP64 虚拟化基线 | `suites/coremark`<br>`suites/coremark_pro` | Bare vs ZVisor Guest（含 CPU0 共驻）；4 个 CoreMark-PRO 浮点 `-v1 fails=0` | ✅ 实测通过 | ✅ CoreMark 实测通过 |
| **D2** | RTOS 宏吞吐与细粒度内核原语 | `suites/thread_metric`<br>`suites/kernel_latency` | 8/8 Thread-Metric；30 项 Zephyr `kernel_latency` 原语 | ✅ 实测通过 | ✅ 8/8 + 30/30 实测通过 |
| **D3** | 原版 Zephyr vs 集成 ZVisor 后的 Host 回归 | `suites/host_regression` | Native EL1 vs Native EL2 vs EL2 `PIN_ONLY` vs ZVisor Host EL2 | ✅ 实测通过 | ✅ 实测通过 |
| **D4** | 单一虚拟化机制微基准（陷入 vs 直通） | `suites/vmexit` | `cntvct`、`HVC` PSCI、`MRS` 陷入、GICD / `ivshmem-flat` 模拟 vs `pl031` 直通、vTimer 抖动 | ✅ 实测通过 | ✅ 实测通过 |
| **D5** | Stage-2 内存带宽/TLB 与持续 I/O | `suites/mem_io` | STREAM Copy/Triad（32K/256K/2M）、4M 随机指针追踪、`k_heap`/`k_mem_slab`、模拟 vs 直通 MMIO | ✅ 实测通过 | ✅ 实测通过（含 `-mcpu` 对齐） |
| **D6** | 多核与多 VM 并发隔离与扩展性 | `suites/multi_vm`<br>`suites/smp_guest` | 2 VM 2 vCPU（静默/压测/CPU0 共驻）、2 VM 3 vCPU 并发；单 VM 2-vCPU SMP | ✅ 实测通过 | ✅ 2-vCPU SMP 实测通过 |
| **D7** | 竞品横向对比 | `scripts/xen_runner.py` | Native vs ZVisor vs **Xen 4.20.4 ARM64 Dom0less**（CoreMark / Thread-Metric / `kernel_latency` / `vmexit`） | ✅ 实测通过 | 规划中（Linux/Xen 阶段） |
| **D8** | 对标 ZVM 官网专项（IPC / 生命周期 / 中断 WCET / 体积） | `suites/ivshmem_ipc`<br>`suites/lifecycle_boot`<br>`suites/irq_latency`<br>`scripts/footprint.py` | 双 VM `ivshmem-flat` 门铃 & 共享内存 RTT/吞吐；10 轮冷/热启动生命周期；500 样本硬实时 ISR WCET；ELF ROM/RAM 体积增量 | ✅ 实测通过 | ✅ 镜像已编通（待串口上板复测） |

## 2. 实验公平性与环境隔离规范

1. **同核同地址窗口对齐**：
   - QEMU：通过 [common/bare_boot.S](common/bare_boot.S) 将 Native Zephyr 固定启动到与 ZVisor Guest 相同的物理核（`cpu@1`）与物理地址窗口（`0x47000000`），并采用 `B -> G`、`G -> B` 交替成对运行消除时间漂移。
   - Rock 5B（RK3588）：Bare 与 ZVisor VM0 Guest 均运行在同构 Cortex-A55 核（`a55_cpu0` / `a55_cpu1`）与完全相同的物理 DRAM 窗口（`0x17000000..0x18000000`）。
2. **消除 I/O 干扰**：
   - Guest 禁用模拟 UART，全部输出先缓存在 `bench-shm` 共享内存区，测试完成后由 Host 统一打印。
3. **宿主机环境净化**：
   - `scripts/common.py` 在每次 QEMU/Xen 运行前对 `remote-build-host` 执行 150 ms `/proc/stat` 扫描，自动避开 CPU0 与繁忙 SMT 兄弟核，选择最空闲 NUMA 节点的独立物理核进行 `taskset` 绑定，并记录 CPU 调频策略（`performance`）与系统负载到 `metadata.json`。
4. **ISA / 编译器代码生成对齐（Rock 5B 实板重要发现）**：
   - `rock_5b/rk3588/smp` 默认选中 `CONFIG_CPU_CORTEX_A76_A55=y`（ARMv8.2-A LSE + A55 调度），而 `zvisor_vm` 默认选中 `CONFIG_CPU_CORTEX_A53=y`（ARMv8.0-A LL/SC + A53 调度）。
   - 在真机对比中必须为 `zvisor_vm` Guest 配置 `CONFIG_COMPILER_OPT="-mcpu=cortex-a76.cortex-a55"`，否则会在 `STREAM Triad`（`-22%`）和 `Thread-Metric Basic`（`-14.8%`）中引入纯编译器代码生成偏差；对齐后两者开销立刻收敛至 **`-0.20% ~ -1.16%`** 与 **`-0.67%`**。
