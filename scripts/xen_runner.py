#!/usr/bin/env python3
# SPDX-FileCopyrightText: Copyright The Zephyr Project Contributors
# SPDX-License-Identifier: Apache-2.0

"""Dimension D7: Xen 4.20.4 ARM64 Dom0less comparison runner on devstation1."""

from __future__ import annotations

import json
import re
import shlex
import statistics
from typing import Any

import common as bench

XEN_IMAGE_REMOTE = "/data/home/byx/zvisor/external/xen/extracted/boot/xen-4.20-arm64"
XEN_LOAD_ADDR = 0x4A000000


def strip_xen_prefix(text: str) -> str:
    lines: list[str] = []
    started = "Freed " not in text
    for raw in bench.strip_ansi(text).splitlines():
        if not started:
            if "Freed " in raw and "init memory" in raw:
                started = True
            continue
        line = re.sub(r"^\((?:XEN|d\d+)\)\s*", "", raw)
        if re.match(r"^d\d+v\d+\s+vpl011:", line):
            continue
        lines.append(line)
    return "\n".join(lines)


def build_xen_payload(
    ctx: bench.RemoteContext,
    build_subdir: str,
    payload_rel: str,
    extra_cmake: tuple[str, ...] = (),
    board: str = "qemu_cortex_a53",
) -> str:
    cmake_args = [
        "-DEXTRA_CONF_FILE=/ws/zvisor-benchmark/common/xen_dom0less.conf",
        "-DDTC_OVERLAY_FILE=/ws/zvisor-benchmark/common/xen_dom0less.overlay",
        *extra_cmake,
    ]
    bdir = ctx.west_build(
        build_subdir,
        payload_rel,
        board=board,
        sysbuild=False,
        cmake_args=cmake_args,
    )
    return f"{bdir}/zephyr/zephyr.bin"


def run_xen_dom0less(
    ctx: bench.RemoteContext,
    *,
    guest_bin: str,
    dtb_subdir: str,
    done_markers: tuple[str, ...],
    timeout: int = 120,
    domu_cpus: int = 1,
) -> str:
    qemu_smp = max(2, domu_cpus + 1)
    if not ctx.cpu_list:
        ctx.audit_and_pick_cpus(max(4, qemu_smp))
    cpu_list = ctx.cpu_list
    dtb_dir = f"{ctx.ws}/builds/{dtb_subdir}"
    py_script = f"""
import json, os, select, subprocess, sys, time
from pathlib import Path

dtb_dir = Path({json.dumps(dtb_dir)})
dtb_dir.mkdir(parents=True, exist_ok=True)
guest_bin = Path({json.dumps(guest_bin)})
raw_dtb = dtb_dir / "qemu_virt.dtb"
raw_dts = dtb_dir / "qemu_virt.dts"
patched_dts = dtb_dir / "xen_dom0less.dts"
out_dtb = dtb_dir / "xen_dom0less.dtb"
qemu = {json.dumps(ctx.qemu)}

subprocess.run([
    qemu,
    "-machine", f"virt,secure=off,virtualization=on,gic-version=3,dtb-randomness=off,dumpdtb={{raw_dtb}}",
    "-cpu", "cortex-a53", "-smp", "{qemu_smp}", "-m", "512M",
], check=True, stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)
subprocess.run(["dtc", "-I", "dtb", "-O", "dts", "-o", str(raw_dts), str(raw_dtb)],
               check=True, stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)

size = guest_bin.stat().st_size
domu = f'''
/ {{{{
    chosen {{{{
        #address-cells = <2>;
        #size-cells = <2>;
        xen,xen-bootargs = "console=dtuart dtuart=serial0 sched=credit2";

        domU1 {{{{
            compatible = "xen,domain";
            #address-cells = <2>;
            #size-cells = <2>;
            memory = <0x0 0x4000>;
            cpus = <{domu_cpus}>;
            vpl011;

            module@{XEN_LOAD_ADDR:x} {{{{
                compatible = "multiboot,kernel", "multiboot,module";
                reg = <0x0 0x{XEN_LOAD_ADDR:08x} 0x0 0x{{size:08x}}>;
            }}}};
        }}}};
    }}}};
}}}};
'''
patched_dts.write_text(raw_dts.read_text() + "\\n" + domu)
subprocess.run(["dtc", "-I", "dts", "-O", "dtb", "-o", str(out_dtb), str(patched_dts)],
               check=True, stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)

argv = [
    "taskset", "--cpu-list", {json.dumps(cpu_list)},
    qemu,
    "-machine", "virt,secure=off,virtualization=on,gic-version=3,dtb-randomness=off",
    "-cpu", "cortex-a53", "-smp", "{qemu_smp}", "-m", "512M",
    "-accel", "tcg,thread=multi", "-display", "none", "-monitor", "none", "-serial", "stdio",
    "-kernel", {json.dumps(XEN_IMAGE_REMOTE)},
    "-dtb", str(out_dtb),
    "-device", f"loader,file={{guest_bin}},addr=0x{XEN_LOAD_ADDR:x},force-raw=on",
]
markers = {json.dumps(list(done_markers))}
p = subprocess.Popen(argv, stdout=subprocess.PIPE, stderr=subprocess.STDOUT, bufsize=0)
buf = bytearray()
t0 = time.monotonic()
found = False
try:
    while time.monotonic() - t0 < {int(timeout)}:
        r, _, _ = select.select([p.stdout], [], [], 0.2)
        if r:
            c = os.read(p.stdout.fileno(), 4096)
            if not c: break
            buf.extend(c)
            txt = buf.decode("utf-8", "replace")
            if any(m in txt for m in markers):
                found = True
                time.sleep(0.05)
                break
        if p.poll() is not None:
            break
finally:
    if p.poll() is None:
        p.terminate()
        try: p.wait(timeout=3)
        except subprocess.TimeoutExpired: p.kill(); p.wait()
sys.stdout.write(buf.decode("utf-8", "replace"))
sys.exit(0 if found else 2)
"""
    res = ctx.ssh(f"python3 -c {shlex.quote(py_script)}", timeout=timeout + 30, check=False)
    if res.returncode != 0:
        raise RuntimeError(f"Xen 4.20 run failed (rc={res.returncode}):\n{res.stdout[-3000:]}\n{res.stderr[-1000:]}")
    return strip_xen_prefix(res.stdout)


