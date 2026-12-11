#!/usr/bin/env python3
# SPDX-FileCopyrightText: Copyright The Zephyr Project Contributors
# SPDX-License-Identifier: Apache-2.0

"""Unified CLI runner for the ZVisor out-of-tree Zephyr benchmark module (D1-D7).

Supports:
  - Remote build + host-pinned QEMU execution on remote-build-host (--target qemu)
  - Remote build + local Type-C U-Boot CDC ACM / RAMLOG silicon execution on Radxa ROCK 5B (--target rock5b)
  - Xen 4.20 ARM64 Dom0less horizontal comparison (suite: xen)
"""

from __future__ import annotations

import argparse
import json
import statistics
import sys
from datetime import datetime, timezone
from pathlib import Path
from typing import Any

if str(Path(__file__).resolve().parent) not in sys.path:
    sys.path.insert(0, str(Path(__file__).resolve().parent))

import common as bench
import footprint as fp_mod
import rock5b_runner as r5b
import xen_runner as xen

ALL_QEMU_SUITES = (
    "coremark",
    "coremark_pro",
    "thread_metric",
    "kernel_latency",
    "host_regression",
    "vmexit",
    "mem_io",
    "multi_vm",
    "smp_guest",
    "ivshmem_ipc",
    "lifecycle_boot",
    "irq_latency",
    "footprint",
    "xen",
)

ALL_ROCK5B_SUITES = (
    "coremark",
    "thread_metric",
    "kernel_latency",
    "host_regression",
    "vmexit",
    "mem_io",
    "smp_guest",
    "ivshmem_ipc",
    "lifecycle_boot",
    "irq_latency",
    "footprint",
)


def _alternating_pairs(repeats: int, run_bare, run_guest):
    bare_res, guest_res = [], []
    for rep in range(repeats):
        if rep % 2 == 0:
            bare_res.append(run_bare(rep))
            guest_res.append(run_guest(rep))
        else:
            guest_res.append(run_guest(rep))
            bare_res.append(run_bare(rep))
    return bare_res, guest_res


def _check_parity(ctx: bench.RemoteContext, bare_dir: str, guest_dir: str, label: str) -> list[str]:
    b_cfg = ctx.read_remote_file(f"{bare_dir}/zephyr/.config")
    g_cfg = ctx.read_remote_file(f"{guest_dir}/zephyr/.config")
    diffs = bench.check_kconfig_parity(b_cfg, g_cfg)
    if diffs:
        print(f"  [WARN] Kconfig parity diff in {label}: {diffs}", flush=True)
    return diffs


# ---------------------------------------------------------------------------
# QEMU Suites (D1-D7)
# ---------------------------------------------------------------------------

def run_qemu_coremark(ctx: bench.RemoteContext, out_dir: Path, repeats: int, iters: int = 30000) -> dict[str, Any]:
    print(f"[D1 CoreMark] Building Bare + ZVisor (iters={iters})...", flush=True)
    shim = ctx.build_bare_boot_shim(target_cpu=1, entry_addr=0x47000000)
    cm_src = f"{ctx.external}/coremark"

    bare_dir = ctx.west_build(
        "qemu_coremark_bare",
        "suites/coremark/payload",
        "qemu_cortex_a53",
        cmake_args=[
            "-DDTC_OVERLAY_FILE=/ws/zvisor-benchmark/common/bare.overlay",
            f"-DCOREMARK_SOURCE_DIR={cm_src}",
            f"-DCOREMARK_ITERATIONS={iters}",
        ],
    )
    guest_dir = ctx.west_build(
        "qemu_coremark_guest",
        "suites/coremark",
        "qemu_cortex_a53",
        sysbuild=True,
        cmake_args=[
            f"-Dcoremark_guest_CONFIG_ZVISOR_COREMARK_ITERATIONS={iters}",
        ],
    )
    cpu0_dir = ctx.west_build(
        "qemu_coremark_cpu0",
        "suites/coremark",
        "qemu_cortex_a53",
        sysbuild=True,
        cmake_args=[
            f"-Dcoremark_guest_CONFIG_ZVISOR_COREMARK_ITERATIONS={iters}",
            "-Dcoremark_EXTRA_CONF_FILE=/ws/zvisor-benchmark/suites/coremark/cpu0.conf",
            "-Dcoremark_EXTRA_DTC_OVERLAY_FILE=/ws/zvisor-benchmark/suites/coremark/boards/cpu0.overlay",
        ],
    )
    parity = _check_parity(ctx, bare_dir, f"{guest_dir}/coremark_guest", "coremark")

    bare_runs, guest_runs = _alternating_pairs(
        repeats,
        lambda _: bench.parse_coremark(
            ctx.run_qemu(
                kernel_elf=shim,
                loader_bin=f"{bare_dir}/zephyr/zephyr.bin",
                done_markers=("COREMARK BENCHMARK COMPLETE",),
            )
        ),
        lambda _: bench.parse_coremark(
            ctx.run_qemu(
                kernel_elf=f"{guest_dir}/coremark/zephyr/zephyr.elf",
                done_markers=(bench.ZVISOR_COMPLETE,),
            )
        ),
    )
    cpu0_runs = [
        bench.parse_coremark(
            ctx.run_qemu(
                kernel_elf=f"{cpu0_dir}/coremark/zephyr/zephyr.elf",
                done_markers=(bench.ZVISOR_COMPLETE,),
            )
        )
        for _ in range(repeats)
    ]

    b_med = statistics.median(r["score"] for r in bare_runs)
    g_med = statistics.median(r["score"] for r in guest_runs)
    c0_med = statistics.median(r["score"] for r in cpu0_runs)

    rows = [
        {
            "mode": "bare_cpu1",
            "iterations": iters,
            "median_iter_per_sec": f"{b_med:.2f}",
            "delta_vs_bare_pct": "0.00",
        },
        {
            "mode": "zvisor_guest_cpu1",
            "iterations": iters,
            "median_iter_per_sec": f"{g_med:.2f}",
            "delta_vs_bare_pct": f"{bench.pct_delta(g_med, b_med):+.2f}",
        },
        {
            "mode": "zvisor_guest_cpu0_colocated",
            "iterations": iters,
            "median_iter_per_sec": f"{c0_med:.2f}",
            "delta_vs_bare_pct": f"{bench.pct_delta(c0_med, b_med):+.2f}",
        },
    ]
    bench.write_csv(out_dir / "coremark.csv", list(rows[0].keys()), rows)
    return {"bare_median": b_med, "guest_median": g_med, "cpu0_median": c0_med, "parity": parity, "rows": rows}


def run_qemu_coremark_pro(ctx: bench.RemoteContext, out_dir: Path, repeats: int) -> dict[str, Any]:
    print("[D1 CoreMark-PRO] Running 4 FP32/FP64 workloads...", flush=True)
    shim = ctx.build_bare_boot_shim(target_cpu=1, entry_addr=0x47000000)
    cmpro_src = f"{ctx.external}/coremark-pro"
    rows = []
    summary = {}

    for key, (sym, wld_name, label, fp_bits, iters) in bench.COREMARK_PRO_WORKLOADS.items():
        print(f"  -> {wld_name} (FP{fp_bits}, iters={iters})", flush=True)
        bare_dir = ctx.west_build(
            f"qemu_cmpro_{key}_bare",
            "suites/coremark_pro/payload",
            "qemu_cortex_a53",
            cmake_args=[
                "-DDTC_OVERLAY_FILE=/ws/zvisor-benchmark/common/bare_16m.overlay",
                f"-DCOREMARK_PRO_SOURCE_DIR={cmpro_src}",
                f"-DCONFIG_{sym}=y",
                f"-DCONFIG_ZVISOR_CMPRO_ITERATIONS={iters}",
            ],
        )
        guest_dir = ctx.west_build(
            f"qemu_cmpro_{key}_guest",
            "suites/coremark_pro",
            "qemu_cortex_a53",
            sysbuild=True,
            cmake_args=[
                f"-DCOREMARK_PRO_SOURCE_DIR={cmpro_src}",
                f"-Dcoremark_pro_guest_CONFIG_{sym}=y",
                f"-Dcoremark_pro_guest_CONFIG_ZVISOR_CMPRO_ITERATIONS={iters}",
            ],
        )
        bare_runs, guest_runs = _alternating_pairs(
            repeats,
            lambda _: bench.parse_coremark_pro(
                ctx.run_qemu(
                    kernel_elf=shim,
                    loader_bin=f"{bare_dir}/zephyr/zephyr.bin",
                    done_markers=("COREMARK_PRO BENCHMARK COMPLETE",),
                    timeout=180,
                ),
                key,
            ),
            lambda _: bench.parse_coremark_pro(
                ctx.run_qemu(
                    kernel_elf=f"{guest_dir}/coremark_pro/zephyr/zephyr.elf",
                    done_markers=(bench.ZVISOR_COMPLETE,),
                    timeout=180,
                ),
                key,
            ),
        )
        b_med = statistics.median(r["workloads_per_sec"] for r in bare_runs)
        g_med = statistics.median(r["workloads_per_sec"] for r in guest_runs)
        delta = bench.pct_delta(g_med, b_med)
        rows.append(
            {
                "workload": wld_name,
                "fp_bits": fp_bits,
                "iterations": iters,
                "bare_workloads_per_sec": f"{b_med:.4f}",
                "guest_workloads_per_sec": f"{g_med:.4f}",
                "delta_pct": f"{delta:+.2f}",
                "verify_fails": 0,
            }
        )
        summary[key] = {"bare": b_med, "guest": g_med, "delta_pct": delta}

    bench.write_csv(out_dir / "coremark_pro.csv", list(rows[0].keys()), rows)
    return {"workloads": summary, "rows": rows}


