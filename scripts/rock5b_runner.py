#!/usr/bin/env python3
# SPDX-FileCopyrightText: Copyright The Zephyr Project Contributors
# SPDX-License-Identifier: Apache-2.0

"""Pure-Python Radxa ROCK 5B (RK3588) U-Boot CDC ACM (/dev/ttyACM0) & RAMLOG runner.

Workflow (zero external Python dependencies):
  1. Patch Zephyr's ARM64 Image header flags bit 3 (0x2 -> 0xa) so mainline U-Boot
     boots in-place at load_addr without relocating to 0x200000, and wrap in a
     legacy U-Boot uImage header with CRC32.
  2. Clear RAMLOG DRAM header at 0x18000000 via U-Boot `mw.l`.
  3. Transfer uImage via YMODEM-1K (`loady 0x02000000`).
  4. Boot via `bootm 0x02000000 - ${fdtcontroladdr}`.
  5. Wait for Zephyr + RAMLOG watchdog to warm-reboot back into U-Boot CDC ACM,
     interrupt autoboot, and read back the RAMLOG buffer via `md.l` / `md.b`.
"""

from __future__ import annotations

import os
import re
import select
import struct
import termios
import time
import zlib
from dataclasses import dataclass
from pathlib import Path

UIMAGE_MAGIC = 0x27051956
ARM64_IMAGE_MAGIC = 0x644D5241  # "ARM\x64"
RAMLOG_PHYS = 0x18000000
RAMLOG_MAGIC = 0x5A524C47  # "ZRLG"
RAMLOG_STATUS_MAP = {
    0x52554E20: "RUN",
    0x50415353: "PASS",
    0x4641494C: "FAIL",
    0x544F5554: "TOUT",
}

SOH = 0x01
STX = 0x02
EOT = 0x04
ACK = 0x06
NAK = 0x15
CAN = 0x18
CRC_REQ = ord("C")


@dataclass
class Rock5BResult:
    magic: int
    status: str
    length: int
    overflow: int
    current_el: int
    mpidr: int
    log: str


def make_mainline_uimage(zephyr_bin: bytes, load_addr: int, name: str = "Zephyr ZVisor Bench") -> bytes:
    """Patch ARM64 Image header Bit 3 (flags |= 0x8) and wrap in a legacy U-Boot uImage."""
    data = bytearray(zephyr_bin)
    if len(data) < 64:
        raise ValueError(f"zephyr.bin too small ({len(data)} bytes)")
    magic = struct.unpack_from("<I", data, 0x38)[0]
    if magic != ARM64_IMAGE_MAGIC:
        raise ValueError(
            f"zephyr.bin missing ARM64 Image header magic (got 0x{magic:08x}); "
            "enable CONFIG_AARCH64_IMAGE_HEADER=y"
        )
    flags = struct.unpack_from("<Q", data, 0x18)[0]
    struct.pack_into("<Q", data, 0x18, flags | 0x8)

    payload = bytes(data)
    dcrc = zlib.crc32(payload) & 0xFFFFFFFF
    name_bytes = name.encode("ascii", "ignore")[:32].ljust(32, b"\x00")
    # ih_os=5 (Linux), ih_arch=22 (ARM64), ih_type=2 (Kernel), ih_comp=0 (None)
    hdr_no_crc = struct.pack(
        ">IIIIIIIBBBB32s",
        UIMAGE_MAGIC,
        0,
        0,
        len(payload),
        load_addr,
        load_addr,
        dcrc,
        5,
        22,
        2,
        0,
        name_bytes,
    )
    hcrc = zlib.crc32(hdr_no_crc) & 0xFFFFFFFF
    hdr = struct.pack(
        ">IIIIIIIBBBB32s",
        UIMAGE_MAGIC,
        hcrc,
        0,
        len(payload),
        load_addr,
        load_addr,
        dcrc,
        5,
        22,
        2,
        0,
        name_bytes,
    )
    return hdr + payload


def crc16_ccitt(data: bytes) -> int:
    crc = 0
    for b in data:
        crc ^= b << 8
        for _ in range(8):
            if crc & 0x8000:
                crc = ((crc << 1) ^ 0x1021) & 0xFFFF
            else:
                crc = (crc << 1) & 0xFFFF
    return crc


