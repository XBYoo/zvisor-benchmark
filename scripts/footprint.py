#!/usr/bin/env python3
# SPDX-FileCopyrightText: Copyright The Zephyr Project Contributors
# SPDX-License-Identifier: Apache-2.0

"""Measure static ROM/RAM footprint of Native Zephyr vs ZVisor Host (0/1/2 VMs, 1/2/3 vCPUs).

Parses built ELF section headers on remote-build-host via readelf and subtracts any
embedded Guest payload blob (.rodata / zvisor payload section) so Host TCB
ROM/RAM overhead is isolated cleanly from Guest image size.
"""

from __future__ import annotations

import argparse
import re
import shlex
import sys
from pathlib import Path
from typing import Any

if str(Path(__file__).resolve().parent) not in sys.path:
    sys.path.insert(0, str(Path(__file__).resolve().parent))

import common as bench

READELF = "/opt/toolchains/zephyr-sdk-1.0.1/gnu/aarch64-zephyr-elf/bin/aarch64-zephyr-elf-readelf"


def parse_readelf_sections(text: str) -> dict[str, int]:
    """Sum ROM (ALLOC, non-WRITE) and RAM (ALLOC, WRITE) section sizes from readelf -S -W."""
    rom = 0
    ram = 0
    text_sz = 0
    rodata_sz = 0
    data_sz = 0
    bss_sz = 0
    noinit_sz = 0
    zvisor_payload_sz = 0

    for line in text.splitlines():
        m = re.match(
            r"^\s*\[\s*\d+\]\s+(\S+)\s+(\S+)\s+[0-9a-fA-F]+\s+[0-9a-fA-F]+\s+([0-9a-fA-F]+)\s+[0-9a-fA-F]+\s+(\S*)",
            line,
        )
        if not m:
            continue
        name, stype, size_hex, flags = m.group(1), m.group(2), m.group(3), m.group(4)
        if "A" not in flags:
            continue
        sz = int(size_hex, 16)
        if "zvisor_payload" in name or "zvisor_image" in name:
            zvisor_payload_sz += sz
        if "W" in flags:
            ram += sz
            if name == "bss":
                bss_sz += sz
            elif name == "noinit":
                noinit_sz += sz
            elif stype != "NOBITS":
                data_sz += sz
        else:
            rom += sz
            if name == "text":
                text_sz += sz
            elif name == "rodata":
                rodata_sz += sz

    return {
        "rom_total": rom,
        "ram_total": ram,
        "text": text_sz,
        "rodata": rodata_sz,
        "data": data_sz,
        "bss": bss_sz,
        "noinit": noinit_sz,
        "zvisor_payload_sec": zvisor_payload_sz,
    }


