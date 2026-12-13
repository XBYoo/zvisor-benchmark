#!/usr/bin/env python3
# SPDX-FileCopyrightText: Copyright The Zephyr Project Contributors
# SPDX-License-Identifier: Apache-2.0

"""Shared remote-build, QEMU execution, host hygiene, Kconfig parity, and parsing library."""

from __future__ import annotations

import csv
import json
import math
import os
import re
import shlex
import statistics
import subprocess
from dataclasses import dataclass, field
from pathlib import Path
from typing import Any

REPO_ROOT = Path(__file__).resolve().parent.parent
DEFAULT_REMOTE_HOST = os.environ.get("ZVISOR_BENCH_REMOTE", "devstation1")
DEFAULT_REMOTE_WS = os.environ.get("ZVISOR_BENCH_REMOTE_WS", "/data/home/byx/zvisor-bench-ws")
DEFAULT_REMOTE_IMAGE = os.environ.get(
    "ZVISOR_BENCH_CONTAINER_IMAGE",
    "registry.jcsmt.com/infra/ci/zephyr-builder:1.0.1-r5",
)
DEFAULT_REMOTE_QEMU = os.environ.get("ZVISOR_BENCH_QEMU", "/usr/bin/qemu-system-aarch64")
DEFAULT_REMOTE_EXTERNAL = os.environ.get("ZVISOR_BENCH_REMOTE_EXTERNAL", "/data/home/byx/zvisor/external")
DEFAULT_REMOTE_MODULES = os.environ.get("ZVISOR_BENCH_REMOTE_MODULES", "/data/home/byx/zvisor/modules")

ZVISOR_COMPLETE = "ZVISOR BENCHMARK COMPLETE"
ANSI_RE = re.compile(r"\x1b\[[0-9;]*[A-Za-z]")

THREAD_METRIC_SUITES = (
    ("basic", "ZVISOR_TM_BASIC", "Basic Processing"),
    ("cooperative", "ZVISOR_TM_COOPERATIVE", "Cooperative Scheduling"),
    ("preemptive", "ZVISOR_TM_PREEMPTIVE", "Preemptive Scheduling"),
    ("interrupt", "ZVISOR_TM_INTERRUPT", "Interrupt Processing"),
    ("interrupt_preemption", "ZVISOR_TM_INTERRUPT_PREEMPTION", "Interrupt Preemption"),
    ("message", "ZVISOR_TM_MESSAGE", "Message Processing"),
    ("synchronization", "ZVISOR_TM_SYNCHRONIZATION", "Synchronization Processing"),
    ("memory_allocation", "ZVISOR_TM_MEMORY_ALLOCATION", "Memory Allocation"),
)

COREMARK_PRO_WORKLOADS = {
    "linear_alg": ("ZVISOR_CMPRO_LINEAR_ALG", "linear_alg-mid-100x100-sp", "LINPACK 100x100 (FP32)", 32, 20),
    "loops": ("ZVISOR_CMPRO_LOOPS", "loops-all-mid-10k-sp", "Livermore Loops 10k (FP32)", 32, 2),
    "nnet": ("ZVISOR_CMPRO_NNET", "nnet_test", "Neural Network (FP64)", 64, 3),
    "radix2": ("ZVISOR_CMPRO_RADIX2", "radix2-big-64k", "64K Radix-2 FFT (FP64)", 64, 200),
}

COMMON_PARITY_KEYS = (
    "ARM_MMU",
    "ARMV8_A_NS",
    "FPU",
    "FPU_SHARING",
    "ARM64_SVE",
    "SMP",
    "MP_MAX_NUM_CPUS",
    "TIMESLICING",
    "PM",
    "SYS_CLOCK_TICKS_PER_SEC",
    "SPEED_OPTIMIZATIONS",
    "SIZE_OPTIMIZATIONS",
    "ASSERT",
)


