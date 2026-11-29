# SPDX-License-Identifier: Apache-2.0
# Copyright 2026 VoodooMods
"""The host end of the RTT console when the firmware runs in Renode.

This runs inside Renode (IronPython 2.7), not in MicroGoose's Python. On a
board, OpenOCD reads the port's RTT up buffer over the ST-Link. Here a
watchpoint on the buffer's write offset does the same job: whenever the
firmware publishes new bytes, they go to a file and the read offset moves up,
exactly as a debugger would move it. The firmware is the same image that runs
on the board, and the buffer never fills.

    include @mg_rtt.py
    mg_rtt @console.log 0x20000000      # file, address of the RTT control block
"""
# ruff: noqa: F821, UP031, UP032
# (`monitor` is Renode's global, and IronPython 2.7 has no f-strings.)
from Antmicro.Renode.Peripherals.Bus import Access, SysbusAccessWidth
from System.IO import File, FileAccess, FileMode, FileShare

# rtt_cb_t: char acID[16]; int MaxNumUp, MaxNumDown; then aUp[0], whose
# fields are sName, pBuffer, SizeOfBuffer, WrOff, RdOff, Flags (4 bytes each).
UP0 = 24
P_BUFFER, SIZE, WR_OFF, RD_OFF = 4, 8, 12, 16

_keep = []   # the stream and the hook, alive as long as Renode is


def mc_mg_rtt(path, control_block=0x20000000):
    bus = monitor.Machine.SystemBus
    up = control_block + UP0
    out = File.Open(path, FileMode.Create, FileAccess.Write, FileShare.ReadWrite)

    def published(cpu, address, width, value):
        size = bus.ReadDoubleWord(up + SIZE)
        base = bus.ReadDoubleWord(up + P_BUFFER)
        rd = bus.ReadDoubleWord(up + RD_OFF)
        wr = value & 0xFFFFFFFF
        if not size or wr == rd or wr >= size:
            return
        spans = [(rd, wr - rd)] if wr > rd else [(rd, size - rd), (0, wr)]
        for start, n in spans:
            if n:
                out.Write(bus.ReadBytes(base + start, n), 0, n)
        out.Flush()
        bus.WriteDoubleWord(up + RD_OFF, wr)

    bus.AddWatchpointHook(up + WR_OFF, SysbusAccessWidth.DoubleWord, Access.Write, published)
    _keep.append((out, published))