def run_qemu_thread_metric(ctx: bench.RemoteContext, out_dir: Path, repeats: int, duration_s: int = 3) -> dict[str, Any]:
    print(f"[D2 Thread-Metric] Running all 8 RTOS suites (duration={duration_s}s)...", flush=True)
    shim = ctx.build_bare_boot_shim(target_cpu=1, entry_addr=0x47000000)
    rows = []
    summary = {}

    for key, sym, label in bench.THREAD_METRIC_SUITES:
        print(f"  -> {key} ({label})", flush=True)
        bare_dir = ctx.west_build(
            f"qemu_tm_{key}_bare",
            "suites/thread_metric/payload",
            "qemu_cortex_a53",
            cmake_args=[
                "-DDTC_OVERLAY_FILE=/ws/zvisor-benchmark/common/bare.overlay",
                f"-DCONFIG_{sym}=y",
                f"-DCONFIG_ZVISOR_TM_DURATION_SEC={duration_s}",
                "-DCONFIG_ZVISOR_TM_PERIODS=2",
            ],
        )
        guest_dir = ctx.west_build(
            f"qemu_tm_{key}_guest",
            "suites/thread_metric",
            "qemu_cortex_a53",
            sysbuild=True,
            cmake_args=[
                f"-Dthread_metric_guest_CONFIG_{sym}=y",
                f"-Dthread_metric_guest_CONFIG_ZVISOR_TM_DURATION_SEC={duration_s}",
                "-Dthread_metric_guest_CONFIG_ZVISOR_TM_PERIODS=2",
            ],
        )
        bare_runs, guest_runs = _alternating_pairs(
            repeats,
            lambda _: bench.parse_thread_metric(
                ctx.run_qemu(
                    kernel_elf=shim,
                    loader_bin=f"{bare_dir}/zephyr/zephyr.bin",
                    done_markers=("THREAD_METRIC COMPLETE",),
                )
            ),
            lambda _: bench.parse_thread_metric(
                ctx.run_qemu(
                    kernel_elf=f"{guest_dir}/thread_metric/zephyr/zephyr.elf",
                    done_markers=(bench.ZVISOR_COMPLETE,),
                )
            ),
        )
        b_med = statistics.median(r["median_total"] for r in bare_runs)
        g_med = statistics.median(r["median_total"] for r in guest_runs)
        delta = bench.pct_delta(g_med, b_med)
        rows.append(
            {
                "suite": key,
                "label": label,
                "bare_median": f"{b_med:.1f}",
                "guest_median": f"{g_med:.1f}",
                "delta_pct": f"{delta:+.2f}",
            }
        )
        summary[key] = {"bare": b_med, "guest": g_med, "delta_pct": delta}

    bench.write_csv(out_dir / "thread_metric.csv", list(rows[0].keys()), rows)
    return {"suites": summary, "rows": rows}


def run_qemu_kernel_latency(ctx: bench.RemoteContext, out_dir: Path, repeats: int) -> dict[str, Any]:
    print("[D2 kernel_latency] Building & running 30 Zephyr kernel primitives...", flush=True)
    shim = ctx.build_bare_boot_shim(target_cpu=1, entry_addr=0x47000000)
    bare_dir = ctx.west_build(
        "qemu_kl_bare",
        "suites/kernel_latency/payload",
        "qemu_cortex_a53",
        cmake_args=["-DDTC_OVERLAY_FILE=/ws/zvisor-benchmark/common/bare.overlay"],
    )
    guest_dir = ctx.west_build(
        "qemu_kl_guest",
        "suites/kernel_latency",
        "qemu_cortex_a53",
        sysbuild=True,
    )
    _check_parity(ctx, bare_dir, f"{guest_dir}/latency_guest", "kernel_latency")

    bare_runs, guest_runs = _alternating_pairs(
        repeats,
        lambda _: bench.parse_kernel_latency(
            ctx.run_qemu(
                kernel_elf=shim,
                loader_bin=f"{bare_dir}/zephyr/zephyr.bin",
                done_markers=("PROJECT EXECUTION SUCCESSFUL",),
                timeout=120,
            )
        )["metrics"],
        lambda _: bench.parse_kernel_latency(
            ctx.run_qemu(
                kernel_elf=f"{guest_dir}/kernel_latency/zephyr/zephyr.elf",
                done_markers=(bench.ZVISOR_COMPLETE,),
                timeout=120,
            )
        )["metrics"],
    )

    rows = []
    summary = {}
    for k in sorted(bare_runs[0].keys()):
        b_p50 = statistics.median(r[k]["p50_ns"] for r in bare_runs)
        g_p50 = statistics.median(r[k]["p50_ns"] for r in guest_runs)
        b_p99 = statistics.median(r[k]["p99_ns"] for r in bare_runs)
        g_p99 = statistics.median(r[k]["p99_ns"] for r in guest_runs)
        delta_p50 = bench.pct_delta(g_p50, b_p50)
        rows.append(
            {
                "metric": k,
                "bare_p50_ns": f"{b_p50:.1f}",
                "guest_p50_ns": f"{g_p50:.1f}",
                "p50_delta_pct": f"{delta_p50:+.2f}",
                "bare_p99_ns": f"{b_p99:.1f}",
                "guest_p99_ns": f"{g_p99:.1f}",
            }
        )
        summary[k] = {"bare_p50_ns": b_p50, "guest_p50_ns": g_p50, "delta_pct": delta_p50}

    bench.write_csv(out_dir / "kernel_latency.csv", list(rows[0].keys()), rows)
    return {"metrics": summary, "rows": rows}


def run_qemu_host_regression(ctx: bench.RemoteContext, out_dir: Path, repeats: int) -> dict[str, Any]:
    print("[D3 host_regression] Native EL1 vs Native EL2 vs Native EL2 PIN_ONLY vs ZVisor Host EL2...", flush=True)
    modes = (
        ("native_el1", "suites/host_regression/modes/native_el1.conf"),
        ("native_el2", "suites/host_regression/modes/native_el2.conf"),
        ("native_el2_pin_only", "suites/host_regression/modes/native_el2_pin_only.conf"),
        ("zvisor_host_el2", "suites/host_regression/modes/zvisor_host_el2.conf"),
    )
    results: dict[str, dict[str, float]] = {}
    for name, conf in modes:
        print(f"  -> mode: {name}", flush=True)
        bdir = ctx.west_build(
            f"qemu_host_reg_{name}",
            "suites/host_regression",
            "qemu_cortex_a53",
            cmake_args=[f"-DEXTRA_CONF_FILE=/ws/zvisor-benchmark/{conf}"],
        )
        runs = [
            bench.parse_kernel_latency(
                ctx.run_qemu(
                    kernel_elf=f"{bdir}/zephyr/zephyr.elf",
                    done_markers=("PROJECT EXECUTION SUCCESSFUL",),
                    timeout=120,
                )
            )["metrics"]
            for _ in range(repeats)
        ]
        results[name] = {k: statistics.median(r[k]["p50_ns"] for r in runs) for k in runs[0]}

    rows = []
    for k in sorted(results["native_el1"].keys()):
        base = results["native_el1"][k]
        el2 = results["native_el2"][k]
        pin = results["native_el2_pin_only"][k]
        zv = results["zvisor_host_el2"][k]
        rows.append(
            {
                "metric": k,
                "native_el1_p50_ns": f"{base:.1f}",
                "native_el2_p50_ns": f"{el2:.1f}",
                "el2_vs_el1_pct": f"{bench.pct_delta(el2, base):+.2f}",
                "native_el2_pin_p50_ns": f"{pin:.1f}",
                "zvisor_host_p50_ns": f"{zv:.1f}",
                "zvisor_vs_el2_pin_pct": f"{bench.pct_delta(zv, pin):+.2f}",
                "zvisor_vs_el1_pct": f"{bench.pct_delta(zv, base):+.2f}",
            }
        )
    bench.write_csv(out_dir / "host_regression.csv", list(rows[0].keys()), rows)
    return {"modes": results, "rows": rows}