@dataclass
class RemoteContext:
    host: str = DEFAULT_REMOTE_HOST
    ws: str = DEFAULT_REMOTE_WS
    image: str = DEFAULT_REMOTE_IMAGE
    qemu: str = DEFAULT_REMOTE_QEMU
    external: str = DEFAULT_REMOTE_EXTERNAL
    modules: str = DEFAULT_REMOTE_MODULES
    synced: bool = False
    cpu_list: str | None = None
    host_audit: dict[str, Any] = field(default_factory=dict)

    def ssh(self, cmd: str, *, timeout: int = 300, check: bool = True) -> subprocess.CompletedProcess[str]:
        return subprocess.run(
            ["ssh", "-o", "BatchMode=yes", self.host, cmd],
            text=True,
            capture_output=True,
            timeout=timeout,
            check=check,
        )

    def sync_repo(self) -> None:
        if self.synced:
            return
        cmd = [
            "rsync",
            "-az",
            "--delete",
            "--exclude=.git",
            "--exclude=results/",
            "--exclude=__pycache__/",
            "--exclude=*.pyc",
            "--exclude=.pytest_cache/",
            f"{REPO_ROOT}/",
            f"{self.host}:{self.ws}/zvisor-benchmark/",
        ]
        subprocess.run(cmd, check=True)
        self.synced = True

    def podman_cmd(self, inner_cmd: str) -> str:
        prep = "mkdir -p /tmp/zhome /ws/builds/.ccache && "
        return (
            f"podman run --rm -u 0:0 --security-opt label=disable "
            f"-e HOME=/tmp/zhome "
            f"-e CCACHE_DIR=/ws/builds/.ccache "
            f"-e COREMARK_SOURCE_DIR={shlex.quote(self.external + '/coremark')} "
            f"-e COREMARK_PRO_SOURCE_DIR={shlex.quote(self.external + '/coremark-pro')} "
            f"-v {shlex.quote(self.ws)}:/ws "
            f"-v {shlex.quote(self.modules)}:{shlex.quote(self.modules)}:ro "
            f"-v {shlex.quote(self.external)}:{shlex.quote(self.external)}:ro "
            f"-w /ws {shlex.quote(self.image)} "
            f"bash -lc {shlex.quote(prep + inner_cmd)}"
        )

    def west_build(
        self,
        build_subdir: str,
        app_rel: str,
        board: str,
        *,
        sysbuild: bool = False,
        cmake_args: list[str] | tuple[str, ...] = (),
        timeout: int = 300,
        zephyr_base: str | None = None,
    ) -> str:
        """Run `west build` inside the remote container and return remote build path."""
        self.sync_repo()
        bdir = f"/ws/builds/{build_subdir}"
        parts = [
            "/opt/zephyr-ci-venv/bin/west",
            "build",
            "-p",
            "always",
            "-b",
            board,
        ]
        if sysbuild:
            parts.append("--sysbuild")
        parts.extend(["-d", bdir, f"/ws/zvisor-benchmark/{app_rel}"])
        if cmake_args:
            parts.append("--")
            parts.extend(cmake_args)
        inner = " ".join(shlex.quote(p) for p in parts)
        if zephyr_base:
            inner = f"ZEPHYR_BASE={shlex.quote(zephyr_base)} " + inner
        res = self.ssh(self.podman_cmd(inner), timeout=timeout, check=False)
        if res.returncode != 0:
            raise RuntimeError(
                f"Remote west build failed ({build_subdir}):\n"
                f"CMD: {inner}\nSTDOUT:\n{res.stdout[-4000:]}\nSTDERR:\n{res.stderr[-4000:]}"
            )
        return f"{self.ws}/builds/{build_subdir}"

    def build_bare_boot_shim(self, target_cpu: int = 1, entry_addr: int = 0x47000000) -> str:
        """Assemble bare_boot.S on devstation1 using Zephyr SDK aarch64 gcc."""
        self.sync_repo()
        out_name = f"bare_boot_cpu{target_cpu}_{entry_addr:x}.elf"
        inner = (
            f"mkdir -p /ws/builds/shims && "
            f"/opt/toolchains/zephyr-sdk-1.0.1/gnu/aarch64-zephyr-elf/bin/aarch64-zephyr-elf-gcc "
            f"-nostdlib -nostartfiles "
            f"-DBENCH_TARGET_CPU={target_cpu} -DBENCH_ENTRY=0x{entry_addr:x} "
            f"-T /ws/zvisor-benchmark/common/bare_boot.ld "
            f"/ws/zvisor-benchmark/common/bare_boot.S "
            f"-o /ws/builds/shims/{out_name}"
        )
        res = self.ssh(self.podman_cmd(inner), timeout=60, check=False)
        if res.returncode != 0:
            raise RuntimeError(f"bare_boot.S build failed:\n{res.stdout}\n{res.stderr}")
        return f"{self.ws}/builds/shims/{out_name}"

    def audit_and_pick_cpus(self, count: int = 4) -> tuple[str, dict[str, Any]]:
        """Sample remote /proc/stat over 150ms, pick quietest physical cores, and audit host."""
        py_probe = r"""
import json, os, time
from pathlib import Path

def read_stat():
    res = {}
    for line in Path('/proc/stat').read_text().splitlines():
        if line.startswith('cpu') and line[3:4].isdigit():
            p = line.split()
            cpu = int(p[0][3:])
            vals = [int(x) for x in p[1:]]
            idle = vals[3] + (vals[4] if len(vals) > 4 else 0)
            res[cpu] = (sum(vals), idle)
    return res

s1 = read_stat()
time.sleep(0.15)
s2 = read_stat()
busy = {}
for c, (t1, i1) in s1.items():
    t2, i2 = s2[c]
    dt = max(t2 - t1, 1)
    busy[c] = round((1.0 - (i2 - i1) / dt) * 100.0, 2)

# Group by physical core (package_id, core_id) to pick distinct physical cores, skipping CPU 0.
cores = {}
for c in sorted(busy):
    if c == 0:
        continue
    topo = Path(f'/sys/devices/system/cpu/cpu{c}/topology')
    try:
        pkg = int((topo / 'physical_package_id').read_text().strip())
        cid = int((topo / 'core_id').read_text().strip())
    except OSError:
        pkg, cid = 0, c
    cores.setdefault((pkg, cid), []).append(c)

# Score each physical core by max utilization across its SMT siblings.
scored = []
for (pkg, cid), cpus in cores.items():
    max_b = max(busy.get(x, 100.0) for x in cpus)
    scored.append((pkg, max_b, cpus[0], cpus))

# Prefer quietest socket
pkgs = {}
for pkg, max_b, first_c, cpus in scored:
    pkgs.setdefault(pkg, []).append((max_b, first_c))
best_pkg = min(pkgs, key=lambda p: sum(x[0] for x in pkgs[p]) / max(len(pkgs[p]), 1))
cand = sorted(pkgs[best_pkg])
picked = [c for _, c in cand[:int(os.environ.get('PICK_N', '4'))]]

govs = set()
for c in picked:
    gp = Path(f'/sys/devices/system/cpu/cpu{c}/cpufreq/scaling_governor')
    if gp.exists():
        govs.add(gp.read_text().strip())

loadavg = Path('/proc/loadavg').read_text().strip().split()[:3]
print(json.dumps({
    'picked_cpus': picked,
    'picked_util_pct': {str(c): busy.get(c, 0.0) for c in picked},
    'socket': best_pkg,
    'total_logical_cpus': len(busy),
    'governors': sorted(govs),
    'loadavg': loadavg,
}))
"""
        res = self.ssh(f"PICK_N={count} python3 -c {shlex.quote(py_probe)}", timeout=30)
        audit = json.loads(res.stdout.strip())
        cpu_list = ",".join(str(c) for c in audit["picked_cpus"])
        self.cpu_list = cpu_list
        self.host_audit = audit
        return cpu_list, audit

    def run_qemu(
        self,
        *,
        kernel_elf: str,
        smp: int = 2,
        mem_mb: int = 256,
        loader_bin: str | None = None,
        loader_addr: int = 0x47000000,
        done_markers: tuple[str, ...] = (ZVISOR_COMPLETE,),
        timeout: int = 90,
        cpu_list: str | None = None,
    ) -> str:
        """Run pinned QEMU on devstation1, stopping immediately once any done_marker appears."""
        if cpu_list is None:
            if not self.cpu_list:
                self.audit_and_pick_cpus(max(smp + 1, 4))
            cpu_list = self.cpu_list

        qemu_argv = [
            "taskset",
            "--cpu-list",
            cpu_list,
            self.qemu,
            "-M",
            "virt,secure=off,virtualization=on,gic-version=3",
            "-cpu",
            "cortex-a53",
            "-smp",
            str(smp),
            "-m",
            str(mem_mb),
            "-accel",
            "tcg,thread=multi",
            "-display",
            "none",
            "-monitor",
            "none",
            "-serial",
            "stdio",
            "-kernel",
            kernel_elf,
        ]
        if loader_bin:
            qemu_argv.extend(["-device", f"loader,file={loader_bin},addr=0x{loader_addr:x},force-raw=on"])

        wrapper = (
            "import json, os, select, signal, subprocess, sys, time\n"
            f"argv = {json.dumps(qemu_argv)}\n"
            f"markers = {json.dumps(list(done_markers))}\n"
            f"timeout = {int(timeout)}\n"
            "p = subprocess.Popen(argv, stdout=subprocess.PIPE, stderr=subprocess.STDOUT, bufsize=0)\n"
            "buf = bytearray()\n"
            "t0 = time.monotonic()\n"
            "found = False\n"
            "try:\n"
            "    while time.monotonic() - t0 < timeout:\n"
            "        r, _, _ = select.select([p.stdout], [], [], 0.2)\n"
            "        if r:\n"
            "            chunk = os.read(p.stdout.fileno(), 4096)\n"
            "            if not chunk:\n"
            "                break\n"
            "            buf.extend(chunk)\n"
            "            text = buf.decode('utf-8', 'replace')\n"
            "            if any(m in text for m in markers):\n"
            "                found = True\n"
            "                time.sleep(0.05)\n"
            "                while select.select([p.stdout], [], [], 0.02)[0]:\n"
            "                    c2 = os.read(p.stdout.fileno(), 4096)\n"
            "                    if not c2: break\n"
            "                    buf.extend(c2)\n"
            "                break\n"
            "        if p.poll() is not None:\n"
            "            break\n"
            "finally:\n"
            "    if p.poll() is None:\n"
            "        p.terminate()\n"
            "        try: p.wait(timeout=3)\n"
            "        except subprocess.TimeoutExpired: p.kill(); p.wait()\n"
            "sys.stdout.write(buf.decode('utf-8', 'replace'))\n"
            "sys.exit(0 if found else 2)\n"
        )
        res = self.ssh(f"python3 -c {shlex.quote(wrapper)}", timeout=timeout + 25, check=False)
        if res.returncode != 0:
            raise RuntimeError(
                f"QEMU run timed out or failed (rc={res.returncode}, markers={done_markers}):\n"
                f"{res.stdout[-3000:]}\n{res.stderr[-1000:]}"
            )
        return strip_ansi(res.stdout)

    def read_remote_file(self, remote_path: str) -> str:
        res = self.ssh(f"cat {shlex.quote(remote_path)}", timeout=30)
        return res.stdout

    def fetch_remote_file(self, remote_path: str, local_path: Path) -> Path:
        local_path.parent.mkdir(parents=True, exist_ok=True)
        subprocess.run(
            ["scp", "-q", f"{self.host}:{remote_path}", str(local_path)],
            check=True,
        )
        return local_path


