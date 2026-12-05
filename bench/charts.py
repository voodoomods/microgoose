#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
# Copyright 2026 VoodooMods
"""Charts from bench/results: docs/benchmarks/charts/*.svg.

    python bench/charts.py                  # every run outside results/dev
    python bench/charts.py --check          # fail if a chart is stale

Each value is a median the results page shows, from the same runs
(report.latest_runs), divided by C's median on the same board. On the H7 the
divisor is C built for its FPU (`c-fpu`), as MicroGoose now is. Every axis is
logarithmic, so 2x faster and 2x slower sit the same distance from C.

The SVGs carry their own light and dark colours: they follow the reader's
system setting where they stand alone (the README), and the site's own
light/dark switch where the docs inline them.
"""
import argparse
import math
import sys
from html import escape
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))
import report  # noqa: E402

OUT = report.ROOT / "docs/benchmarks/charts"

BOARDS = [("s3", "ESP32-S3", "c"), ("esp32", "ESP32 WROOM-32", "c"), ("wrover", "ESP32 WROVER-E", "c"),
          ("h7", "STM32H743", "c-fpu"), ("pico2w", "Raspberry Pi Pico 2 W", "c")]
# Each board's marker: shape, colour, hollow. A shape for each board, so that
# identity isn't colour alone. The WROVER-E has the WROOM-32's chip and image,
# so it has its colour, hollow: a fifth hue would sit too near one of the
# four beside it for readers with colour-blindness.
STYLES = {"s3": ("circle", "s1", False), "esp32": ("square", "s2", False),
          "wrover": ("square", "s2", True), "h7": ("diamond", "s3", False),
          "pico2w": ("triangle", "s4", False)}
NAMES = {
    "mandel_f64": "Mandelbrot, f64", "mandel_f32": "Mandelbrot, f32",
    "scale_2w": "Mandelbrot, 2 workers", "crc32": "CRC-32",
    "matmul_f32": "Matrix multiply, f32", "heapsort": "Heapsort",
    "queue_2000": "Queue, 2,000 messages", "pingpong": "Queue round trip",
    "spawn_wait": "Spawn and join a worker", "clock_1000": "Read the clock 1,000 times",
}

LIGHT = dict(ink="#18181b", ink2="#52525b", grid="#e4e4e7", ref="#71717a", surface="#ffffff",
             s1="#2a78d6", s2="#eb6834", s3="#1baf7a", s4="#eda100", before="#a1a1aa")
DARK = dict(ink="#f4f4f5", ink2="#a1a1aa", grid="#3f3f46", ref="#a1a1aa", surface="#1e2129",
            s1="#3987e5", s2="#d95926", s3="#199e70", s4="#c98500", before="#71717a")


PAD = 14      # room round a chart, inside its own background (.mg-chart in extra.css knows it)


def _vars(c: dict) -> str:
    return ";".join(f"--{k}:{v}" for k, v in c.items())


STYLE = (
    f".mgc{{{_vars(LIGHT)};font-family:system-ui,-apple-system,'Segoe UI',Roboto,sans-serif}}"
    f"@media (prefers-color-scheme:dark){{.mgc{{{_vars(DARK)}}}}}"
    f"[data-md-color-scheme=default] .mgc{{{_vars(LIGHT)}}}"
    f"[data-md-color-scheme=slate] .mgc{{{_vars(DARK)}}}"
    ".mgc text{fill:var(--ink);font-size:13px}"
    ".mgc .t{font-size:16px;font-weight:600}"
    ".mgc .sub,.mgc .tick{fill:var(--ink2);font-size:12px}"
    ".mgc .grid{stroke:var(--grid);stroke-width:1}"
    ".mgc .ref{stroke:var(--ref);stroke-width:1.5;stroke-dasharray:4 3}"
    ".mgc .m{stroke:var(--surface);stroke-width:2}"
    # As an image (the README on GitHub and PyPI, or the file opened by itself)
    # a chart can't know the page's colour: with a dark system and a white
    # page, light text vanished. So it draws its own background there. In the
    # docs' pages, where it follows the site's theme, it has none, and
    # .mg-chart in docs/assets/extra.css takes the padding back.
    ".mgc .bg{fill:var(--surface)}"
    "[data-md-color-scheme] .mgc .bg{fill:none}"
)