def run_qemu_vmexit(ctx: bench.RemoteContext, out_dir: Path, repeats: int) -> dict[str, Any]:
    print("[D4 vmexit] Building & running VMExit, HVC, sysreg, MMIO trap vs passthrough...", flush=True)
    shim = ctx.build_bare_boot_shim(target_cpu=1, entry_addr=0x47000000)
    bare_dir = ctx.west_build(
        "qemu_vmexit_bare",
        "suites/vmexit/payload",
        "qemu_cortex_a53",
        cmake_args=["-DDTC_OVERLAY_FILE=/ws/zvisor-benchmark/common/bare.overlay"],
    )
    guest_dir = ctx.west_build(
        "qemu_vmexit_guest",
        "suites/vmexit",
        "qemu_cortex_a53",
        sysbuild=True,
    )
    bare_runs, guest_runs = _alternating_pairs(
        repeats,
        lambda _: bench.parse_vmexit(
            ctx.run_qemu(
                kernel_elf=shim,
                loader_bin=f"{bare_dir}/zephyr/zephyr.bin",
                done_markers=("VMEXIT BENCHMARK COMPLETE",),
            )
        )["metrics"],
        lambda _: bench.parse_vmexit(
            ctx.run_qemu(
                kernel_elf=f"{guest_dir}/vmexit/zephyr/zephyr.elf",
                done_markers=(bench.ZVISOR_COMPLETE,),
            )
        )["metrics"],
    )

    all_keys = sorted(set(bare_runs[0].keys()) | set(guest_runs[0].keys()))
    rows = []
    summary = {}
    for k in all_keys:
        b_p50 = statistics.median(r[k]["p50_ns"] for r in bare_runs) if k in bare_runs[0] else None
        g_p50 = statistics.median(r[k]["p50_ns"] for r in guest_runs) if k in guest_runs[0] else None
        g_p99 = statistics.median(r[k]["p99_ns"] for r in guest_runs) if k in guest_runs[0] else None
        rows.append(
            {
                "metric": k,
                "bare_p50_ns": f"{b_p50:.1f}" if b_p50 is not None else "-",
                "guest_p50_ns": f"{g_p50:.1f}" if g_p50 is not None else "-",
                "guest_p99_ns": f"{g_p99:.1f}" if g_p99 is not None else "-",
                "overhead_ns": f"{(g_p50 - b_p50):+.1f}" if (b_p50 is not None and g_p50 is not None) else "-",
            }
        )
        summary[k] = {"bare_p50_ns": b_p50, "guest_p50_ns": g_p50, "guest_p99_ns": g_p99}

    bench.write_csv(out_dir / "vmexit.csv", list(rows[0].keys()), rows)
    return {"metrics": summary, "rows": rows}


def run_qemu_mem_io(ctx: bench.RemoteContext, out_dir: Path, repeats: int) -> dict[str, Any]:
    print("[D5 mem_io] Building & running STREAM 32K/256K/2M, 4M TLB chase, allocators, MMIO I/O...", flush=True)
    shim = ctx.build_bare_boot_shim(target_cpu=1, entry_addr=0x47000000)
    bare_dir = ctx.west_build(
        "qemu_mem_io_bare",
        "suites/mem_io/payload",
        "qemu_cortex_a53",
        cmake_args=["-DDTC_OVERLAY_FILE=/ws/zvisor-benchmark/common/bare_16m.overlay"],
    )
    guest_dir = ctx.west_build(
        "qemu_mem_io_guest",
        "suites/mem_io",
        "qemu_cortex_a53",
        sysbuild=True,
    )
    bare_runs, guest_runs = _alternating_pairs(
        repeats,
        lambda _: bench.parse_rate_records(
            ctx.run_qemu(
                kernel_elf=shim,
                loader_bin=f"{bare_dir}/zephyr/zephyr.bin",
                done_markers=("MEM_IO BENCHMARK COMPLETE",),
                timeout=180,
            ),
            "M",
            "MEM_IO BENCHMARK COMPLETE",
        )["metrics"],
        lambda _: bench.parse_rate_records(
            ctx.run_qemu(
                kernel_elf=f"{guest_dir}/mem_io/zephyr/zephyr.elf",
                done_markers=(bench.ZVISOR_COMPLETE,),
                timeout=180,
            ),
            "M",
            "MEM_IO BENCHMARK COMPLETE",
        )["metrics"],
    )

    all_keys = sorted(set(bare_runs[0].keys()) | set(guest_runs[0].keys()))
    rows = []
    summary = {}
    for k in all_keys:
        unit = guest_runs[0][k]["unit"] if k in guest_runs[0] else bare_runs[0][k]["unit"]
        b_val = statistics.median(r[k]["value"] for r in bare_runs) if k in bare_runs[0] else None
        g_val = statistics.median(r[k]["value"] for r in guest_runs) if k in guest_runs[0] else None
        delta = bench.pct_delta(g_val, b_val) if (b_val is not None and g_val is not None) else None
        rows.append(
            {
                "metric": k,
                "unit": unit,
                "bare_median": f"{b_val:.2f}" if b_val is not None else "-",
                "guest_median": f"{g_val:.2f}" if g_val is not None else "-",
                "delta_pct": f"{delta:+.2f}" if delta is not None else "-",
            }
        )
        summary[k] = {"unit": unit, "bare": b_val, "guest": g_val, "delta_pct": delta}

    bench.write_csv(out_dir / "mem_io.csv", list(rows[0].keys()), rows)
    return {"metrics": summary, "rows": rows}


def run_qemu_multi_vm(ctx: bench.RemoteContext, out_dir: Path, repeats: int) -> dict[str, Any]:
    print("[D6 multi_vm] Running 2-VM isolation, Host+VM0 co-located CPU0, and 2-VM 3-vCPU...", flush=True)
    configs = (
        ("2vm_2vcpu_quiet", 3, []),
        (
            "2vm_2vcpu_noisy",
            3,
            ["-Dneighbor_guest_EXTRA_CONF_FILE=/ws/zvisor-benchmark/suites/multi_vm/neighbor/stress.conf"],
        ),
        (
            "2vm_2vcpu_colocated_cpu0",
            3,
            [
                "-Dmulti_vm_EXTRA_CONF_FILE=/ws/zvisor-benchmark/suites/multi_vm/colocated_cpu0.conf",
                "-Dmulti_vm_EXTRA_DTC_OVERLAY_FILE=/ws/zvisor-benchmark/suites/multi_vm/shared_pcpu.overlay",
                "-Dneighbor_guest_EXTRA_CONF_FILE=/ws/zvisor-benchmark/suites/multi_vm/neighbor/stress.conf",
            ],
        ),
        (
            "2vm_3vcpu_noisy",
            4,
            [
                "-Dmulti_vm_EXTRA_CONF_FILE=/ws/zvisor-benchmark/suites/multi_vm/two_vm_three_vcpu.conf",
                "-Dmulti_vm_EXTRA_DTC_OVERLAY_FILE=/ws/zvisor-benchmark/suites/multi_vm/two_vm_three_vcpu.overlay",
                "-Dneighbor_guest_EXTRA_CONF_FILE=/ws/zvisor-benchmark/suites/multi_vm/neighbor/smp_stress.conf",
            ],
        ),
    )

    scenario_res: dict[str, dict[str, Any]] = {}
    for name, smp, extra in configs:
        print(f"  -> scenario: {name} (smp={smp})", flush=True)
        bdir = ctx.west_build(
            f"qemu_multivm_{name}",
            "suites/multi_vm",
            "qemu_cortex_a53",
            sysbuild=True,
            cmake_args=extra,
        )
        runs = [
            bench.parse_rate_records(
                ctx.run_qemu(
                    kernel_elf=f"{bdir}/multi_vm/zephyr/zephyr.elf",
                    smp=smp,
                    done_markers=(bench.ZVISOR_COMPLETE,),
                    timeout=180,
                ),
                "MV",
                "MULTI_VM BENCHMARK COMPLETE",
            )["metrics"]
            for _ in range(repeats)
        ]
        scenario_res[name] = {
            k: {
                "unit": runs[0][k]["unit"],
                "value": statistics.median(r[k]["value"] for r in runs),
            }
            for k in runs[0]
        }

    base = scenario_res["2vm_2vcpu_quiet"]
    rows = []
    for metric in sorted(base.keys()):
        unit = base[metric]["unit"]
        q_val = base[metric]["value"]
        n_val = scenario_res["2vm_2vcpu_noisy"][metric]["value"]
        c_val = scenario_res["2vm_2vcpu_colocated_cpu0"][metric]["value"]
        v3_val = scenario_res["2vm_3vcpu_noisy"][metric]["value"]
        rows.append(
            {
                "metric": metric,
                "unit": unit,
                "quiet_2vm_2vcpu": f"{q_val:.2f}",
                "noisy_2vm_2vcpu": f"{n_val:.2f}",
                "noisy_vs_quiet_pct": f"{bench.pct_delta(n_val, q_val):+.2f}",
                "colocated_cpu0": f"{c_val:.2f}",
                "colocated_vs_quiet_pct": f"{bench.pct_delta(c_val, q_val):+.2f}",
                "noisy_2vm_3vcpu": f"{v3_val:.2f}",
                "v3_vs_quiet_pct": f"{bench.pct_delta(v3_val, q_val):+.2f}",
            }
        )
    bench.write_csv(out_dir / "multi_vm.csv", list(rows[0].keys()), rows)
    return {"scenarios": scenario_res, "rows": rows}