def collect_footprint(ctx: bench.RemoteContext, target: str, out_dir: Path) -> list[dict[str, Any]]:
    if target == "qemu":
        cases = (
            ("native_el1_0vm", "qemu_host_reg_native_el1/zephyr/zephyr.elf", ()),
            ("native_el2_0vm", "qemu_host_reg_native_el2/zephyr/zephyr.elf", ()),
            ("zvisor_host_0vm", "qemu_host_reg_zvisor_host_el2/zephyr/zephyr.elf", ()),
            (
                "zvisor_host_1vm_1vcpu",
                "qemu_vmexit_guest/vmexit/zephyr/zephyr.elf",
                ("qemu_vmexit_guest/vmexit_guest/zephyr/zvisor_payload.bin",),
            ),
            (
                "zvisor_host_1vm_2vcpu_smp",
                "qemu_smp_guest/smp_guest/zephyr/zephyr.elf",
                ("qemu_smp_guest/smp_guest_vm/zephyr/zvisor_payload.bin",),
            ),
            (
                "zvisor_host_2vm_2vcpu",
                "qemu_multivm_2vm_2vcpu_quiet/multi_vm/zephyr/zephyr.elf",
                (
                    "qemu_multivm_2vm_2vcpu_quiet/victim_guest/zephyr/zvisor_payload.bin",
                    "qemu_multivm_2vm_2vcpu_quiet/neighbor_guest/zephyr/zvisor_payload.bin",
                ),
            ),
            (
                "zvisor_host_2vm_3vcpu",
                "qemu_multivm_2vm_3vcpu_noisy/multi_vm/zephyr/zephyr.elf",
                (
                    "qemu_multivm_2vm_3vcpu_noisy/victim_guest/zephyr/zvisor_payload.bin",
                    "qemu_multivm_2vm_3vcpu_noisy/neighbor_guest/zephyr/zvisor_payload.bin",
                ),
            ),
        )
    else:
        cases = (
            ("native_el1_0vm", "r5b_host_reg_native_el1/zephyr/zephyr.elf", ()),
            ("native_el2_0vm", "r5b_host_reg_native_el2/zephyr/zephyr.elf", ()),
            ("zvisor_host_0vm", "r5b_host_reg_zvisor_host_el2/zephyr/zephyr.elf", ()),
            (
                "zvisor_host_1vm_1vcpu",
                "r5b_vmexit_guest/vmexit/zephyr/zephyr.elf",
                ("r5b_vmexit_guest/vmexit_guest/zephyr/zvisor_payload.bin",),
            ),
            (
                "zvisor_host_1vm_2vcpu_smp",
                "r5b_smp_guest/smp_guest/zephyr/zephyr.elf",
                ("r5b_smp_guest/smp_guest_vm/zephyr/zvisor_payload.bin",),
            ),
            (
                "zvisor_host_2vm_2vcpu_ipc",
                "r5b_ivshmem_ipc/ivshmem_ipc/zephyr/zephyr.elf",
                (
                    "r5b_ivshmem_ipc/ipc_initiator/zephyr/zvisor_payload.bin",
                    "r5b_ivshmem_ipc/ipc_responder/zephyr/zvisor_payload.bin",
                ),
            ),
        )

    rows: list[dict[str, Any]] = []
    base_rom: int | None = None
    base_ram: int | None = None

    for label, elf_rel, payload_rels in cases:
        elf_remote = f"/ws/builds/{elf_rel}"
        chk = ctx.ssh(f"test -f {shlex.quote(ctx.ws + '/builds/' + elf_rel)}", check=False)
        if chk.returncode != 0:
            continue
        res = ctx.ssh(ctx.podman_cmd(f"{READELF} -S -W {shlex.quote(elf_remote)}"), timeout=60)
        sec = parse_readelf_sections(res.stdout)

        embedded_bytes = 0
        for prel in payload_rels:
            sz_res = ctx.ssh(f"stat -c %s {shlex.quote(ctx.ws + '/builds/' + prel)} 2>/dev/null || echo 0")
            embedded_bytes += int(sz_res.stdout.strip() or "0")

        host_rom_excl = max(sec["rom_total"] - embedded_bytes, 0)
        if base_rom is None:
            base_rom = host_rom_excl
            base_ram = sec["ram_total"]

        rows.append(
            {
                "config": label,
                "text_bytes": sec["text"],
                "rodata_bytes": sec["rodata"],
                "embedded_guest_bytes": embedded_bytes,
                "host_rom_excl_guest_bytes": host_rom_excl,
                "host_ram_bytes": sec["ram_total"],
                "bss_bytes": sec["bss"],
                "noinit_bytes": sec["noinit"],
                "rom_delta_vs_el1_bytes": host_rom_excl - base_rom,
                "ram_delta_vs_el1_bytes": sec["ram_total"] - (base_ram or 0),
            }
        )

    if rows:
        bench.write_csv(out_dir / "footprint.csv", list(rows[0].keys()), rows)
    return rows


def main() -> int:
    ap = argparse.ArgumentParser(description="Collect Native vs ZVisor Host ROM/RAM footprint")
    ap.add_argument("--target", choices=("qemu", "rock5b"), default="qemu")
    args = ap.parse_args()
    ctx = bench.RemoteContext()
    out_dir = bench.REPO_ROOT / "results" / ("qemu_cortex_a53" if args.target == "qemu" else "rock_5b")
    rows = collect_footprint(ctx, args.target, out_dir)
    for r in rows:
        print(r)
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
