# SPDX-License-Identifier: Apache-2.0
# Copyright 2026 VoodooMods
"""The MicroGoose benchmark suite in MicroPython.

These are the workloads of bench/goose/bench.goose, bench/c/bench.c,
bench/rust and bench/tinygo, written the way MicroPython is written, with
the same parameters and output protocol (docs/benchmarks/methodology.md).

Workers are asyncio tasks. Queues are the small bounded Queue below,
because MicroPython's asyncio has none. The timer is the port's own timer
API: machine.Timer on the ESP32s and pyb.Timer on the H7. Its callback
stamps each tick and sets a ThreadSafeFlag.

run.py freezes this file into the firmware as main.py, so it runs at boot.
For the micropython-native build, run.py turns each "# @native" line into
@micropython.native.
"""
import sys

if sys.platform == "pyboard":
    import rtt          # the H7's console: SEGGER RTT, written from Python

    rtt.attach()
    import micropython

    micropython.alloc_emergency_exception_buf(100)   # the timer callback is a hard interrupt

import array
import gc
import machine
import micropython
import asyncio
from micropython import const
from time import ticks_us, ticks_diff

WARMUP = const(2)
REPS = const(15)

CRC_BYTES = const(16384)
SORT_N = const(2048)
MAT_N = const(32)
QUEUE_MSGS = const(2000)
PING_ROUNDS = const(200)
SPAWN_N = const(50)
TIMER_TICKS = const(1000)
CLOCK_READS = const(1000)

MANDEL_W, MANDEL_H, MANDEL_IT = 48, 32, 128
SCALE_W, SCALE_H, SCALE_IT = 64, 48, 256

H7 = sys.platform == "pyboard"


# ---- output: one protocol line at a time ----

def emit(name, unit, v):
    """Prints `@v name unit v...`, 20 values a line."""
    for i in range(0, len(v), 20):
        print("@v", name, unit, " ".join(str(x) for x in v[i:i + 20]))


def check(name, v):
    print("@check", name, v)


def meta(key, v):
    print("@meta", key, v)


def heap(after):
    """The free heap after a collection, so what's left is what the
    benchmark still holds or leaked, not garbage waiting for the collector."""
    gc.collect()
    print("@heap", after, gc.mem_free())


# ---- compute workloads ----

def lcg(s):
    return (s * 1103515245 + 12345) & 0xFFFFFFFF


def crc_fill(buf):
    s = 1
    for i in range(len(buf)):
        s = lcg(s)
        buf[i] = (s >> 16) & 0xFF


@micropython.native
def crc32(buf):
    c = 0xFFFFFFFF
    for b in buf:
        c ^= b
        for _ in range(8):
            if c & 1:
                c = (c >> 1) ^ 0xEDB88320
            else:
                c >>= 1
    return c ^ 0xFFFFFFFF


def sort_fill(a):
    s = 2
    for i in range(len(a)):
        s = lcg(s)
        a[i] = s >> 1


@micropython.native
def sift_down(a, root, end):
    while True:
        child = 2 * root + 1
        if child > end:
            return
        sw = root
        if a[sw] < a[child]:
            sw = child
        if child + 1 <= end and a[sw] < a[child + 1]:
            sw = child + 1
        if sw == root:
            return
        a[root], a[sw] = a[sw], a[root]
        root = sw