def run_qemu_smp_guest(ctx: bench.RemoteContext, out_dir: Path, repeats: int) -> dict[str, Any]:
    print("[D6 smp_guest] Running 2-CPU Bare vs 2-vCPU ZVisor SMP Guest...", flush=True)
    bare_dir = ctx.west_build(
        "qemu_smp_bare",
        "suites/smp_guest/payload",
        "qemu_cortex_a53",
        cmake_args=["-DDTC_OVERLAY_FILE=/ws/zvisor-benchmark/common/bare_smp.overlay"],
    )
    guest_dir = ctx.west_build(
        "qemu_smp_guest",
        "suites/smp_guest",
        "qemu_cortex_a53",
        sysbuild=True,
    )
    bare_runs, guest_runs = _alternating_pairs(
        repeats,
        lambda _: bench.parse_rate_records(
            ctx.run_qemu(
                kernel_elf=f"{bare_dir}/zephyr/zephyr.elf",
                smp=2,
                done_markers=("SMP_GUEST BENCHMARK COMPLETE",),
                timeout=180,
            ),
            "SMP",
            "SMP_GUEST BENCHMARK COMPLETE",
        )["metrics"],
        lambda _: bench.parse_rate_records(
            ctx.run_qemu(
                kernel_elf=f"{guest_dir}/smp_guest/zephyr/zephyr.elf",
                smp=3,
                done_markers=(bench.ZVISOR_COMPLETE,),
                timeout=180,
            ),
            "SMP",
            "SMP_GUEST BENCHMARK COMPLETE",
        )["metrics"],
    )

    rows = []
    summary = {}
    for k in sorted(bare_runs[0].keys()):
        unit = bare_runs[0][k]["unit"]
        b_val = statistics.median(r[k]["value"] for r in bare_runs)
        g_val = statistics.median(r[k]["value"] for r in guest_runs)
        delta = bench.pct_delta(g_val, b_val)
        rows.append(
            {
                "metric": k,
                "unit": unit,
                "bare_2cpu": f"{b_val:.2f}",
                "guest_2vcpu": f"{g_val:.2f}",
                "delta_pct": f"{delta:+.2f}",
            }
        )
        summary[k] = {"unit": unit, "bare": b_val, "guest": g_val, "delta_pct": delta}

    bench.write_csv(out_dir / "smp_guest.csv", list(rows[0].keys()), rows)
    return {"metrics": summary, "rows": rows}


def run_qemu_ivshmem_ipc(ctx: bench.RemoteContext, out_dir: Path, repeats: int) -> dict[str, Any]:
    print("[D8 ivshmem_ipc] Running 2-VM inter-VM shared-memory & virtual SPI doorbell IPC...", flush=True)
    bdir = ctx.west_build(
        "qemu_ivshmem_ipc",
        "suites/ivshmem_ipc",
        "qemu_cortex_a53",
        sysbuild=True,
    )
    lat_runs, thr_runs = [], []
    for _ in range(repeats):
        txt = ctx.run_qemu(
            kernel_elf=f"{bdir}/ivshmem_ipc/zephyr/zephyr.elf",
            smp=3,
            done_markers=(bench.ZVISOR_COMPLETE,),
            timeout=120,
        )
        lat_runs.append(bench.parse_latency_records(txt, "IPC_L", "IVSHMEM_IPC BENCHMARK COMPLETE")["metrics"])
        thr_runs.append(bench.parse_rate_records(txt, "IPC_T", "IVSHMEM_IPC BENCHMARK COMPLETE")["metrics"])

    rows = []
    for k in sorted(lat_runs[0].keys()):
        p50 = statistics.median(r[k]["p50_ns"] for r in lat_runs)
        mean = statistics.median(r[k]["mean_ns"] for r in lat_runs)
        p99 = statistics.median(r[k]["p99_ns"] for r in lat_runs)
        mx = statistics.median(r[k]["max_ns"] for r in lat_runs)
        rows.append(
            {
                "metric": k,
                "kind": "latency",
                "unit": "ns",
                "p50_or_value": f"{p50:.1f}",
                "mean": f"{mean:.1f}",
                "p99": f"{p99:.1f}",
                "max": f"{mx:.1f}",
                "one_way_p50_ns": f"{p50 / 2.0:.1f}",
            }
        )
    for k in sorted(thr_runs[0].keys()):
        val = statistics.median(r[k]["value"] for r in thr_runs)
        rows.append(
            {
                "metric": k,
                "kind": "throughput",
                "unit": thr_runs[0][k]["unit"],
                "p50_or_value": f"{val:.2f}",
                "mean": "-",
                "p99": "-",
                "max": "-",
                "one_way_p50_ns": "-",
            }
        )
    bench.write_csv(out_dir / "ivshmem_ipc.csv", list(rows[0].keys()), rows)
    return {"rows": rows}


def run_qemu_lifecycle_boot(ctx: bench.RemoteContext, out_dir: Path, repeats: int) -> dict[str, Any]:
    print("[D8 lifecycle_boot] Running VM create/start/cold-boot/stop/reset/warm-reboot/destroy...", flush=True)
    bdir = ctx.west_build(
        "qemu_lifecycle_boot",
        "suites/lifecycle_boot",
        "qemu_cortex_a53",
        sysbuild=True,
    )
    runs = [
        bench.parse_latency_records(
            ctx.run_qemu(
                kernel_elf=f"{bdir}/lifecycle_boot/zephyr/zephyr.elf",
                smp=2,
                done_markers=(bench.ZVISOR_COMPLETE,),
                timeout=120,
            ),
            "L",
            "LIFECYCLE_BOOT BENCHMARK COMPLETE",
        )["metrics"]
        for _ in range(repeats)
    ]
    rows = []
    for k in sorted(runs[0].keys()):
        mn = statistics.median(r[k]["min_ns"] for r in runs) / 1000.0
        p50 = statistics.median(r[k]["p50_ns"] for r in runs) / 1000.0
        mean = statistics.median(r[k]["mean_ns"] for r in runs) / 1000.0
        p99 = statistics.median(r[k]["p99_ns"] for r in runs) / 1000.0
        mx = statistics.median(r[k]["max_ns"] for r in runs) / 1000.0
        rows.append(
            {
                "metric": k,
                "min_us": f"{mn:.2f}",
                "p50_us": f"{p50:.2f}",
                "mean_us": f"{mean:.2f}",
                "p99_us": f"{p99:.2f}",
                "max_us": f"{mx:.2f}",
            }
        )
    bench.write_csv(out_dir / "lifecycle_boot.csv", list(rows[0].keys()), rows)
    return {"rows": rows}