def strip_ansi(text: str) -> str:
    return ANSI_RE.sub("", text).replace("\r\n", "\n").replace("\r", "\n")


def parse_kconfig(text: str) -> dict[str, str]:
    cfg: dict[str, str] = {}
    for line in text.splitlines():
        line = line.strip()
        if line.startswith("CONFIG_") and "=" in line:
            k, v = line.split("=", 1)
            cfg[k[7:]] = v
        elif line.startswith("# CONFIG_") and line.endswith(" is not set"):
            k = line[9 : -len(" is not set")]
            cfg[k] = "n"
    return cfg


def check_kconfig_parity(bare_cfg_text: str, guest_cfg_text: str, keys: tuple[str, ...] = COMMON_PARITY_KEYS) -> list[str]:
    b = parse_kconfig(bare_cfg_text)
    g = parse_kconfig(guest_cfg_text)
    mismatches = []
    for k in keys:
        bv, gv = b.get(k, "n"), g.get(k, "n")
        if bv != gv:
            mismatches.append(f"CONFIG_{k}: bare={bv} vs guest={gv}")
    return mismatches


def parse_metadata_and_host(text: str) -> tuple[dict[str, int] | None, dict[str, Any] | None]:
    meta = None
    host = None
    for raw in strip_ansi(text).splitlines():
        line = raw.strip()
        if line.startswith("B,"):
            parts = line.split(",")
            if len(parts) == 8:
                meta = {
                    "version": int(parts[1]),
                    "counter_hz": int(parts[2]),
                    "mpidr": int(parts[3]),
                    "el": int(parts[4]),
                    "param0": int(parts[5]),
                    "param1": int(parts[6]),
                    "cpus": int(parts[7]),
                }
        elif line.startswith("H,"):
            parts = line.split(",")
            if len(parts) == 5:
                host = {
                    "vms": int(parts[1]),
                    "total_vcpus": int(parts[2]),
                    "vm0_vcpus": int(parts[3]),
                    "cpu_mask": int(parts[4], 16),
                }
    return meta, host