def medians() -> dict:
    """{target: {column: {benchmark: median}}} for the columns the results page shows."""
    out = {}
    rs = report.runs()
    for t, _, _ in BOARDS:
        latest, _, _ = report.latest_runs([r for r in rs if report.board(r) == t])
        out[t] = {k: {n: s["all"]["median"] for n, s in r["summary"].items()
                      if not n.startswith("_") and s.get("all") and s["all"].get("median")}
                  for k, r in latest.items()}
    return out


class Log:
    def __init__(self, lo, hi, x0, x1):
        self.lo, self.hi, self.x0, self.x1 = math.log(lo), math.log(hi), x0, x1

    def __call__(self, v):
        return self.x0 + (math.log(v) - self.lo) / (self.hi - self.lo) * (self.x1 - self.x0)


def fmt(r: float) -> str:
    return f"{r:.2f}×" if r < 10 else f"{r:.1f}×" if r < 100 else f"{r:,.0f}×"


def marker(shape: str, x: float, y: float, fill: str, tip: str, r: float = 5.5,
           hollow: bool = False) -> str:
    t = f"<title>{escape(tip)}</title>"
    if shape == "square" and hollow:      # the surface inside, so the whole square takes the hover
        return (f'<rect x="{x - r + 1.5:.1f}" y="{y - r + 1.5:.1f}" width="{2 * r - 3:.1f}" '
                f'height="{2 * r - 3:.1f}" rx="1.5" fill="var(--surface)" stroke="var(--{fill})" '
                f'stroke-width="2.5">{t}</rect>')
    if shape == "square":
        return (f'<rect class="m" x="{x - r + 0.5:.1f}" y="{y - r + 0.5:.1f}" width="{2 * r - 1:.1f}" '
                f'height="{2 * r - 1:.1f}" rx="1.5" fill="var(--{fill})">{t}</rect>')
    if shape == "diamond":
        d = r + 1
        return (f'<path class="m" d="M{x:.1f} {y - d:.1f}L{x + d:.1f} {y:.1f}L{x:.1f} {y + d:.1f}'
                f'L{x - d:.1f} {y:.1f}Z" fill="var(--{fill})">{t}</path>')
    if shape == "triangle":
        d = r + 1.5
        return (f'<path class="m" d="M{x:.1f} {y - d:.1f}L{x + d * 0.87:.1f} {y + d / 2:.1f}'
                f'L{x - d * 0.87:.1f} {y + d / 2:.1f}Z" fill="var(--{fill})">{t}</path>')
    return f'<circle class="m" cx="{x:.1f}" cy="{y:.1f}" r="{r}" fill="var(--{fill})">{t}</circle>'


def axis(sc: Log, ticks, top: float, bottom: float, labels=None, ref_label="C") -> list[str]:
    out = []
    for v in ticks:
        x = sc(v)
        cls = "ref" if v == 1 else "grid"
        out.append(f'<line class="{cls}" x1="{x:.1f}" y1="{top:.1f}" x2="{x:.1f}" y2="{bottom:.1f}"/>')
        lab = (labels or {}).get(v, f"{v:g}×")
        if v == 1 and ref_label:
            lab = ref_label
        out.append(f'<text class="tick" x="{x:.1f}" y="{bottom + 16:.1f}" text-anchor="middle">{lab}</text>')
    return out


def svg(w: int, h: int, label: str, body: list[str]) -> str:
    fw, fh = w + 2 * PAD, h + 2 * PAD
    return (f'<svg class="mgc" xmlns="http://www.w3.org/2000/svg" viewBox="{-PAD} {-PAD} {fw} {fh}" '
            f'width="{fw}" height="{fh}" role="img" aria-label="{escape(label)}" '
            f'style="max-width:100%;height:auto"><style>{STYLE}</style>'
            f'<rect class="bg" x="{-PAD}" y="{-PAD}" width="{fw}" height="{fh}" rx="8"/>'
            + "".join(body) + "</svg>\n")