def run_qemu_irq_latency(ctx: bench.RemoteContext, out_dir: Path, repeats: int) -> dict[str, Any]:
    print("[D8 irq_latency] Running hard-RT timer ISR entry & WCET benchmark (Bare vs ZVisor)...", flush=True)
    shim = ctx.build_bare_boot_shim(target_cpu=1, entry_addr=0x47000000)
    bare_dir = ctx.west_build(
        "qemu_irq_bare",
        "suites/irq_latency/payload",
        "qemu_cortex_a53",
        cmake_args=["-DDTC_OVERLAY_FILE=/ws/zvisor-benchmark/common/bare.overlay"],
    )
    guest_dir = ctx.west_build(
        "qemu_irq_guest",
        "suites/irq_latency",
        "qemu_cortex_a53",
        sysbuild=True,
    )
    bare_runs, guest_runs = _alternating_pairs(
        repeats,
        lambda _: bench.parse_latency_records(
            ctx.run_qemu(
                kernel_elf=shim,
                loader_bin=f"{bare_dir}/zephyr/zephyr.bin",
                done_markers=("IRQ_LATENCY BENCHMARK COMPLETE",),
                timeout=120,
            ),
            "IRQ",
            "IRQ_LATENCY BENCHMARK COMPLETE",
        )["metrics"],
        lambda _: bench.parse_latency_records(
            ctx.run_qemu(
                kernel_elf=f"{guest_dir}/irq_latency/zephyr/zephyr.elf",
                done_markers=(bench.ZVISOR_COMPLETE,),
                timeout=120,
            ),
            "IRQ",
            "IRQ_LATENCY BENCHMARK COMPLETE",
        )["metrics"],
    )
    rows = []
    for k in sorted(bare_runs[0].keys()):
        b_p50 = statistics.median(r[k]["p50_ns"] for r in bare_runs)
        b_p99 = statistics.median(r[k]["p99_ns"] for r in bare_runs)
        b_max = statistics.median(r[k]["max_ns"] for r in bare_runs)
        g_p50 = statistics.median(r[k]["p50_ns"] for r in guest_runs)
        g_p99 = statistics.median(r[k]["p99_ns"] for r in guest_runs)
        g_max = statistics.median(r[k]["max_ns"] for r in guest_runs)
        rows.append(
            {
                "metric": k,
                "bare_p50_ns": f"{b_p50:.1f}",
                "bare_p99_ns": f"{b_p99:.1f}",
                "bare_max_wcet_ns": f"{b_max:.1f}",
                "guest_p50_ns": f"{g_p50:.1f}",
                "guest_p99_ns": f"{g_p99:.1f}",
                "guest_max_wcet_ns": f"{g_max:.1f}",
                "p50_overhead_ns": f"{(g_p50 - b_p50):+.1f}",
            }
        )
    bench.write_csv(out_dir / "irq_latency.csv", list(rows[0].keys()), rows)
    return {"rows": rows}


def _load_prior_csv(out_dir: Path) -> dict[str, Any]:
    import csv as _csv

    loaded: dict[str, Any] = {}
    cm_p = out_dir / "coremark.csv"
    if cm_p.exists():
        rows = list(_csv.DictReader(cm_p.open()))
        by_m = {r["mode"]: float(r["median_iter_per_sec"]) for r in rows}
        loaded["coremark"] = {"bare_median": by_m.get("bare_cpu1"), "guest_median": by_m.get("zvisor_guest_cpu1")}
    tm_p = out_dir / "thread_metric.csv"
    if tm_p.exists():
        rows = list(_csv.DictReader(tm_p.open()))
        loaded["thread_metric"] = {
            "suites": {r["suite"]: {"bare": float(r["bare_median"]), "guest": float(r["guest_median"])} for r in rows}
        }
    vmx_p = out_dir / "vmexit.csv"
    if vmx_p.exists():
        rows = list(_csv.DictReader(vmx_p.open()))
        loaded["vmexit"] = {
            "metrics": {
                r["metric"]: {
                    "bare_p50_ns": float(r["bare_p50_ns"]) if r["bare_p50_ns"] != "-" else None,
                    "guest_p50_ns": float(r["guest_p50_ns"]) if r["guest_p50_ns"] != "-" else None,
                }
                for r in rows
            }
        }
    kl_p = out_dir / "kernel_latency.csv"
    if kl_p.exists():
        rows = list(_csv.DictReader(kl_p.open()))
        loaded["kernel_latency"] = {
            "metrics": {
                r["metric"]: {"bare_p50_ns": float(r["bare_p50_ns"]), "guest_p50_ns": float(r["guest_p50_ns"])}
                for r in rows
            }
        }
    return loaded


def run_qemu_xen(ctx: bench.RemoteContext, out_dir: Path, repeats: int, prior: dict[str, Any]) -> dict[str, Any]:
    print("[D7 Xen 4.20] Running Xen 4.20.4 ARM64 Dom0less horizontal comparison...", flush=True)
    disk_prior = _load_prior_csv(out_dir)
    merged_prior = {**disk_prior, **prior}
    prior = merged_prior
    x = xen.run_xen_suite(ctx, repeats=repeats)
    rows = []

    # CoreMark
    cm_b = prior.get("coremark", {}).get("bare_median")
    cm_z = prior.get("coremark", {}).get("guest_median")
    cm_x = x["coremark"]["median"]
    rows.append(
        {
            "suite": "coremark",
            "metric": "iter_per_sec",
            "unit": "iter/s",
            "native": f"{cm_b:.2f}" if cm_b else "-",
            "zvisor": f"{cm_z:.2f}" if cm_z else "-",
            "xen_4_20": f"{cm_x:.2f}",
            "zvisor_vs_xen_pct": f"{bench.pct_delta(cm_z, cm_x):+.2f}" if cm_z else "-",
        }
    )

    # Thread-Metric
    tm_prior = prior.get("thread_metric", {}).get("suites", {})
    for key, item in x["thread_metric"].items():
        b_v = tm_prior.get(key, {}).get("bare")
        z_v = tm_prior.get(key, {}).get("guest")
        x_v = item["median"]
        rows.append(
            {
                "suite": "thread_metric",
                "metric": key,
                "unit": "ops/period",
                "native": f"{b_v:.1f}" if b_v else "-",
                "zvisor": f"{z_v:.1f}" if z_v else "-",
                "xen_4_20": f"{x_v:.1f}",
                "zvisor_vs_xen_pct": f"{bench.pct_delta(z_v, x_v):+.2f}" if z_v else "-",
            }
        )

    # VMExit
    vmx_prior = prior.get("vmexit", {}).get("metrics", {})
    for key, item in sorted(x["vmexit"].items()):
        b_v = vmx_prior.get(key, {}).get("bare_p50_ns")
        z_v = vmx_prior.get(key, {}).get("guest_p50_ns")
        x_v = item["p50_ns"]
        rows.append(
            {
                "suite": "vmexit",
                "metric": key,
                "unit": "p50_ns",
                "native": f"{b_v:.1f}" if b_v is not None else "-",
                "zvisor": f"{z_v:.1f}" if z_v is not None else "-",
                "xen_4_20": f"{x_v:.1f}",
                "zvisor_vs_xen_pct": f"{bench.pct_delta(z_v, x_v):+.2f}" if z_v is not None else "-",
            }
        )

    # kernel_latency (geomean or selected key ops + all 30)
    kl_prior = prior.get("kernel_latency", {}).get("metrics", {})
    for key, item in sorted(x["kernel_latency"].items()):
        b_v = kl_prior.get(key, {}).get("bare_p50_ns")
        z_v = kl_prior.get(key, {}).get("guest_p50_ns")
        x_v = item["p50_ns"]
        rows.append(
            {
                "suite": "kernel_latency",
                "metric": key,
                "unit": "p50_ns",
                "native": f"{b_v:.1f}" if b_v is not None else "-",
                "zvisor": f"{z_v:.1f}" if z_v is not None else "-",
                "xen_4_20": f"{x_v:.1f}",
                "zvisor_vs_xen_pct": f"{bench.pct_delta(z_v, x_v):+.2f}" if z_v is not None else "-",
            }
        )

    bench.write_csv(out_dir / "xen_comparison.csv", list(rows[0].keys()), rows)
    return {"xen": x, "rows": rows}


# ---------------------------------------------------------------------------
# Physical Silicon: Radxa ROCK 5B (RK3588) over Type-C U-Boot CDC ACM
# ---------------------------------------------------------------------------