def parse_coremark(text: str) -> dict[str, Any]:
    clean = strip_ansi(text)
    if "Correct operation validated." not in clean:
        raise ValueError("CoreMark missing validation pass marker")
    m_score = re.search(r"Iterations/Sec\s*:\s*([0-9.]+)", clean)
    m_ticks = re.search(r"Total ticks\s*:\s*(\d+)", clean)
    m_iters = re.search(r"Iterations\s*:\s*(\d+)", clean)
    if not m_score:
        raise ValueError("CoreMark missing Iterations/Sec")
    meta, host = parse_metadata_and_host(clean)
    exact = float(m_score.group(1))
    if m_ticks and m_iters and meta and int(m_ticks.group(1)) > 0:
        exact = int(m_iters.group(1)) * meta["counter_hz"] / int(m_ticks.group(1))
    return {
        "score": exact,
        "reported_score": float(m_score.group(1)),
        "ticks": int(m_ticks.group(1)) if m_ticks else 0,
        "iterations": int(m_iters.group(1)) if m_iters else 0,
        "meta": meta,
        "host": host,
    }


def parse_coremark_pro(text: str, workload_key: str) -> dict[str, Any]:
    clean = strip_ansi(text)
    if "COREMARK_PRO BENCHMARK COMPLETE" not in clean:
        raise ValueError("CoreMark-PRO missing COMPLETE marker")
    _, wld_name, _, fp_bits, _ = COREMARK_PRO_WORKLOADS[workload_key]
    meta, host = parse_metadata_and_host(clean)
    phase = None
    verify_fails = None
    perf: dict[str, str] = {}
    prefix = f"-- {wld_name}:"
    for raw in clean.splitlines():
        line = raw.strip()
        if line.startswith("CMPRO_PHASE,"):
            phase = line.split(",", 1)[1].strip()
        elif phase == "VERIFY":
            m = re.search(r":fails=(\d+)", line)
            if m:
                verify_fails = int(m.group(1))
        elif phase == "PERF" and line.startswith(prefix):
            kv = line[len(prefix) :]
            if "=" in kv:
                k, v = kv.split("=", 1)
                perf[k.strip()] = v.strip()
    if verify_fails != 0:
        raise ValueError(f"CoreMark-PRO verification failed: fails={verify_fails}")
    if "workloads/sec" not in perf:
        raise ValueError(f"CoreMark-PRO missing PERF metrics: {perf}")
    return {
        "workload": wld_name,
        "fp_bits": fp_bits,
        "workloads_per_sec": float(perf["workloads/sec"]),
        "time_secs": float(perf.get("time(secs)", "0")),
        "iterations": int(perf.get("iterations", "0")),
        "verify_fails": verify_fails,
        "meta": meta,
        "host": host,
    }