def vs_c(m: dict) -> str:
    """MicroGoose's median ÷ C's, one row per benchmark, one marker per board."""
    rows = list(NAMES)
    W, L, R, top, rh = 880, 210, 850, 92, 42
    bottom = top + rh * len(rows)
    sc = Log(0.4, 3.4, L, R)
    b = ['<text class="t" x="0" y="20">MicroGoose\'s time ÷ C\'s on the same board</text>',
         '<text class="sub" x="0" y="40">Medians, log scale. Left of the dashed line, MicroGoose is faster '
         'than C. The STM32H743 is compared with C built for its FPU.</text>']
    lx = 0
    for t, name, _ in BOARDS:
        shape, col, hollow = STYLES[t]
        b.append(marker(shape, lx + 6, 64, col, name, hollow=hollow))
        b.append(f'<text x="{lx + 18}" y="68.5">{name}</text>')
        lx += 30 + 8 * len(name)
    b += axis(sc, [0.5, 1, 1.5, 2, 3], top - 6, bottom,
              {0.5: "2× faster", 2: "2× slower", 3: "3× slower"}, "same as C")
    missing = False
    for i, n in enumerate(rows):
        y = top + rh * i + rh / 2
        b.append(f'<text x="0" y="{y + 4.5:.1f}">{escape(NAMES[n])}</text>')
        for j, (t, name, ref) in enumerate(BOARDS):
            shape, col, hollow = STYLES[t]
            g, c = m[t].get("goose", {}).get(n), m[t].get(ref, {}).get(n)
            if not g or not c:
                missing = True
                continue
            r = g / c
            tip = f"{name}, {NAMES[n]}: {fmt(r)} C's time ({g:,.0f} vs {c:,.0f} µs)"
            b.append(marker(shape, sc(r), y + (j - (len(BOARDS) - 1) / 2) * 7, col, tip,
                            hollow=hollow))
    note = "A missing marker: not measured on that board. " if missing else ""
    b.append(f'<text class="sub" x="0" y="{bottom + 40}">{note}Source: bench/results, drawn by '
             f'bench/charts.py.</text>')
    return svg(W, bottom + 52, "MicroGoose's time divided by C's for ten benchmarks on five boards", b)


def languages(m: dict) -> str:
    """ESP32-S3: each implementation's median ÷ C's, one panel per implementation."""
    rows = ["crc32", "heapsort", "mandel_f64", "mandel_f32", "matmul_f32", "queue_2000",
            "pingpong", "spawn_wait"]
    impls = [("goose", "MicroGoose", "s2"), ("rust", "Rust (Embassy)", "s1"),
             ("tinygo", "TinyGo", "s1"), ("micropython", "MicroPython", "s1")]
    W, L, top, rh, pw, gap = 880, 170, 84, 28, 160, 15
    bottom = top + rh * len(rows)
    b = ['<text class="t" x="0" y="20">ESP32-S3: time ÷ C\'s, by language</text>',
         '<text class="sub" x="0" y="40">Medians, log scale; the dashed line is C. Same algorithms, '
         'clocks and board. MicroPython 1.29 bytecode.</text>']
    for i, n in enumerate(rows):
        y = top + rh * i + rh / 2
        b.append(f'<text x="0" y="{y + 4.5:.1f}">{escape(NAMES[n])}</text>')
    c = m["s3"]["c"]
    for p, (k, name, col) in enumerate(impls):
        x0 = L + p * (pw + gap)
        sc = Log(0.03, 1000, x0, x0 + pw)
        b.append(f'<text x="{x0 + pw / 2:.1f}" y="{top - 14}" text-anchor="middle" '
                 f'font-weight="600">{name}</text>')
        b += axis(sc, [0.1, 1, 10, 100, 1000], top - 6, bottom,
                  {0.1: "0.1", 10: "10", 100: "100", 1000: "1k"}, "1")
        for i, n in enumerate(rows):
            v, cv = m["s3"].get(k, {}).get(n), c.get(n)
            if not v or not cv:
                continue
            r = v / cv
            y = top + rh * i + rh / 2
            b.append(marker("circle", sc(r), y, col, f"{name}, {NAMES[n]}: {fmt(r)} C's time"))
    b.append(f'<text class="sub" x="0" y="{bottom + 40}">Times C\'s time. Source: bench/results, '
             f'drawn by bench/charts.py.</text>')
    return svg(W, bottom + 52, "Time divided by C's on the ESP32-S3 for MicroGoose, Rust, TinyGo "
               "and MicroPython", b)