def _run_rock5b_artifact(
    ctx: bench.RemoteContext,
    remote_bin: str,
    local_cache_dir: Path,
    *,
    tag: str,
    load_addr: int,
    port: str,
    timeout_s: float = 120.0,
) -> r5b.Rock5BResult:
    local_bin = ctx.fetch_remote_file(remote_bin, local_cache_dir / f"{tag}.bin")
    print(f"  [Rock5B] Uploading {tag} ({local_bin.stat().st_size} B, load=0x{load_addr:x})...", flush=True)
    res = r5b.run_on_rock5b(local_bin, load_addr=load_addr, name=tag[:32], port=port, timeout_s=timeout_s)
    print(
        f"  [Rock5B] {tag}: status={res.status} EL={res.current_el} MPIDR=0x{res.mpidr:x} len={res.length}",
        flush=True,
    )
    (local_cache_dir / f"{tag}.log").write_text(res.log, encoding="utf-8")
    return res


def run_rock5b_suites(ctx: bench.RemoteContext, suites: list[str], out_dir: Path, port: str) -> dict[str, Any]:
    board = "rock_5b/rk3588/smp"
    ramlog_conf = "/ws/zvisor-benchmark/common/boards/rock_5b/ramlog.conf"
    el2_host_conf = "/ws/zvisor-benchmark/common/boards/rock_5b/el2_host.conf"
    host_conf = f"{el2_host_conf};{ramlog_conf}"
    bare_overlay = "/ws/zvisor-benchmark/common/boards/rock_5b/bare_16m.overlay"
    a55_opt = '"-mcpu=cortex-a76.cortex-a55"'
    cache = out_dir / "raw_logs"
    cache.mkdir(parents=True, exist_ok=True)
    results: dict[str, Any] = {}

    for s in suites:
        if s == "coremark":
            cm_src = f"{ctx.external}/coremark"
            iters = 40000
            b_dir = ctx.west_build(
                "r5b_coremark_bare",
                "suites/coremark/payload",
                board,
                cmake_args=[
                    f"-DEXTRA_CONF_FILE={ramlog_conf}",
                    f"-DDTC_OVERLAY_FILE={bare_overlay}",
                    "-DCONFIG_SMP=n",
                    "-DCONFIG_MP_MAX_NUM_CPUS=1",
                    f"-DCOREMARK_SOURCE_DIR={cm_src}",
                    f"-DCOREMARK_ITERATIONS={iters}",
                ],
            )
            g_dir = ctx.west_build(
                "r5b_coremark_guest",
                "suites/coremark",
                board,
                sysbuild=True,
                cmake_args=[
                    f"-Dcoremark_EXTRA_CONF_FILE={host_conf}",
                    f"-Dcoremark_guest_CONFIG_ZVISOR_COREMARK_ITERATIONS={iters}",
                    f"-Dcoremark_guest_CONFIG_COMPILER_OPT={a55_opt}",
                ],
            )
            b_res = _run_rock5b_artifact(ctx, f"{b_dir}/zephyr/zephyr.bin", cache, tag="coremark_bare", load_addr=0x17000000, port=port)
            g_res = _run_rock5b_artifact(ctx, f"{g_dir}/coremark/zephyr/zephyr.bin", cache, tag="coremark_guest", load_addr=0x10000000, port=port)
            b_p = bench.parse_coremark(b_res.log)
            g_p = bench.parse_coremark(g_res.log)
            rows = [
                {"mode": "bare_a55", "el": b_res.current_el, "score": f"{b_p['score']:.2f}", "delta_pct": "0.00"},
                {"mode": "zvisor_guest_a55", "el": g_res.current_el, "score": f"{g_p['score']:.2f}", "delta_pct": f"{bench.pct_delta(g_p['score'], b_p['score']):+.2f}"},
            ]
            bench.write_csv(out_dir / "coremark.csv", list(rows[0].keys()), rows)
            results["coremark"] = {"bare": b_p, "guest": g_p, "rows": rows}

        elif s == "vmexit":
            b_dir = ctx.west_build(
                "r5b_vmexit_bare",
                "suites/vmexit/payload",
                board,
                cmake_args=[
                    f"-DEXTRA_CONF_FILE={ramlog_conf}",
                    f"-DDTC_OVERLAY_FILE={bare_overlay}",
                    "-DCONFIG_SMP=n",
                    "-DCONFIG_MP_MAX_NUM_CPUS=1",
                ],
            )
            g_dir = ctx.west_build(
                "r5b_vmexit_guest",
                "suites/vmexit",
                board,
                sysbuild=True,
                cmake_args=[
                    f"-Dvmexit_EXTRA_CONF_FILE={host_conf}",
                    f"-Dvmexit_guest_CONFIG_COMPILER_OPT={a55_opt}",
                ],
            )
            b_res = _run_rock5b_artifact(ctx, f"{b_dir}/zephyr/zephyr.bin", cache, tag="vmexit_bare", load_addr=0x17000000, port=port)
            g_res = _run_rock5b_artifact(ctx, f"{g_dir}/vmexit/zephyr/zephyr.bin", cache, tag="vmexit_guest", load_addr=0x10000000, port=port)
            b_m = bench.parse_vmexit(b_res.log)["metrics"]
            g_m = bench.parse_vmexit(g_res.log)["metrics"]
            rows = []
            for k in sorted(set(b_m) | set(g_m)):
                bp = b_m[k]["p50_ns"] if k in b_m else None
                gp = g_m[k]["p50_ns"] if k in g_m else None
                gp99 = g_m[k]["p99_ns"] if k in g_m else None
                rows.append({
                    "metric": k,
                    "bare_p50_ns": f"{bp:.1f}" if bp is not None else "-",
                    "guest_p50_ns": f"{gp:.1f}" if gp is not None else "-",
                    "guest_p99_ns": f"{gp99:.1f}" if gp99 is not None else "-",
                    "overhead_ns": f"{(gp - bp):+.1f}" if (bp is not None and gp is not None) else "-",
                })
            bench.write_csv(out_dir / "vmexit.csv", list(rows[0].keys()), rows)
            results["vmexit"] = {"bare": b_m, "guest": g_m, "rows": rows}

        elif s == "thread_metric":
            rows = []
            for key, sym, label in bench.THREAD_METRIC_SUITES:
                b_dir = ctx.west_build(
                    f"r5b_tm_{key}_bare",
                    "suites/thread_metric/payload",
                    board,
                    cmake_args=[
                        f"-DEXTRA_CONF_FILE={ramlog_conf}",
                        f"-DDTC_OVERLAY_FILE={bare_overlay}",
                        "-DCONFIG_SMP=n",
                        "-DCONFIG_MP_MAX_NUM_CPUS=1",
                        f"-DCONFIG_{sym}=y",
                        "-DCONFIG_ZVISOR_TM_DURATION_SEC=3",
                        "-DCONFIG_ZVISOR_TM_PERIODS=2",
                    ],
                )
                g_dir = ctx.west_build(
                    f"r5b_tm_{key}_guest",
                    "suites/thread_metric",
                    board,
                    sysbuild=True,
                    cmake_args=[
                        f"-Dthread_metric_EXTRA_CONF_FILE={host_conf}",
                        f"-Dthread_metric_guest_CONFIG_{sym}=y",
                        "-Dthread_metric_guest_CONFIG_ZVISOR_TM_DURATION_SEC=3",
                        "-Dthread_metric_guest_CONFIG_ZVISOR_TM_PERIODS=2",
                        f"-Dthread_metric_guest_CONFIG_COMPILER_OPT={a55_opt}",
                    ],
                )
                b_res = _run_rock5b_artifact(ctx, f"{b_dir}/zephyr/zephyr.bin", cache, tag=f"tm_{key}_bare", load_addr=0x17000000, port=port)
                g_res = _run_rock5b_artifact(ctx, f"{g_dir}/thread_metric/zephyr/zephyr.bin", cache, tag=f"tm_{key}_guest", load_addr=0x10000000, port=port)
                bv = bench.parse_thread_metric(b_res.log)["median_total"]
                gv = bench.parse_thread_metric(g_res.log)["median_total"]
                rows.append({
                    "suite": key,
                    "label": label,
                    "bare_median": f"{bv:.1f}",
                    "guest_median": f"{gv:.1f}",
                    "delta_pct": f"{bench.pct_delta(gv, bv):+.2f}",
                })
            bench.write_csv(out_dir / "thread_metric.csv", list(rows[0].keys()), rows)
            results["thread_metric"] = {"rows": rows}

        elif s == "kernel_latency":
            b_dir = ctx.west_build(
                "r5b_kl_bare",
                "suites/kernel_latency/payload",
                board,
                cmake_args=[
                    f"-DEXTRA_CONF_FILE={ramlog_conf}",
                    f"-DDTC_OVERLAY_FILE={bare_overlay}",
                    "-DCONFIG_SMP=n",
                    "-DCONFIG_MP_MAX_NUM_CPUS=1",
                ],
            )
            g_dir = ctx.west_build(
                "r5b_kl_guest",
                "suites/kernel_latency",
                board,
                sysbuild=True,
                cmake_args=[
                    f"-Dkernel_latency_EXTRA_CONF_FILE={host_conf}",
                    f"-Dlatency_guest_CONFIG_COMPILER_OPT={a55_opt}",
                ],
            )
            b_res = _run_rock5b_artifact(ctx, f"{b_dir}/zephyr/zephyr.bin", cache, tag="kl_bare", load_addr=0x17000000, port=port)
            g_res = _run_rock5b_artifact(ctx, f"{g_dir}/kernel_latency/zephyr/zephyr.bin", cache, tag="kl_guest", load_addr=0x10000000, port=port)
            b_m = bench.parse_kernel_latency(b_res.log)["metrics"]
            g_m = bench.parse_kernel_latency(g_res.log)["metrics"]
            rows = []
            for k in sorted(b_m):
                bp, gp = b_m[k]["p50_ns"], g_m[k]["p50_ns"]
                rows.append({
                    "metric": k,
                    "bare_p50_ns": f"{bp:.1f}",
                    "guest_p50_ns": f"{gp:.1f}",
                    "p50_delta_pct": f"{bench.pct_delta(gp, bp):+.2f}",
                })
            bench.write_csv(out_dir / "kernel_latency.csv", list(rows[0].keys()), rows)
            results["kernel_latency"] = {"rows": rows}

        elif s == "mem_io":
            b_dir = ctx.west_build(
                "r5b_mem_io_bare",
                "suites/mem_io/payload",
                board,
                cmake_args=[
                    f"-DEXTRA_CONF_FILE={ramlog_conf}",
                    f"-DDTC_OVERLAY_FILE={bare_overlay}",
                    "-DCONFIG_SMP=n",
                    "-DCONFIG_MP_MAX_NUM_CPUS=1",
                ],
            )
            g_dir = ctx.west_build(
                "r5b_mem_io_guest",
                "suites/mem_io",
                board,
                sysbuild=True,
                cmake_args=[
                    f"-Dmem_io_EXTRA_CONF_FILE={host_conf}",
                    f"-Dmem_io_guest_CONFIG_COMPILER_OPT={a55_opt}",
                ],
            )
            b_res = _run_rock5b_artifact(ctx, f"{b_dir}/zephyr/zephyr.bin", cache, tag="mem_io_bare", load_addr=0x17000000, port=port)
            g_res = _run_rock5b_artifact(ctx, f"{g_dir}/mem_io/zephyr/zephyr.bin", cache, tag="mem_io_guest", load_addr=0x10000000, port=port)
            b_m = bench.parse_rate_records(b_res.log, "M", "MEM_IO BENCHMARK COMPLETE")["metrics"]
            g_m = bench.parse_rate_records(g_res.log, "M", "MEM_IO BENCHMARK COMPLETE")["metrics"]
            rows = []
            for k in sorted(set(b_m) | set(g_m)):
                unit = g_m[k]["unit"] if k in g_m else b_m[k]["unit"]
                bv = b_m[k]["value"] if k in b_m else None
                gv = g_m[k]["value"] if k in g_m else None
                rows.append({
                    "metric": k,
                    "unit": unit,
                    "bare_median": f"{bv:.2f}" if bv is not None else "-",
                    "guest_median": f"{gv:.2f}" if gv is not None else "-",
                    "delta_pct": f"{bench.pct_delta(gv, bv):+.2f}" if (bv is not None and gv is not None) else "-",
                })
            bench.write_csv(out_dir / "mem_io.csv", list(rows[0].keys()), rows)
            results["mem_io"] = {"rows": rows}

        elif s == "host_regression":
            modes = (
                ("native_el1", "suites/host_regression/modes/native_el1.conf"),
                ("native_el2", "suites/host_regression/modes/native_el2.conf"),
                ("zvisor_host_el2", "suites/host_regression/modes/zvisor_host_el2.conf"),
            )
            m_res: dict[str, dict[str, float]] = {}
            for name, conf in modes:
                b_dir = ctx.west_build(
                    f"r5b_host_reg_{name}",
                    "suites/host_regression",
                    board,
                    cmake_args=[f"-DEXTRA_CONF_FILE=/ws/zvisor-benchmark/{conf};{host_conf}"],
                )
                r = _run_rock5b_artifact(ctx, f"{b_dir}/zephyr/zephyr.bin", cache, tag=f"host_reg_{name}", load_addr=0x10000000, port=port)
                m_res[name] = {k: v["p50_ns"] for k, v in bench.parse_kernel_latency(r.log)["metrics"].items()}
            rows = []
            for k in sorted(m_res["native_el1"]):
                b1, b2, zv = m_res["native_el1"][k], m_res["native_el2"][k], m_res["zvisor_host_el2"][k]
                rows.append({
                    "metric": k,
                    "native_el1_p50_ns": f"{b1:.1f}",
                    "native_el2_p50_ns": f"{b2:.1f}",
                    "zvisor_host_p50_ns": f"{zv:.1f}",
                    "zvisor_vs_el1_pct": f"{bench.pct_delta(zv, b1):+.2f}",
                })
            bench.write_csv(out_dir / "host_regression.csv", list(rows[0].keys()), rows)
            results["host_regression"] = {"rows": rows}

        elif s == "smp_guest":
            b_dir = ctx.west_build(
                "r5b_smp_bare",
                "suites/smp_guest/payload",
                board,
                cmake_args=[f"-DEXTRA_CONF_FILE={ramlog_conf}", f"-DDTC_OVERLAY_FILE={bare_overlay}"],
            )
            g_dir = ctx.west_build(
                "r5b_smp_guest",
                "suites/smp_guest",
                board,
                sysbuild=True,
                cmake_args=[
                    f"-Dsmp_guest_EXTRA_CONF_FILE={host_conf}",
                    f"-Dsmp_guest_vm_CONFIG_COMPILER_OPT={a55_opt}",
                ],
            )
            b_res = _run_rock5b_artifact(ctx, f"{b_dir}/zephyr/zephyr.bin", cache, tag="smp_bare", load_addr=0x17000000, port=port)
            g_res = _run_rock5b_artifact(ctx, f"{g_dir}/smp_guest/zephyr/zephyr.bin", cache, tag="smp_guest", load_addr=0x10000000, port=port)
            bm = bench.parse_rate_records(b_res.log, "SMP", "SMP_GUEST BENCHMARK COMPLETE")["metrics"]
            gm = bench.parse_rate_records(g_res.log, "SMP", "SMP_GUEST BENCHMARK COMPLETE")["metrics"]
            rows = []
            for k in sorted(bm):
                bv, gv = bm[k]["value"], gm[k]["value"]
                rows.append({
                    "metric": k,
                    "unit": bm[k]["unit"],
                    "bare_2cpu": f"{bv:.2f}",
                    "guest_2vcpu": f"{gv:.2f}",
                    "delta_pct": f"{bench.pct_delta(gv, bv):+.2f}",
                })
            bench.write_csv(out_dir / "smp_guest.csv", list(rows[0].keys()), rows)
            results["smp_guest"] = {"rows": rows}

        elif s == "ivshmem_ipc":
            g_dir = ctx.west_build(
                "r5b_ivshmem_ipc",
                "suites/ivshmem_ipc",
                board,
                sysbuild=True,
                cmake_args=[
                    f"-Divshmem_ipc_EXTRA_CONF_FILE={host_conf}",
                    f"-Dipc_initiator_CONFIG_COMPILER_OPT={a55_opt}",
                    f"-Dipc_responder_CONFIG_COMPILER_OPT={a55_opt}",
                ],
            )
            r = _run_rock5b_artifact(ctx, f"{g_dir}/ivshmem_ipc/zephyr/zephyr.bin", cache, tag="ivshmem_ipc", load_addr=0x10000000, port=port)
            lat = bench.parse_latency_records(r.log, "IPC_L", "IVSHMEM_IPC BENCHMARK COMPLETE")["metrics"]
            thr = bench.parse_rate_records(r.log, "IPC_T", "IVSHMEM_IPC BENCHMARK COMPLETE")["metrics"]
            rows = []
            for k in sorted(lat):
                rows.append({
                    "metric": k,
                    "kind": "latency",
                    "unit": "ns",
                    "p50_or_value": f"{lat[k]['p50_ns']:.1f}",
                    "mean": f"{lat[k]['mean_ns']:.1f}",
                    "p99": f"{lat[k]['p99_ns']:.1f}",
                    "max": f"{lat[k]['max_ns']:.1f}",
                    "one_way_p50_ns": f"{lat[k]['p50_ns'] / 2.0:.1f}",
                })
            for k in sorted(thr):
                rows.append({
                    "metric": k,
                    "kind": "throughput",
                    "unit": thr[k]["unit"],
                    "p50_or_value": f"{thr[k]['value']:.2f}",
                    "mean": "-",
                    "p99": "-",
                    "max": "-",
                    "one_way_p50_ns": "-",
                })
            bench.write_csv(out_dir / "ivshmem_ipc.csv", list(rows[0].keys()), rows)
            results["ivshmem_ipc"] = {"rows": rows}

        elif s == "lifecycle_boot":
            g_dir = ctx.west_build(
                "r5b_lifecycle_boot",
                "suites/lifecycle_boot",
                board,
                sysbuild=True,
                cmake_args=[
                    f"-Dlifecycle_boot_EXTRA_CONF_FILE={host_conf}",
                    f"-Dboot_guest_CONFIG_COMPILER_OPT={a55_opt}",
                ],
            )
            r = _run_rock5b_artifact(ctx, f"{g_dir}/lifecycle_boot/zephyr/zephyr.bin", cache, tag="lifecycle_boot", load_addr=0x10000000, port=port)
            m = bench.parse_latency_records(r.log, "L", "LIFECYCLE_BOOT BENCHMARK COMPLETE")["metrics"]
            rows = []
            for k in sorted(m):
                rows.append({
                    "metric": k,
                    "min_us": f"{m[k]['min_ns'] / 1000.0:.2f}",
                    "p50_us": f"{m[k]['p50_ns'] / 1000.0:.2f}",
                    "mean_us": f"{m[k]['mean_ns'] / 1000.0:.2f}",
                    "p99_us": f"{m[k]['p99_ns'] / 1000.0:.2f}",
                    "max_us": f"{m[k]['max_ns'] / 1000.0:.2f}",
                })
            bench.write_csv(out_dir / "lifecycle_boot.csv", list(rows[0].keys()), rows)
            results["lifecycle_boot"] = {"rows": rows}

        elif s == "irq_latency":
            b_dir = ctx.west_build(
                "r5b_irq_bare",
                "suites/irq_latency/payload",
                board,
                cmake_args=[
                    f"-DEXTRA_CONF_FILE={ramlog_conf}",
                    f"-DDTC_OVERLAY_FILE={bare_overlay}",
                    "-DCONFIG_SMP=n",
                    "-DCONFIG_MP_MAX_NUM_CPUS=1",
                ],
            )
            g_dir = ctx.west_build(
                "r5b_irq_guest",
                "suites/irq_latency",
                board,
                sysbuild=True,
                cmake_args=[
                    f"-Dirq_latency_EXTRA_CONF_FILE={host_conf}",
                    f"-Dirq_guest_CONFIG_COMPILER_OPT={a55_opt}",
                ],
            )
            b_res = _run_rock5b_artifact(ctx, f"{b_dir}/zephyr/zephyr.bin", cache, tag="irq_bare", load_addr=0x17000000, port=port)
            g_res = _run_rock5b_artifact(ctx, f"{g_dir}/irq_latency/zephyr/zephyr.bin", cache, tag="irq_guest", load_addr=0x10000000, port=port)
            bm = bench.parse_latency_records(b_res.log, "IRQ", "IRQ_LATENCY BENCHMARK COMPLETE")["metrics"]
            gm = bench.parse_latency_records(g_res.log, "IRQ", "IRQ_LATENCY BENCHMARK COMPLETE")["metrics"]
            rows = []
            for k in sorted(bm):
                rows.append({
                    "metric": k,
                    "bare_p50_ns": f"{bm[k]['p50_ns']:.1f}",
                    "bare_p99_ns": f"{bm[k]['p99_ns']:.1f}",
                    "bare_max_wcet_ns": f"{bm[k]['max_ns']:.1f}",
                    "guest_p50_ns": f"{gm[k]['p50_ns']:.1f}",
                    "guest_p99_ns": f"{gm[k]['p99_ns']:.1f}",
                    "guest_max_wcet_ns": f"{gm[k]['max_ns']:.1f}",
                    "p50_overhead_ns": f"{(gm[k]['p50_ns'] - bm[k]['p50_ns']):+.1f}",
                })
            bench.write_csv(out_dir / "irq_latency.csv", list(rows[0].keys()), rows)
            results["irq_latency"] = {"rows": rows}

        elif s == "footprint":
            rows = fp_mod.collect_footprint(ctx, "rock5b", out_dir)
            results["footprint"] = {"rows": rows}

    return results


