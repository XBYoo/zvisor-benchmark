# ZVisor Out-of-Tree Benchmark Module (`zvisor-benchmark`)

本项目是 **ZVisor Hypervisor** 的独立 **Zephyr 外部模块（Out-of-Tree Zephyr Module）** 与自动化基准测试仓库，专门针对 `zevorn/zvisor` 上游最新默认分支（当前为 `devel-2026-11-29`，commit `7e95ffaea18`）设计。

## 核心设计原则

1. **零侵入上游 ZVisor 代码**：
   - 通过 [zephyr/module.yml](zephyr/module.yml) 注册为外部模块，不修改 `zephyr` / `zvisor` 仓库中的任何代码（`arch/`、`subsys/`、`include/`、`drivers/`、`boards/` 均保持完全干净）。
   - 仅调用 ZVisor 公开头文件 `<zephyr/zvisor/zvisor.h>`（`zvisor_boot_status_get`、`zvisor_vm_foreach`、`zvisor_vm_status_get`、`zvisor_vm_stop`）。
   - 适配上游 `devel-2026-11-29` 移除模拟 UART console 的演进策略，Guest 通过零陷入共享内存环形缓冲 `bench-shm`（[lib/bench_guest_shm.c](lib/bench_guest_shm.c)）向 Host（[lib/bench_host.c](lib/bench_host.c)）回传输出，完全消除测试期间的模拟串口陷入干扰。
   - 针对上游尚未在 `boards/radxa/rock_5b/Kconfig` 勾选 `ARM64_KERNEL_EL2_SUPPORTED` 的情况，通过外部模块 [Kconfig](Kconfig) 中的 `CONFIG_ZVISOR_BENCH_ENABLE_EL2_SUPPORT` 实现零侵入解锁。

2. **覆盖全部 7 大评估维度（D1–D7）**：
   详见 [MATRIX.md](MATRIX.md)，涵盖整型/硬件浮点、RTOS 宏基准、30 项内核原语、原版 Zephyr vs Host 回归与 `PIN_ONLY` 拆解、VMExit/Hypercall/直通 vs 模拟 MMIO 微基准、Stage-2 内存带宽/TLB/I/O、多 VM（含 2 VM 3 vCPU 与 Host+VM0 共驻）与 2-vCPU SMP Guest，以及与 **Xen 4.20.4 ARM64 Dom0less** 的横向对比。

3. **远端编译 + 真机闭环**：
   - **远端编译与 QEMU/Xen 运行**：统一在远端服务器 `remote-build-host`（Podman `zephyr-builder:1.0.1-r5` 容器）执行，并通过 `/proc/stat` 采样自动筛选 0% 负载物理核与 `taskset` 绑核。
   - **Radxa ROCK 5B（RK3588）实板自动化闭环**：通过纯 Python YMODEM（[scripts/rock5b_runner.py](scripts/rock5b_runner.py)）经由 Type-C U-Boot CDC ACM（`/dev/ttyACM0`）下发带 `flags |= 0x8` 的主线 U-Boot `uImage`，由 [lib/bench_ramlog.c](lib/bench_ramlog.c) 镜像输出至非缓存 DRAM（`0x18000000`）并在结束后自动触发 PSCI 暖复位，回到 U-Boot 自动回读日志并解析生成 CSV。

## 仓库目录结构