@micropython.native
def heapsort(a):
    n = len(a)
    for start in range((n - 2) // 2, -1, -1):
        sift_down(a, start, n - 1)
    end = n - 1
    while end > 0:
        a[end], a[0] = a[0], a[end]
        end -= 1
        sift_down(a, 0, end)


def sort_check(a):
    h = 0
    for i in range(len(a)):
        if i > 0 and a[i - 1] > a[i]:
            return 0
        h = (h * 31 + a[i]) & 0xFFFFFFFF
    return h


# MicroPython has one float type: single precision on the ESP32 ports and
# double on the H7 build (@meta float_bits). mandel_f64 and mandel_f32 both
# run this, in whichever that is.
@micropython.native
def mandel_row(py, w, h, maxit):
    total = 0
    cy = -1.0 + 2.0 * py / h
    for px in range(w):
        cx = -2.0 + 3.0 * px / w
        x = y = 0.0
        i = 0
        while i < maxit and x * x + y * y <= 4.0:
            x, y = x * x - y * y + cx, 2.0 * x * y + cy
            i += 1
        total += i
    return total


@micropython.native
def mandel(w, h, maxit):
    total = 0
    for py in range(h):
        total += mandel_row(py, w, h, maxit)
    return total


def mat_fill(ma, mb):
    for i in range(MAT_N):
        for j in range(MAT_N):
            ma[i * MAT_N + j] = ((i * j) % 7 - 3) * 0.25
            mb[i * MAT_N + j] = ((i + j) % 5 - 2) * 0.5


@micropython.native
def matmul(ma, mb, mc):
    for i in range(MAT_N):
        for j in range(MAT_N):
            s = 0.0
            for k in range(MAT_N):
                s += ma[i * MAT_N + k] * mb[k * MAT_N + j]
            mc[i * MAT_N + j] = s


def mat_check(mc):
    s = 0.0
    for x in mc:
        s += x
    return int(s * 4)


def timed(name, work, prep=None, result=None):
    """Runs work WARMUP + REPS times, timing only work: prep runs before
    each run and result after it, as in bench.c's TIMED. Reports the
    samples and the last result."""
    t = [0] * REPS
    c = 0
    for r in range(WARMUP + REPS):
        if prep:
            prep()
        t0 = ticks_us()
        c = work()
        dt = ticks_diff(ticks_us(), t0)
        if r >= WARMUP:
            t[r - WARMUP] = dt
        if result:
            c = result()
    emit(name, "us", t)
    check(name, c)


def compute():
    t = [0] * REPS
    for r in range(WARMUP + REPS):
        t0 = ticks_us()
        last = t0
        for _ in range(CLOCK_READS):
            last = ticks_us()
        if r >= WARMUP:
            t[r - WARMUP] = ticks_diff(last, t0)
    emit("clock_1000", "us", t)
    check("clock_1000", CLOCK_READS)

    buf = bytearray(CRC_BYTES)
    crc_fill(buf)
    timed("crc32", lambda: crc32(buf))
    del buf

    a = array.array("i", bytes(4 * SORT_N))
    timed("heapsort", lambda: heapsort(a), prep=lambda: sort_fill(a), result=lambda: sort_check(a))
    del a

    timed("mandel_f64", lambda: mandel(MANDEL_W, MANDEL_H, MANDEL_IT))
    timed("mandel_f32", lambda: mandel(MANDEL_W, MANDEL_H, MANDEL_IT))

    ma = array.array("f", bytes(4 * MAT_N * MAT_N))
    mb = array.array("f", bytes(4 * MAT_N * MAT_N))
    mc = array.array("f", bytes(4 * MAT_N * MAT_N))
    mat_fill(ma, mb)
    timed("matmul_f32", lambda: matmul(ma, mb, mc), result=lambda: mat_check(mc))
    del ma, mb, mc


# ---- tasks and queues ----

class Queue:
    """A bounded FIFO between tasks: put waits while it's full, get while
    it's empty. Neither waits otherwise, as a buffered Go channel doesn't
    block a sender with room."""

    def __init__(self, size):
        self.buf = [None] * size
        self.size = size
        self.head = 0
        self.count = 0
        self.added = asyncio.Event()
        self.taken = asyncio.Event()

    async def put(self, v):
        while self.count == self.size:
            self.taken.clear()
            await self.taken.wait()
        self.buf[(self.head + self.count) % self.size] = v
        self.count += 1
        self.added.set()

    async def get(self):
        while not self.count:
            self.added.clear()
            await self.added.wait()
        v = self.buf[self.head]
        self.buf[self.head] = None
        self.head = (self.head + 1) % self.size
        self.count -= 1
        self.taken.set()
        return v


samples = [0] * (TIMER_TICKS + 16)


async def producer(ready, start, msgs):
    await ready.put(1)
    k = await start.get()
    for i in range(k):
        await msgs.put((i, i * 3))


async def queue_tput():
    t = [0] * REPS
    ready, start, msgs = Queue(4), Queue(1), Queue(QUEUE_MSGS)
    total = 0
    for r in range(WARMUP + REPS):
        task = asyncio.create_task(producer(ready, start, msgs))
        await ready.get()
        t0 = ticks_us()
        await start.put(QUEUE_MSGS)
        total = 0
        for _ in range(QUEUE_MSGS):
            seq, v = await msgs.get()
            total += v
        dt = ticks_diff(ticks_us(), t0)
        await task
        if r >= WARMUP:
            t[r - WARMUP] = dt
    emit("queue_2000", "us", t)
    check("queue_2000", total)


async def ponger(ready, ping, pong):
    await ready.put(1)
    while True:
        p = await ping.get()
        if p < 0:
            return
        await pong.put(p)


async def pingpong():
    ready, ping, pong = Queue(4), Queue(4), Queue(4)
    task = asyncio.create_task(ponger(ready, ping, pong))
    await ready.get()
    k = 0
    for r in range(WARMUP * 10 + PING_ROUNDS * 5):
        t0 = ticks_us()
        await ping.put(r)
        p = await pong.get()
        dt = ticks_diff(ticks_us(), t0)
        if r >= WARMUP * 10 and p == r:
            samples[k] = dt
            k += 1
    await ping.put(-1)
    await task
    emit("pingpong", "us", samples[:k])
    check("pingpong", k)


async def noop():
    pass


async def spawn_wait():
    k = 0
    for r in range(WARMUP + SPAWN_N):
        t0 = ticks_us()
        await asyncio.create_task(noop())
        dt = ticks_diff(ticks_us(), t0)
        if r >= WARMUP:
            samples[k] = dt
            k += 1
    emit("spawn_wait", "us", samples[:k])
    check("spawn_wait", k)


async def mandel_part(j, k, part):
    total = 0
    for py in range(j, SCALE_H, k):
        total += mandel_row(py, SCALE_W, SCALE_H, SCALE_IT)
    await part.put(total)


async def scaling():
    part = Queue(4)
    for k, name in ((1, "scale_1w"), (2, "scale_2w"), (4, "scale_4w")):
        t = [0] * REPS
        total = 0
        for r in range(WARMUP + REPS):
            t0 = ticks_us()
            tasks = [asyncio.create_task(mandel_part(j, k, part)) for j in range(k)]
            total = 0
            for _ in range(k):
                total += await part.get()
            for task in tasks:
                await task
            dt = ticks_diff(ticks_us(), t0)
            if r >= WARMUP:
                t[r - WARMUP] = dt
        emit(name, "us", t)
        check(name, total)
    timed("scale_main", lambda: mandel(SCALE_W, SCALE_H, SCALE_IT))


# ---- the periodic timer ----

# The callback keeps the last 16 ticks' times, as the other builds' ticks
# channel holds 16: written is how many it has stamped, taken how many the
# program has used.
stamps = array.array("i", bytes(4 * 16))
written = 0
taken = 0
tick_flag = asyncio.ThreadSafeFlag()


def on_tick(_):
    """A hard interrupt on the H7. On the ESP32s MicroPython only has soft
    timer callbacks, which run when the interpreter gets to them, so the
    stamp is when the callback ran, not when the interrupt came."""
    global written
    stamps[written & 15] = ticks_us()
    written += 1
    tick_flag.set()


def timer_start():
    if H7:
        import pyb
        return pyb.Timer(5, freq=1000, callback=on_tick)
    # Timer(2) is timer group 1's timer 0, the one the other builds use
    return machine.Timer(2, mode=machine.Timer.PERIODIC, freq=1000, callback=on_tick)


async def timer_run(names):
    global taken, written
    missed = ng = nw = 0
    last = -1
    gaps, wake = [0] * TIMER_TICKS, [0] * TIMER_TICKS
    taken = written = 0
    tim = timer_start()
    for i in range(TIMER_TICKS + 10):
        got = True
        while taken == written:
            try:
                await asyncio.wait_for_ms(tick_flag.wait(), 100)
            except asyncio.TimeoutError:
                got = False
                break
        if not got:
            missed += 1
            continue
        if written - taken > 16:        # overwritten: those ticks show as a long gap
            taken = written - 16
        at = stamps[taken & 15]
        taken += 1
        now = ticks_us()
        if i >= 10:
            wake[nw] = ticks_diff(now, at)
            nw += 1
            if last >= 0:
                gaps[ng] = ticks_diff(at, last)
                ng += 1
        last = at
    tim.deinit()
    emit(names[1], "us", gaps[:ng])
    emit(names[2], "us", wake[:nw])
    check(names[0], missed)


async def spinner(stop):
    """Keeps the program busy. Every 4096 iterations it checks whether to
    stop and yields, as the C worker checks its queue: an asyncio task
    runs until it awaits."""
    k = 0
    while True:
        k += 1
        if k % 4096 == 0:
            if stop.is_set():
                return k
            await asyncio.sleep_ms(0)


async def timers():
    await timer_run(("timer_idle", "timer_idle_gap", "timer_idle_wake"))
    heap("timer_idle")
    stop = asyncio.Event()
    task = asyncio.create_task(spinner(stop))
    await timer_run(("timer_busy", "timer_busy_gap", "timer_busy_wake"))
    stop.set()
    await task
    heap("timer_busy")


async def main():
    meta("impl", "micropython")
    meta("version", sys.version.split(";")[-1].strip())
    meta("emitter", "native" if NATIVE else "bytecode")
    meta("float_bits", 64 if 1.0 + 2.0 ** -40 != 1.0 else 32)
    f = machine.freq()
    meta("cpu_mhz", (f[0] if isinstance(f, tuple) else f) // 1000000)
    gc.collect()
    meta("heap_bytes", gc.mem_free() + gc.mem_alloc())
    heap("start")
    compute()
    await queue_tput()
    heap("queue_2000")
    await pingpong()
    heap("pingpong")
    await spawn_wait()
    heap("spawn_wait")
    await scaling()
    await timers()
    print("@done")


NATIVE = True      # run.py sets this for the native build
asyncio.run(main())
while True:
    machine.idle()