def _open_acm(port: str) -> int:
    fd = os.open(port, os.O_RDWR | os.O_NOCTTY | os.O_NONBLOCK)
    attrs = termios.tcgetattr(fd)
    attrs[0] = 0
    attrs[1] = 0
    attrs[2] = termios.CS8 | termios.CREAD | termios.CLOCAL
    attrs[3] = 0
    attrs[6][termios.VMIN] = 0
    attrs[6][termios.VTIME] = 0
    termios.tcsetattr(fd, termios.TCSANOW, attrs)
    return fd


def _read_some(fd: int, timeout: float = 0.2) -> bytes:
    r, _, _ = select.select([fd], [], [], timeout)
    if not r:
        return b""
    try:
        return os.read(fd, 8192)
    except (BlockingIOError, OSError):
        return b""


def _write_all(fd: int, data: bytes) -> None:
    view = memoryview(data)
    sent = 0
    while sent < len(view):
        _, w, _ = select.select([], [fd], [], 2.0)
        if not w:
            raise TimeoutError("Timed out writing to Rock 5B CDC ACM")
        n = os.write(fd, view[sent:])
        sent += n


def _wait_prompt(fd: int, timeout: float = 5.0) -> str:
    buf = bytearray()
    t0 = time.monotonic()
    while time.monotonic() - t0 < timeout:
        chunk = _read_some(fd, 0.15)
        if chunk:
            buf.extend(chunk)
            if b"=> " in buf[-64:]:
                return buf.decode("utf-8", "replace")
    raise TimeoutError(f"Timed out waiting for U-Boot prompt; got: {buf[-200:]!r}")


def _uboot_cmd(fd: int, cmd: str, timeout: float = 8.0) -> str:
    # Drain any stale input
    while _read_some(fd, 0.02):
        pass
    _write_all(fd, (cmd + "\r").encode("ascii"))
    return _wait_prompt(fd, timeout=timeout)


def _ymodem_send_block(fd: int, blk_num: int, payload: bytes, use_1k: bool) -> None:
    size = 1024 if use_1k else 128
    header_byte = STX if use_1k else SOH
    padded = payload.ljust(size, b"\x1a" if blk_num > 0 else b"\x00")
    crc = crc16_ccitt(padded)
    pkt = bytes([header_byte, blk_num & 0xFF, (~blk_num) & 0xFF]) + padded + struct.pack(">H", crc)

    for _attempt in range(10):
        _write_all(fd, pkt)
        t0 = time.monotonic()
        while time.monotonic() - t0 < 5.0:
            rx = _read_some(fd, 0.2)
            for b in rx:
                if b == ACK:
                    return
                if b == NAK:
                    break
                if b == CAN:
                    raise RuntimeError("YMODEM cancelled by U-Boot")
            else:
                continue
            break
    raise RuntimeError(f"YMODEM failed on block {blk_num}")


def _ymodem_send(fd: int, data: bytes, filename: str = "zephyr.img") -> None:
    # Wait for initial 'C'
    t0 = time.monotonic()
    got_c = False
    while time.monotonic() - t0 < 10.0:
        rx = _read_some(fd, 0.2)
        if CRC_REQ in rx:
            got_c = True
            break
    if not got_c:
        raise TimeoutError("U-Boot did not send YMODEM 'C' handshake")

    # Block 0: filename + size
    meta = f"{filename}\x00{len(data)} ".encode("ascii")
    _ymodem_send_block(fd, 0, meta, use_1k=False)

    # Wait for second 'C'
    t0 = time.monotonic()
    while time.monotonic() - t0 < 5.0:
        if CRC_REQ in _read_some(fd, 0.15):
            break

    # Data blocks
    blk = 1
    offset = 0
    total = len(data)
    while offset < total:
        rem = total - offset
        use_1k = rem > 128
        chunk = data[offset : offset + (1024 if use_1k else 128)]
        _ymodem_send_block(fd, blk, chunk, use_1k=use_1k)
        offset += len(chunk)
        blk = (blk + 1) & 0xFF

    # EOT handshake
    for _ in range(5):
        _write_all(fd, bytes([EOT]))
        rx = _read_some(fd, 1.0)
        if ACK in rx:
            break

    # Wait for 'C' and send empty termination block 0
    t0 = time.monotonic()
    while time.monotonic() - t0 < 3.0:
        if CRC_REQ in _read_some(fd, 0.15):
            break
    _ymodem_send_block(fd, 0, b"", use_1k=False)