```text
zvisor-benchmark/
├── zephyr/module.yml          # Zephyr 外部模块声明（cmake/kconfig/dts_root）
├── CMakeLists.txt             # 公共库 zvisor_benchmark 构建定义
├── Kconfig                    # 外部模块配置项（PAYLOAD/SHM/HOST/RAMLOG/EL2解锁）
├── include/zvisor_bench/      # 公共头文件（host/payload/shm_console/ramlog）
├── lib/                       # 公共运行时实现（零陷入 SHM、Host 采集器、RAMLOG）
├── common/                    # QEMU & ROCK 5B 共用 overlay/dtsi/conf、bare_boot.S、Xen 配置
├── dts/bindings/              # 外置设备绑定（arm,pl031、qemu,ivshmem-flat）
├── suites/                    # 9 个独立可运行测试套件
│   ├── coremark/              # D1: EEMBC CoreMark 1.0（CPU1 独立核 & CPU0 共驻）
│   ├── coremark_pro/          # D1: EEMBC CoreMark-PRO（4 个 FP32/FP64 硬件浮点）
│   ├── thread_metric/         # D2: Eclipse Thread-Metric（全部 8 个 RTOS 场景）
│   ├── kernel_latency/        # D2: Zephyr kernel_latency（30 项内核原语延迟）
│   ├── host_regression/       # D3: Native EL1 / EL2 / EL2 PIN_ONLY / ZVisor Host 回归
│   ├── vmexit/                # D4: HVC / sysreg / GICD & ivshmem 模拟 vs PL031 直通 / vTimer
│   ├── mem_io/                # D5: STREAM 32K/256K/2M / 4M TLB 指针追踪 / 分配器 / MMIO I/O
│   ├── multi_vm/              # D6: 2 VM 2 vCPU（静默/压测/CPU0共驻）+ 2 VM 3 vCPU 并发
│   ├── smp_guest/             # D6: 单 VM 2-vCPU SMP（跨核 IPI、自旋锁、1→2核扩展性）
│   ├── ivshmem_ipc/           # D8: 双 VM ivshmem-flat 共享内存轮询/门铃中断 RTT 与拷贝吞吐
│   ├── lifecycle_boot/        # D8: VM 冷启动/热重启与 create/start/stop/reset/destroy 延迟
│   └── irq_latency/           # D8: 硬实时定时器 ISR 入口延迟、ISR→线程唤醒与 WCET
├── scripts/                   # 自动化执行引擎与单元测试
│   ├── common.py              # 远端同步/编译/绑核/主机审计/Kconfig 对齐/解析器
│   ├── run_bench.py           # 统一 CLI（--target qemu | rock5b）
│   ├── footprint.py           # D8: Native vs ZVisor Host 静态 ROM/RAM 体积采集
│   ├── xen_runner.py          # D7: Xen 4.20.4 ARM64 Dom0less 横向对比引擎
│   ├── rock5b_runner.py       # 纯 Python YMODEM + U-Boot CDC ACM + RAMLOG 真机引擎
│   └── tests/                 # 解析器、Kconfig 对齐与 uImage 生成单元测试
└── results/
    ├── qemu_cortex_a53/       # QEMU + Xen 4.20 全量基线数据与 SUMMARY.md
    └── rock_5b/               # Radxa ROCK 5B（RK3588）真机全量数据与 SUMMARY.md
```

## 快速开始

### 1. 运行单元测试
```bash
python3 -m unittest discover -s scripts/tests -v
```

### 2. 在远端 `remote-build-host` 运行全部 QEMU + Xen 4.20 基准（D1–D7）
```bash
python3 scripts/run_bench.py --target qemu --suites all --runs 3
```
或运行指定套件：
```bash
python3 scripts/run_bench.py --target qemu --suites coremark,vmexit,mem_io,xen --runs 3
```

### 3. 在 `remote-build-host` 编译并通过本地 Type-C 在 Rock 5B 实板运行
确认 Rock 5B 停留在 U-Boot 提示符且 `/dev/ttyACM0` 已识别后：
```bash
python3 scripts/run_bench.py --target rock5b --suites coremark,vmexit,thread_metric,kernel_latency,host_regression,mem_io
```

## 实测基线汇总

- **QEMU Cortex-A53 & Xen 4.20 横向对比报告**：见 [results/qemu_cortex_a53/SUMMARY.md](results/qemu_cortex_a53/SUMMARY.md)
- **Radxa ROCK 5B（RK3588）真机实测与根因分析报告**：见 [results/rock_5b/SUMMARY.md](results/rock_5b/SUMMARY.md)