def parse_thread_metric(text: str) -> dict[str, Any]:
    clean = strip_ansi(text)
    if "THREAD_METRIC COMPLETE" not in clean:
        raise ValueError("Thread-Metric missing COMPLETE marker")
    totals = [int(m.group(1)) for m in re.finditer(r"Time Period Total:\s*(\d+)", clean)]
    if not totals:
        raise ValueError("Thread-Metric missing Time Period Total")
    meta, host = parse_metadata_and_host(clean)
    return {
        "periods": totals,
        "median_total": statistics.median(totals),
        "mean_total": statistics.mean(totals),
        "meta": meta,
        "host": host,
    }


def parse_kernel_latency(text: str) -> dict[str, Any]:
    """Parse Zephyr ZTEST_BENCHMARK CSV output (S/M stats + P percentiles in cycles -> ns)."""
    clean = strip_ansi(text)
    if "PROJECT EXECUTION SUCCESSFUL" not in clean:
        raise ValueError("kernel_latency missing PROJECT EXECUTION SUCCESSFUL")
    meta, host = parse_metadata_and_host(clean)
    freq_hz = meta["counter_hz"] if meta else 62500000
    ns_per_tick = 1e9 / freq_hz
    metrics: dict[str, dict[str, float]] = {}
    for raw in clean.splitlines():
        line = raw.strip()
        if not line:
            continue
        row = next(csv.reader([line]))
        if not row:
            continue
        kind = row[0]
        if kind in ("S", "M") and len(row) >= 12:
            key = f"{row[1]}.{row[2]}"
            # S/M,suite,metric,samples,total,mean,stddev,stderr,min,min_idx,max,max_idx
            metrics.setdefault(key, {}).update(
                {
                    "samples": float(row[3]),
                    "mean_ns": float(row[5]) * ns_per_tick,
                    "min_ns": float(row[8]) * ns_per_tick,
                    "max_ns": float(row[10]) * ns_per_tick,
                }
            )
        elif kind == "P" and len(row) >= 10:
            key = f"{row[1]}.{row[2]}"
            # P,suite,metric,min,p50,p90,p99,p999,p9999,max
            metrics.setdefault(key, {}).update(
                {
                    "p50_ns": float(row[4]) * ns_per_tick,
                    "p90_ns": float(row[5]) * ns_per_tick,
                    "p99_ns": float(row[6]) * ns_per_tick,
                }
            )
    if not metrics:
        raise ValueError("kernel_latency parsed 0 metrics")
    return {"metrics": metrics, "freq_hz": freq_hz, "meta": meta, "host": host}