def _wait_for_port_reappear(port: str, timeout: float = 120.0) -> int:
    """Wait for Rock 5B CDC ACM to disconnect (reboot) and reconnect, stopping at U-Boot prompt."""
    t0 = time.monotonic()
    saw_gone = False
    # Phase 1: wait for port to disappear (up to timeout) OR detect fresh U-Boot banner
    while time.monotonic() - t0 < timeout:
        if not os.path.exists(port):
            saw_gone = True
            break
        time.sleep(0.25)

    # Phase 2: wait for port to reappear
    while time.monotonic() - t0 < timeout:
        if os.path.exists(port):
            try:
                fd = _open_acm(port)
                # Interrupt U-Boot autoboot cleanly
                for _ in range(15):
                    try:
                        os.write(fd, b"\r")
                    except OSError:
                        break
                    time.sleep(0.15)
                    rx = _read_some(fd, 0.1)
                    if b"=> " in rx:
                        return fd
                # One more prompt check
                _write_all(fd, b"\r")
                _wait_prompt(fd, timeout=3.0)
                return fd
            except (OSError, TimeoutError):
                time.sleep(0.3)
        else:
            time.sleep(0.2)

    raise TimeoutError(
        f"Timed out waiting for {port} to reappear after reboot (saw_gone={saw_gone})"
    )


def _read_ramlog(fd: int, phys: int = RAMLOG_PHYS) -> Rock5BResult:
    hdr_out = _uboot_cmd(fd, f"md.l 0x{phys:x} 8", timeout=5.0)
    words: list[int] = []
    for line in hdr_out.splitlines():
        m = re.match(r"^\s*[0-9a-fA-F]+:\s+([0-9a-fA-F]{8}(?:\s+[0-9a-fA-F]{8})+)", line)
        if m:
            words.extend(int(x, 16) for x in m.group(1).split())
    if len(words) < 8:
        raise RuntimeError(f"Failed to parse RAMLOG header from U-Boot:\n{hdr_out}")
    magic, cap, length, overflow, status_word, _seq, current_el, mpidr = words[:8]
    status = RAMLOG_STATUS_MAP.get(status_word, f"0x{status_word:08x}")

    log_bytes = bytearray()
    if magic == RAMLOG_MAGIC and length > 0:
        read_len = min(length, cap, 65536)
        chunk_sz = 1024
        off = 0
        while off < read_len:
            n = min(chunk_sz, read_len - off)
            addr = phys + 32 + off
            out = _uboot_cmd(fd, f"md.b 0x{addr:x} 0x{n:x}", timeout=10.0)
            for line in out.splitlines():
                m = re.match(r"^\s*[0-9a-fA-F]+:\s+((?:[0-9a-fA-F]{2}\s+)+)", line)
                if m:
                    for hx in m.group(1).split():
                        if len(log_bytes) < read_len:
                            log_bytes.append(int(hx, 16))
            off += n

    return Rock5BResult(
        magic=magic,
        status=status,
        length=length,
        overflow=overflow,
        current_el=current_el,
        mpidr=mpidr,
        log=log_bytes.decode("utf-8", "replace"),
    )


def run_on_rock5b(
    zephyr_bin_path: Path,
    *,
    load_addr: int = 0x10000000,
    name: str = "ZVisor Bench",
    port: str = "/dev/ttyACM0",
    timeout_s: float = 120.0,
) -> Rock5BResult:
    """Upload zephyr.bin to Rock 5B over Type-C U-Boot CDC ACM, execute, and read RAMLOG."""
    uimage = make_mainline_uimage(zephyr_bin_path.read_bytes(), load_addr=load_addr, name=name)
    fd = _open_acm(port)
    try:
        _write_all(fd, b"\r")
        _wait_prompt(fd, timeout=5.0)
        # Clear RAMLOG header before run
        _uboot_cmd(fd, f"mw.l 0x{RAMLOG_PHYS:x} 0 16")
        # Start YMODEM receive at kernel_addr_r (0x02000000)
        _write_all(fd, b"loady 0x02000000\r")
        _ymodem_send(fd, uimage, filename="zephyr.img")
        _wait_prompt(fd, timeout=10.0)
        # Boot in-place (ARM64 Image header Bit 3 = 1)
        _write_all(fd, b"bootm 0x02000000 - ${fdtcontroladdr}\r")
        time.sleep(0.5)
    finally:
        try:
            os.close(fd)
        except OSError:
            pass

    fd2 = _wait_for_port_reappear(port, timeout=timeout_s)
    try:
        return _read_ramlog(fd2)
    finally:
        try:
            os.close(fd2)
        except OSError:
            pass