def progress(m: dict) -> str:
    """Each optimized benchmark's ratio to C at perf-baseline and now."""
    rows = [(n, t) for n in ["queue_2000", "pingpong", "spawn_wait", "matmul_f32"]
            for t in ["s3", "esp32", "h7"]] + [("mandel_f64", "h7"), ("clock_1000", "h7"),
                                               ("timer_idle_wake", "s3"), ("timer_idle_wake", "esp32")]
    short = {"s3": "S3", "esp32": "WROOM-32", "h7": "H743"}
    names = {**NAMES, "timer_idle_wake": "Timer wake, idle"}     # a row only this chart has
    refs = {t: ref for t, _, ref in BOARDS}
    W, L, R, top, rh = 880, 260, 740, 92, 24
    bottom = top + rh * len(rows)
    sc = Log(0.4, 25, L, R)
    b = ['<text class="t" x="0" y="20">Before and after optimization: time ÷ C\'s</text>',
         '<text class="sub" x="0" y="40">Grey: MicroGoose at the perf-baseline tag. Orange: now. '
         'Log scale; the dashed line is C (C with FPU on the H743).</text>',
         marker("circle", 6, 64, "before", "perf-baseline"), '<text x="18" y="68.5">perf-baseline</text>',
         marker("circle", 136, 64, "s2", "now"), '<text x="148" y="68.5">now</text>',
         f'<text class="sub" x="{W}" y="{top - 12}" text-anchor="end">before → now</text>']
    b += axis(sc, [0.5, 1, 2, 5, 10, 20], top - 6, bottom, {0.5: "0.5×"}, "same as C")
    prev = None
    for i, (n, t) in enumerate(rows):
        y = top + rh * i + rh / 2
        if n != prev:
            b.append(f'<text x="0" y="{y + 4.5:.1f}" font-weight="600">{escape(names[n])}</text>')
            prev = n
        b.append(f'<text class="sub" x="{L - 12}" y="{y + 4.5:.1f}" text-anchor="end">{short[t]}</text>')
        c = m[t].get(refs[t], {}).get(n)
        before = m[t].get(report.BASELINE, {}).get(n)
        now = m[t].get("goose", {}).get(n)
        if not (c and before and now):
            continue
        rb, rn = before / c, now / c
        b.append(f'<line x1="{sc(rb):.1f}" y1="{y:.1f}" x2="{sc(rn):.1f}" y2="{y:.1f}" '
                 f'stroke="var(--before)" stroke-width="2"/>')
        tip = f"{names[n]}, {short[t]}, perf-baseline: {fmt(rb)}"
        b.append(marker("circle", sc(rb), y, "before", tip, 4.5))
        b.append(marker("circle", sc(rn), y, "s2", f"{names[n]}, {short[t]}, now: {fmt(rn)}"))
        b.append(f'<text x="{W}" y="{y + 4.5:.1f}" text-anchor="end">{fmt(rb)} → {fmt(rn)}</text>')
    b.append(f'<text class="sub" x="0" y="{bottom + 40}">Source: bench/results, drawn by bench/charts.py. '
             f'What each change did is in Optimizations.</text>')
    return svg(W, bottom + 52, "Benchmark times divided by C's, at perf-baseline and now", b)


def render() -> dict:
    m = medians()
    return {"vs-c.svg": vs_c(m), "languages-s3.svg": languages(m), "progress.svg": progress(m)}


def main():
    ap = argparse.ArgumentParser(description=__doc__.split("\n")[0])
    ap.add_argument("--check", action="store_true")
    a = ap.parse_args()
    charts = render()
    if a.check:
        stale = [n for n, text in charts.items()
                 if not (OUT / n).exists() or (OUT / n).read_text(encoding="utf-8") != text]
        if stale:
            sys.exit(f"stale: {', '.join(stale)}: run python bench/charts.py")
        return
    OUT.mkdir(parents=True, exist_ok=True)
    for n, text in charts.items():
        (OUT / n).write_text(text, encoding="utf-8", newline="\n")
        print(f"wrote {(OUT / n).relative_to(report.ROOT)}")


if __name__ == "__main__":
    main()