def parse_latency_records(text: str, prefix: str, complete_marker: str) -> dict[str, Any]:
    """Parse PREFIX,name,samples,min,p50,mean,p99,max tick records and convert to ns."""
    clean = strip_ansi(text)
    if complete_marker not in clean:
        raise ValueError(f"missing completion marker: {complete_marker}")
    meta, host = parse_metadata_and_host(clean)
    freq_hz = meta["counter_hz"] if meta else 62500000
    ns_per_tick = 1e9 / freq_hz
    metrics: dict[str, dict[str, float]] = {}
    for raw in clean.splitlines():
        line = raw.strip()
        if line.startswith(f"{prefix},"):
            p = line.split(",")
            if len(p) == 8:
                metrics[p[1]] = {
                    "samples": int(p[2]),
                    "min_ticks": float(p[3]),
                    "p50_ticks": float(p[4]),
                    "mean_ticks": float(p[5]),
                    "p99_ticks": float(p[6]),
                    "max_ticks": float(p[7]),
                    "min_ns": float(p[3]) * ns_per_tick,
                    "p50_ns": float(p[4]) * ns_per_tick,
                    "mean_ns": float(p[5]) * ns_per_tick,
                    "p99_ns": float(p[6]) * ns_per_tick,
                    "max_ns": float(p[7]) * ns_per_tick,
                }
    if not metrics:
        raise ValueError(f"parsed 0 {prefix}, records")
    return {"metrics": metrics, "freq_hz": freq_hz, "meta": meta, "host": host}


