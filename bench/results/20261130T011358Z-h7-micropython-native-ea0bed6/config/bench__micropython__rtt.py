# SPDX-License-Identifier: Apache-2.0
# Copyright 2026 VoodooMods
"""The H7's console: a SEGGER RTT control block, written from Python.

MicroPython's stm32 port has no RTT, and the ST-Link is the only link the
other H7 builds use. This puts a control block with one up buffer at the
start of DTCM, where the C and Rust builds put theirs, and attaches it to
the REPL with os.dupterm, so print() and tracebacks go to it. DTCM isn't
cached, so the debugger reads what the core wrote. The DevEBox board
definition has no internal-flash filesystem, which is what MicroPython's
H743 builds otherwise use DTCM for.
"""
import io
import os
import time

import machine
import uctypes
from micropython import const

CB = const(0x20000000)           # the control block: 16-byte ID, counts, 2 buffer descriptors
NAME = const(0x20000080)
DOWN = const(0x20000090)         # a 16-byte down buffer nothing reads
BUF = const(0x20000400)
SIZE = const(0x8000)
WR = const(CB + 24 + 12)         # the up buffer's write offset
RD = const(CB + 24 + 16)         # and its read offset, which the debugger advances


class RTT(io.IOBase):          # IOBase gives it the stream protocol dupterm needs
    def __init__(self):
        m = machine.mem32
        uctypes.bytearray_at(CB, 72)[:] = bytes(72)     # the old ID first: a reset keeps DTCM
        uctypes.bytearray_at(NAME, 16)[:] = b"Terminal" + bytes(8)
        m[CB + 16] = 1                                   # up buffers
        m[CB + 20] = 1                                   # down buffers
        m[CB + 24] = NAME
        m[CB + 28] = BUF
        m[CB + 32] = SIZE
        m[CB + 48] = NAME
        m[CB + 52] = DOWN
        m[CB + 56] = 16
        uctypes.bytearray_at(CB, 16)[:] = b"SEGGER RTT" + bytes(6)
        self.buf = uctypes.bytearray_at(BUF, SIZE)
        self.wr = 0
        self.stalled = False

    def write(self, data):
        """Copies data into the ring, waiting for room while the debugger
        reads. With no debugger reading for 2 s, it drops what doesn't fit."""
        data = memoryview(data)
        n, i = len(data), 0
        waited = None
        while i < n:
            free = (machine.mem32[RD] - self.wr - 1) % SIZE
            if not free:
                if self.stalled:
                    break
                if waited is None:
                    waited = time.ticks_ms()
                elif time.ticks_diff(time.ticks_ms(), waited) > 2000:
                    self.stalled = True
                    break
                continue
            waited = None
            self.stalled = False
            k = min(n - i, free, SIZE - self.wr)
            self.buf[self.wr:self.wr + k] = data[i:i + k]
            self.wr = (self.wr + k) % SIZE
            machine.mem32[WR] = self.wr
            i += k
        return n

    def readinto(self, buf):
        return None


def attach():
    os.dupterm(RTT())