def main() -> int:
    ap = argparse.ArgumentParser(description="ZVisor out-of-tree benchmark suite runner")
    ap.add_argument("--target", choices=("qemu", "rock5b"), default="qemu")
    ap.add_argument("--suites", default="all", help="Comma-separated suites or 'all'")
    ap.add_argument("--runs", type=int, default=3, help="Paired repeats per suite on QEMU")
    ap.add_argument("--port", default="/dev/ttyACM0", help="Rock 5B Type-C CDC ACM port")
    ap.add_argument("--out", default="", help="Output directory (defaults to results/<board>)")
    ap.add_argument("--no-sync", action="store_true", help="Skip rsync to remote host")
    args = ap.parse_args()

    ctx = bench.RemoteContext()
    if args.no_sync:
        ctx.synced = True
    out_dir = Path(args.out) if args.out else (
        bench.REPO_ROOT / "results" / ("qemu_cortex_a53" if args.target == "qemu" else "rock_5b")
    )
    out_dir.mkdir(parents=True, exist_ok=True)

    if args.target == "qemu":
        selected = list(ALL_QEMU_SUITES) if args.suites == "all" else [s.strip() for s in args.suites.split(",") if s.strip()]
        cpu_list, audit = ctx.audit_and_pick_cpus(4)
        print(f"Remote host {ctx.host} pinned CPUs: {cpu_list} (audit={audit})", flush=True)
        all_res: dict[str, Any] = {
            "timestamp_utc": datetime.now(timezone.utc).isoformat(),
            "target": "qemu_cortex_a53",
            "host_audit": audit,
            "suites": {},
        }
        dispatch = {
            "coremark": lambda: run_qemu_coremark(ctx, out_dir, args.runs),
            "coremark_pro": lambda: run_qemu_coremark_pro(ctx, out_dir, args.runs),
            "thread_metric": lambda: run_qemu_thread_metric(ctx, out_dir, args.runs),
            "kernel_latency": lambda: run_qemu_kernel_latency(ctx, out_dir, args.runs),
            "host_regression": lambda: run_qemu_host_regression(ctx, out_dir, args.runs),
            "vmexit": lambda: run_qemu_vmexit(ctx, out_dir, args.runs),
            "mem_io": lambda: run_qemu_mem_io(ctx, out_dir, args.runs),
            "multi_vm": lambda: run_qemu_multi_vm(ctx, out_dir, args.runs),
            "smp_guest": lambda: run_qemu_smp_guest(ctx, out_dir, args.runs),
            "ivshmem_ipc": lambda: run_qemu_ivshmem_ipc(ctx, out_dir, args.runs),
            "lifecycle_boot": lambda: run_qemu_lifecycle_boot(ctx, out_dir, args.runs),
            "irq_latency": lambda: run_qemu_irq_latency(ctx, out_dir, args.runs),
            "footprint": lambda: {"rows": fp_mod.collect_footprint(ctx, "qemu", out_dir)},
            "xen": lambda: run_qemu_xen(ctx, out_dir, args.runs, all_res["suites"]),
        }
        for s in selected:
            if s not in dispatch:
                raise SystemExit(f"Unknown QEMU suite: {s}")
            all_res["suites"][s] = dispatch[s]()
        (out_dir / "metadata.json").write_text(json.dumps(all_res, indent=2), encoding="utf-8")
    else:
        selected = list(ALL_ROCK5B_SUITES) if args.suites == "all" else [s.strip() for s in args.suites.split(",") if s.strip()]
        all_res = {
            "timestamp_utc": datetime.now(timezone.utc).isoformat(),
            "target": "rock_5b/rk3588/smp",
            "port": args.port,
            "suites": run_rock5b_suites(ctx, selected, out_dir, args.port),
        }
        (out_dir / "metadata.json").write_text(json.dumps(all_res, indent=2), encoding="utf-8")

    print(f"Done! Results saved under {out_dir}", flush=True)
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