def run_xen_suite(ctx: bench.RemoteContext, repeats: int = 3, coremark_iters: int = 30000) -> dict[str, Any]:
    out: dict[str, Any] = {}

    # 1. Xen CoreMark
    cm_bin = build_xen_payload(
        ctx,
        "xen_coremark",
        "suites/coremark/payload",
        extra_cmake=(
            f"-DCOREMARK_SOURCE_DIR={ctx.external}/coremark",
            f"-DCOREMARK_ITERATIONS={coremark_iters}",
        ),
    )
    cm_scores = []
    for _ in range(repeats):
        txt = run_xen_dom0less(
            ctx,
            guest_bin=cm_bin,
            dtb_subdir="xen_dtb_coremark",
            done_markers=("COREMARK BENCHMARK COMPLETE",),
        )
        cm_scores.append(bench.parse_coremark(txt)["score"])
    out["coremark"] = {"scores": cm_scores, "median": statistics.median(cm_scores)}

    # 2. Xen Thread-Metric (basic, preemptive, interrupt_preemption, message)
    tm_results: dict[str, Any] = {}
    for key, sym, label in bench.THREAD_METRIC_SUITES:
        tm_bin = build_xen_payload(
            ctx,
            f"xen_tm_{key}",
            "suites/thread_metric/payload",
            extra_cmake=(f"-DCONFIG_{sym}=y", "-DCONFIG_ZVISOR_TM_DURATION_SEC=3", "-DCONFIG_ZVISOR_TM_PERIODS=2"),
        )
        vals = []
        for _ in range(repeats):
            txt = run_xen_dom0less(
                ctx,
                guest_bin=tm_bin,
                dtb_subdir=f"xen_dtb_tm_{key}",
                done_markers=("THREAD_METRIC COMPLETE",),
            )
            vals.append(bench.parse_thread_metric(txt)["median_total"])
        tm_results[key] = {"label": label, "median": statistics.median(vals), "runs": vals}
    out["thread_metric"] = tm_results

    # 3. Xen kernel_latency (30 ops)
    kl_bin = build_xen_payload(ctx, "xen_kernel_latency", "suites/kernel_latency/payload")
    kl_runs = []
    for _ in range(repeats):
        txt = run_xen_dom0less(
            ctx,
            guest_bin=kl_bin,
            dtb_subdir="xen_dtb_kl",
            done_markers=("PROJECT EXECUTION SUCCESSFUL",),
        )
        kl_runs.append(bench.parse_kernel_latency(txt)["metrics"])
    kl_med: dict[str, dict[str, float]] = {}
    for k in kl_runs[0]:
        kl_med[k] = {
            "p50_ns": statistics.median(r[k]["p50_ns"] for r in kl_runs),
            "mean_ns": statistics.median(r[k]["mean_ns"] for r in kl_runs),
            "p99_ns": statistics.median(r[k]["p99_ns"] for r in kl_runs),
        }
    out["kernel_latency"] = kl_med

    # 4. Xen vmexit microbenchmark
    vmx_bin = build_xen_payload(
        ctx,
        "xen_vmexit",
        "suites/vmexit/payload",
        extra_cmake=("-DCONFIG_ZVISOR_VMEXIT_GUEST_MODE=y", "-DCONFIG_ZVISOR_VMEXIT_XEN_MODE=y"),
    )
    vmx_runs = []
    for _ in range(repeats):
        txt = run_xen_dom0less(
            ctx,
            guest_bin=vmx_bin,
            dtb_subdir="xen_dtb_vmexit",
            done_markers=("VMEXIT BENCHMARK COMPLETE",),
        )
        vmx_runs.append(bench.parse_vmexit(txt)["metrics"])
    vmx_med: dict[str, dict[str, float]] = {}
    for k in vmx_runs[0]:
        vmx_med[k] = {
            "p50_ns": statistics.median(r[k]["p50_ns"] for r in vmx_runs),
            "mean_ns": statistics.median(r[k]["mean_ns"] for r in vmx_runs),
            "p99_ns": statistics.median(r[k]["p99_ns"] for r in vmx_runs),
        }
    out["vmexit"] = vmx_med

    # 5. Xen mem_io (STREAM, 8 MiB Stage-2 TLB walk, TLBI refill, emulated GICD/vPL011)
    mem_bin = build_xen_payload(
        ctx,
        "xen_mem_io",
        "suites/mem_io/payload",
        extra_cmake=("-DCONFIG_ZVISOR_MEM_IO_XEN_MODE=y",),
    )
    mem_runs = []
    for _ in range(repeats):
        txt = run_xen_dom0less(
            ctx,
            guest_bin=mem_bin,
            dtb_subdir="xen_dtb_mem_io",
            done_markers=("MEM_IO BENCHMARK COMPLETE",),
            timeout=180,
        )
        mem_runs.append(bench.parse_rate_records(txt, "M", "MEM_IO BENCHMARK COMPLETE")["metrics"])
    mem_med: dict[str, dict[str, Any]] = {}
    for k in mem_runs[0]:
        mem_med[k] = {
            "unit": mem_runs[0][k]["unit"],
            "value": statistics.median(r[k]["value"] for r in mem_runs),
        }
    out["mem_io"] = mem_med

    # 6. Xen irq_latency (vTimer ISR & E2E wakeup WCET)
    irq_bin = build_xen_payload(ctx, "xen_irq_latency", "suites/irq_latency/payload")
    irq_runs = []
    for _ in range(repeats):
        txt = run_xen_dom0less(
            ctx,
            guest_bin=irq_bin,
            dtb_subdir="xen_dtb_irq_latency",
            done_markers=("IRQ_LATENCY BENCHMARK COMPLETE",),
            timeout=120,
        )
        irq_runs.append(bench.parse_irq_latency(txt)["metrics"])
    irq_med: dict[str, dict[str, float]] = {}
    for k in irq_runs[0]:
        irq_med[k] = {
            "p50_ns": statistics.median(r[k]["p50_ns"] for r in irq_runs),
            "p99_ns": statistics.median(r[k]["p99_ns"] for r in irq_runs),
            "max_ns": statistics.median(r[k]["max_ns"] for r in irq_runs),
        }
    out["irq_latency"] = irq_med

    # 7. Xen 2-vCPU smp_guest (ALU, spinlock, cross-vCPU IPI, 2-vCPU memcpy)
    smp_bin = build_xen_payload(
        ctx,
        "xen_smp_guest",
        "suites/smp_guest/payload",
        board="qemu_cortex_a53/qemu_cortex_a53/smp",
    )
    smp_runs = []
    for _ in range(repeats):
        txt = run_xen_dom0less(
            ctx,
            guest_bin=smp_bin,
            dtb_subdir="xen_dtb_smp_guest",
            done_markers=("SMP_GUEST BENCHMARK COMPLETE",),
            timeout=180,
            domu_cpus=2,
        )
        smp_runs.append(bench.parse_rate_records(txt, "SMP", "SMP_GUEST BENCHMARK COMPLETE")["metrics"])
    smp_med: dict[str, dict[str, Any]] = {}
    for k in smp_runs[0]:
        smp_med[k] = {
            "unit": smp_runs[0][k]["unit"],
            "value": statistics.median(r[k]["value"] for r in smp_runs),
        }
    out["smp_guest"] = smp_med

    return out
