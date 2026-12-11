#!/usr/bin/env python3
# SPDX-FileCopyrightText: Copyright The Zephyr Project Contributors
# SPDX-License-Identifier: Apache-2.0

"""Unit tests for ZVisor benchmark parsers, Kconfig parity, and Rock 5B uImage generator."""

from __future__ import annotations

import struct
import sys
import unittest
import zlib
from pathlib import Path

SCRIPTS_DIR = Path(__file__).resolve().parent.parent
if str(SCRIPTS_DIR) not in sys.path:
    sys.path.insert(0, str(SCRIPTS_DIR))

import common as bench
import footprint as fp_mod
import rock5b_runner as r5b
import xen_runner as xen


class BenchmarkToolsTest(unittest.TestCase):
    def test_parse_vmexit(self):
        sample = """
H,1,1,1,0x1
B,1,62500000,0,1,500,1,1
V,timer.cntvct_pair,500,20,20,21.90,21,872
V,hvc.psci_version,500,10997,12073,12309.28,42950,46340
V,mmio.passthrough_pl031_read,500,70,70,74.99,72,2334
VMEXIT BENCHMARK COMPLETE
ZVISOR BENCHMARK COMPLETE
"""
        res = bench.parse_vmexit(sample)
        self.assertEqual(res["meta"]["counter_hz"], 62500000)
        self.assertEqual(res["host"]["vms"], 1)
        self.assertAlmostEqual(res["metrics"]["hvc.psci_version"]["p50_ticks"], 12073.0)
        self.assertAlmostEqual(res["metrics"]["hvc.psci_version"]["p50_ns"], 12073.0 * 16.0)
        self.assertAlmostEqual(res["metrics"]["mmio.passthrough_pl031_read"]["p50_ns"], 70.0 * 16.0)

    def test_parse_coremark(self):
        sample = """
B,1,62500000,1,1,1000,0,1
Total ticks      : 62500000
Iterations/Sec   : 1000.000000
Iterations       : 1000
Correct operation validated.
COREMARK BENCHMARK COMPLETE
"""
        res = bench.parse_coremark(sample)
        self.assertAlmostEqual(res["score"], 1000.0)
        self.assertEqual(res["iterations"], 1000)

    def test_parse_rate_records(self):
        sample = """
B,1,62500000,0,1,3,2000000,1
M,mem.stream_copy_32k,bytes,6250000,131072000
M,io.passthrough_pl031_read,ops,6250000,200000
MEM_IO BENCHMARK COMPLETE
"""
        res = bench.parse_rate_records(sample, "M", "MEM_IO BENCHMARK COMPLETE")
        self.assertEqual(res["metrics"]["mem.stream_copy_32k"]["unit"], "MiB/s")
        self.assertAlmostEqual(res["metrics"]["mem.stream_copy_32k"]["value"], 1250.0)
        self.assertEqual(res["metrics"]["io.passthrough_pl031_read"]["unit"], "ops/s")
        self.assertAlmostEqual(res["metrics"]["io.passthrough_pl031_read"]["value"], 2_000_000.0)

    def test_kconfig_parity(self):
        bare = "CONFIG_ARM_MMU=y\nCONFIG_FPU=n\n# CONFIG_SMP is not set\n"
        guest_ok = "CONFIG_ARM_MMU=y\n# CONFIG_FPU is not set\nCONFIG_SMP=n\n"
        guest_bad = "CONFIG_ARM_MMU=y\nCONFIG_FPU=y\n"
        self.assertEqual(bench.check_kconfig_parity(bare, guest_ok, ("ARM_MMU", "FPU", "SMP")), [])
        self.assertEqual(len(bench.check_kconfig_parity(bare, guest_bad, ("ARM_MMU", "FPU"))), 1)

    def test_xen_strip_prefix(self):
        raw = "(XEN) Freed 292kB init memory.\n(d1) B,1,62500000,0,1,1000,0,1\n(XEN) d1v0 vpl011: init\n(d1) COREMARK BENCHMARK COMPLETE\n"
        clean = xen.strip_xen_prefix(raw)
        self.assertIn("B,1,62500000,0,1,1000,0,1", clean)
        self.assertNotIn("vpl011:", clean)

    def test_rock5b_mainline_uimage(self):
        # Construct minimal valid ARM64 Image header (64 bytes + 16 bytes code)
        raw = bytearray(80)
        struct.pack_into("<Q", raw, 0x18, 0x2)  # flags=0x2
        struct.pack_into("<I", raw, 0x38, r5b.ARM64_IMAGE_MAGIC)
        img = r5b.make_mainline_uimage(bytes(raw), load_addr=0x10000000, name="test-img")
        self.assertEqual(len(img), 64 + 80)
        magic, hcrc, _ts, size, load, ep, dcrc = struct.unpack(">7I", img[:28])
        self.assertEqual(magic, r5b.UIMAGE_MAGIC)
        self.assertEqual(size, 80)
        self.assertEqual(load, 0x10000000)
        self.assertEqual(ep, 0x10000000)
        payload = img[64:]
        self.assertEqual(struct.unpack_from("<Q", payload, 0x18)[0], 0xA)
        self.assertEqual(dcrc, zlib.crc32(payload) & 0xFFFFFFFF)
        # Verify header CRC
        hdr_zero = img[:4] + b"\x00\x00\x00\x00" + img[8:64]
        self.assertEqual(hcrc, zlib.crc32(hdr_zero) & 0xFFFFFFFF)

    def test_parse_latency_records_lifecycle_and_irq(self):
        sample = """
B,1,24000000,0,2,10,0,2
L,lifecycle.cold_boot_to_main,10,12000,24000,24500.00,36000,48000
LIFECYCLE_BOOT BENCHMARK COMPLETE
"""
        res = bench.parse_latency_records(sample, "L", "LIFECYCLE_BOOT BENCHMARK COMPLETE")
        self.assertAlmostEqual(res["metrics"]["lifecycle.cold_boot_to_main"]["p50_ns"], 1_000_000.0)

    def test_parse_readelf_sections(self):
        sample = """
Section Headers:
  [Nr] Name              Type            Address          Off    Size   ES Flg Lk Inf Al
  [ 1] text              PROGBITS        0000000010000000 001000 010000 00  AX  0   0 2048
  [ 2] rodata            PROGBITS        0000000010010000 011000 008000 00   A  0   0 8
  [ 3] bss               NOBITS          0000000010018000 019000 020000 00  WA  0   0 4096
  [ 4] .debug_info       PROGBITS        0000000000000000 019000 050000 00      0   0 1
"""
        sec = fp_mod.parse_readelf_sections(sample)
        self.assertEqual(sec["text"], 0x10000)
        self.assertEqual(sec["rodata"], 0x8000)
        self.assertEqual(sec["rom_total"], 0x18000)
        self.assertEqual(sec["ram_total"], 0x20000)


if __name__ == "__main__":
    unittest.main()