def parse_vmexit(text: str) -> dict[str, Any]:
    return parse_latency_records(text, "V", "VMEXIT BENCHMARK COMPLETE")


def parse_irq_latency(text: str) -> dict[str, Any]:
    return parse_latency_records(text, "IRQ", "IRQ_LATENCY BENCHMARK COMPLETE")


def parse_host_regression(text: str) -> dict[str, Any]:
    """Parse batched HR,name,samples,batch,min_ns,p50_ns,mean_ns,p99_ns,max_ns records."""
    clean = strip_ansi(text)
    if "HOST_REGRESSION BENCHMARK COMPLETE" not in clean:
        raise ValueError("host_regression missing HOST_REGRESSION BENCHMARK COMPLETE")
    meta, host = parse_metadata_and_host(clean)
    freq_hz = meta["counter_hz"] if meta else 62500000
    metrics: dict[str, dict[str, float]] = {}
    for raw in clean.splitlines():
        line = raw.strip()
        if line.startswith("HR,"):
            p = line.split(",")
            if len(p) == 9:
                metrics[p[1]] = {
                    "samples": int(p[2]),
                    "batch": int(p[3]),
                    "min_ns": float(p[4]),
                    "p50_ns": float(p[5]),
                    "mean_ns": float(p[6]),
                    "p99_ns": float(p[7]),
                    "max_ns": float(p[8]),
                }
    if not metrics:
        raise ValueError("host_regression parsed 0 HR, records")
    return {"metrics": metrics, "freq_hz": freq_hz, "meta": meta, "host": host}


def parse_rate_records(text: str, prefix: str, complete_marker: str) -> dict[str, Any]:
    """Parse M,/MV,/SMP, lines: PREFIX,name,unit,ticks,work_units."""
    clean = strip_ansi(text)
    if complete_marker not in clean:
        raise ValueError(f"missing completion marker: {complete_marker}")
    meta, host = parse_metadata_and_host(clean)
    freq_hz = meta["counter_hz"] if meta else 62500000
    metrics: dict[str, dict[str, Any]] = {}
    for raw in clean.splitlines():
        line = raw.strip()
        if line.startswith(f"{prefix},"):
            p = line.split(",")
            if len(p) == 5:
                name, unit, ticks, work = p[1], p[2], int(p[3]), int(p[4])
                secs = ticks / freq_hz if ticks > 0 else 1e-9
                if unit == "bytes":
                    val = (work / (1024.0 * 1024.0)) / secs  # MiB/s
                    display_unit = "MiB/s"
                else:
                    val = work / secs  # ops/s
                    display_unit = "ops/s"
                metrics[name] = {
                    "unit": display_unit,
                    "raw_unit": unit,
                    "ticks": ticks,
                    "work": work,
                    "secs": secs,
                    "value": val,
                    "ns_per_op": (secs * 1e9 / work) if (unit == "ops" and work > 0) else 0.0,
                }
    if not metrics:
        raise ValueError(f"parsed 0 {prefix}, records")
    return {"metrics": metrics, "freq_hz": freq_hz, "meta": meta, "host": host}


def pct_delta(val: float, base: float) -> float:
    if base == 0:
        return math.nan
    return ((val - base) / base) * 100.0


def write_csv(path: Path, fieldnames: list[str], rows: list[dict[str, Any]]) -> None:
    path.parent.mkdir(parents=True, exist_ok=True)
    with path.open("w", newline="", encoding="utf-8") as f:
        w = csv.DictWriter(f, fieldnames=fieldnames)
        w.writeheader()
        for r in rows:
            w.writerow(r)
