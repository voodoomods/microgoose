#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
# Copyright 2026 VoodooMods
"""Tables from bench/results: docs/benchmarks/results.md.

    python bench/report.py                  # every run outside results/dev
    python bench/report.py --check          # fail if results.md is stale

Each table cell is the median of every sample from every boot of one run,
with the run's p99 and maximum where tails matter. The ratio column divides
by the C reference's median on the same board, so above 1 is slower than C
for times. MicroGoose's runs at the baseline revision are a column of their
own, and a later Goose run's ratio to them has one too. Nothing is dropped:
a run that didn't complete shows what it got and says so, and a run whose
results differ between boots or from C's is marked.
"""
import argparse
import json
import re
import sys
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
RESULTS = ROOT / "bench/results"
OUT = ROOT / "docs/benchmarks/results.md"
# Run folders are linked on GitHub: the docs site holds only docs/.
TREE = "https://github.com/voodoomods/microgoose/tree/main/bench/results"

BOARDS = {"s3": "ESP32-S3 (N16R8, 240 MHz, 2 cores)",
          "esp32": "ESP32 WROOM-32 (240 MHz, 2 cores, no PSRAM)",
          "wrover": "ESP32 WROVER-E (240 MHz, 2 cores, 8 MB PSRAM)",
          "h7": "STM32H743 DevEBox (400 MHz, 1 core)",
          "pico2w": "Raspberry Pi Pico 2 W (RP2350, 150 MHz, 1 of its 2 cores)"}
# The WROVER-E runs the WROOM's image (`--target esp32`). Its runs are told
# apart by their label: `--label wrover`, or `wrover-<variant>`.
WROVER = "wrover"
# Where a run's tail is the point, the table shows p99 and max too.
TAILS = {"pingpong", "spawn_wait", "timer_idle_gap", "timer_idle_wake", "timer_busy_gap",
         "timer_busy_wake", "pin_idle_gap", "pin_idle_wake", "pin_busy_gap", "pin_busy_wake",
         "fault_contained"}
# The revision that measured `perf-baseline`: the tag plus the benchmark code,
# with no runtime changes. Its Goose runs are the "before" of every change.
BASELINE_REV = "d9d2275"
BASELINE = "goose @ perf-baseline"
# Ratios besides "÷ c", where both columns exist: each change against the
# baseline, and Goose against C built for the H7's FPU.
EXTRA_RATIOS = [("goose", BASELINE), ("goose", "c-fpu")]
ORDER = ["clock_1000", "crc32", "heapsort", "mandel_f64", "mandel_f32", "matmul_f32",
         "queue_2000", "pingpong", "spawn_wait", "scale_main", "scale_1w", "scale_2w", "scale_4w",
         "timer_idle_gap", "timer_idle_wake", "timer_busy_gap", "timer_busy_wake",
         "pin_idle_gap", "pin_idle_wake", "pin_busy_gap", "pin_busy_wake", "fault_contained"]


def runs() -> list[dict]:
    out = []
    for d in sorted(RESULTS.glob("*/env.json")):
        if d.parent.parent != RESULTS:
            continue
        env = json.loads(d.read_text(encoding="utf-8"))
        summ = d.parent / "summary.json"
        if not summ.exists():
            continue
        samples = json.loads((d.parent / "samples.json").read_text(encoding="utf-8"))
        out.append({"dir": d.parent.name, "env": env,
                    "summary": json.loads(summ.read_text(encoding="utf-8")),
                    # "damage" (lost console bytes) is in runs made since run.py looks for it
                    "complete": all(b["done"] and not b.get("damage") for b in samples),
                    "boots": len(samples),
                    "checks": [b["check"] for b in samples]})
    return out


def label(r) -> str:
    """What `--label` added to the run's folder name, or ""."""
    e = r["env"]
    prefix = f"{e['utc']}-{e['target']}-{e['impl']}-{e['source']['rev'][:7]}"
    return r["dir"][len(prefix) + 1:] if r["dir"].startswith(prefix) else ""


def board(r) -> str:
    """The board a run was made on: its target, or the WROVER-E for an
    `esp32` run labelled `wrover` or `wrover-<variant>`."""
    lab = label(r)
    if r["env"]["target"] == "esp32" and (lab == WROVER or lab.startswith(WROVER + "-")):
        return WROVER
    return r["env"]["target"]


def key(r) -> str:
    """One column per implementation and variant (label) on a board. A run
    of one group (--only) belongs to its implementation's column. Goose runs
    at the baseline revision have a column of their own."""
    e = r["env"]
    impl = BASELINE if e["impl"] == "goose" and e["source"]["rev"].startswith(BASELINE_REV) else e["impl"]
    if e.get("only"):
        return impl
    lab = label(r)
    if board(r) == WROVER:
        lab = lab[len(WROVER):].lstrip("-")
    return impl + (f" ({lab})" if lab else "")


def toolchain(strings: list[str]) -> str:
    """The compilers named in the ELF, newest first: "GCC 15.2.0 (esp-15.2.0_20251204)".
    Older ones come from prebuilt libraries linked in (ESP-IDF's WiFi and ROM
    support, for instance)."""
    found = {}
    for t in strings:
        # one level of parentheses inside: "GCC: (Arm GNU Toolchain 14.2.Rel1 (Build arm-14.52)) 14.2.1"
        m = re.match(r"GCC: \(((?:[^()]|\([^()]*\))*)\) (\d+\.\d+\.\d+)", t)
        if m:
            found[m.group(2)] = m.group(1)
        m = re.match(r"(rustc|clang) version (\S+)", t)
        if m:
            found[m.group(2)] = m.group(1)
    vers = sorted(found, key=lambda v: [int(x) for x in re.findall(r"\d+", v)[:3]], reverse=True)
    tinygo = sorted({m.group(1) for t in strings if (m := re.match(r"TinyGo version (\S+)", t))})
    mpy = sorted({m.group(1) for t in strings if (m := re.match(r"MicroPython v(\d\S*)", t))})
    return ", ".join([*(f"TinyGo {v}" for v in tinygo), *(f"MicroPython {v}" for v in mpy),
                      *(f"{'GCC' if found[v] not in ('rustc', 'clang') else found[v]} {v}"
                        + (f" ({found[v]})" if found[v] not in ("rustc", "clang") else "") for v in vers)])


def fmt(v) -> str:
    if v is None:
        return "—"
    if isinstance(v, float) and not v.is_integer():
        return f"{v:,.1f}"
    return f"{int(v):,}"


def missing(r: dict, name: str) -> str:
    """The cell for a benchmark with no samples: not run, or run with its
    check printed (timer_busy's check is its missed ticks) but no values."""
    vals = {c[g] for c in r.get("checks", []) for g in c if name.startswith(g + "_") or name == g}
    if vals:
        return f"no samples (check {', '.join(sorted(vals))})"
    return "not run"


def latest_runs(rs: list[dict]) -> tuple[dict, dict, dict]:
    """The run each column shows on one board: the latest of each key, with
    groups run alone (--only) filling in what it didn't get to, or what
    was added to the suite after it. Returns
    (latest, parts, borrowed): columns, the group runs behind them, and which
    (column, benchmark) cells came from a group run."""
    latest, parts = {}, {}
    for r in rs:                       # sorted by time: the last one of each key wins
        if r["env"].get("only"):
            parts.setdefault(key(r), {})[r["env"]["only"]] = r
        else:
            latest[key(r)] = r
    # A group run on its own boots fills in what the full run didn't get to.
    borrowed = {}
    for k, groups in parts.items():
        if k not in latest:
            continue
        base = latest[k] = {**latest[k], "summary": dict(latest[k]["summary"])}
        for r in groups.values():
            for n, v in r["summary"].items():
                if not n.startswith("_") and n not in base["summary"]:
                    base["summary"][n] = v
                    borrowed[(k, n)] = r
    return latest, parts, borrowed


def board_table(target: str, rs: list[dict]) -> list[str]:
    latest, parts, borrowed = latest_runs(rs)
    cols = sorted(latest, key=lambda k: (not k.startswith("goose"), not k.startswith("c"), k))
    ref = next((latest[k] for k in cols if k == "c"), None)
    lines = [f"### {BOARDS[target]}", ""]
    lines.append("| run | revision | boots | complete | image (flash / static RAM) | compilers in the ELF |")
    lines.append("|---|---|---|---|---|---|")
    for k in cols:
        r = latest[k]
        e = r["env"]
        img = e["image"]["pio"] or e["image"].get("elf_sections") or {}
        size = (f"{img['flash']['used']:,} / {img['ram']['used']:,} B"
                if "flash" in img and "ram" in img else "—")
        tc = toolchain(e["elf"]["toolchain"])
        dirty = " (dirty)" if e["source"]["dirty_files"] else ""
        lines.append(f"| `{k}` [{r['dir']}]({TREE}/{r['dir']}) | "
                     f"`{e['source']['rev'][:7]}`{dirty} | {r['boots']} | "
                     f"{'yes' if r['complete'] else '**no**'} | {size} | {tc} |")
        for g, pr in sorted(parts.get(k, {}).items()):
            lines.append(f"| `{k}`, only {g} † [{pr['dir']}]({TREE}/{pr['dir']}) | "
                         f"`{pr['env']['source']['rev'][:7]}` | {pr['boots']} | "
                         f"{'yes' if pr['complete'] else '**no**'} | — | — |")
    lines.append("")
    if borrowed:
        lines.append("† measured in a run of that group alone, on fresh boots, because the full run "
                     "didn't get that far on this board, or was made before the group was added.")
        lines.append("")
    head = "| benchmark | unit |" + "".join(f" {k} median |" for k in cols)
    if ref:
        head += "".join(f" {k} ÷ c |" for k in cols if k != "c")
    extra = [(a, b) for a, b in EXTRA_RATIOS if a in latest and b in latest]
    head += "".join(f" {a} ÷ {b.replace('goose @ ', '')} |" for a, b in extra)
    lines.append(head)
    lines.append("|" + "---|" * (head.count("|") - 1))
    names = [n for n in ORDER if any(n in latest[k]["summary"] for k in cols)]
    names += sorted({n for k in cols for n in latest[k]["summary"]
                     if not n.startswith("_") and n not in names})
    for n in names:
        unit = next(latest[k]["summary"][n]["unit"] for k in cols if n in latest[k]["summary"])
        row = f"| {n} | {unit} |"
        for k in cols:
            s = latest[k]["summary"].get(n)
            if not s or not s["all"]:
                row += f" {missing(latest[k], n)} |"
                continue
            a = s["all"]
            cell = fmt(a["median"])
            if n in TAILS:
                cell += f" (p99 {fmt(a['p99'])}, max {fmt(a['max'])})"
            if (k, n) in borrowed:
                cell += " †"
            if not s["check_consistent"]:
                cell += " ⚠ results differ between boots"
            elif ref and n in ref["summary"] and ref["summary"][n]["check"] != s["check"] and k != "c":
                cell += f" ⚠ result {s['check']} ≠ c's {ref['summary'][n]['check']}"
            row += f" {cell} |"
        if ref:
            rs_ = ref["summary"].get(n)
            for k in cols:
                if k == "c":
                    continue
                s = latest[k]["summary"].get(n)
                if s and s["all"] and rs_ and rs_["all"] and rs_["all"]["median"]:
                    row += f" {s['all']['median'] / rs_['all']['median']:.2f} |"
                else:
                    row += " — |"
        for a, b in extra:
            sa, sb = latest[a]["summary"].get(n), latest[b]["summary"].get(n)
            if sa and sa["all"] and sb and sb["all"] and sb["all"]["median"]:
                row += f" {sa['all']['median'] / sb['all']['median']:.2f} |"
            else:
                row += " — |"
        lines.append(row)
    lines.append("")
    heaps = [(k, latest[k]["summary"].get("_heap", {})) for k in cols]
    if any(h for _, h in heaps):
        lines.append("Free heap (bytes, first boot) at the start and after the run's lowest point:")
        lines.append("")
        for k, h in heaps:
            if not h:
                continue
            start = (h.get("start") or [None])[0]
            low = min((v[0] for v in h.values() if v and v[0] is not None), default=None)
            lines.append(f"- `{k}`: {fmt(start)} at the start, {fmt(low)} at the lowest")
        lines.append("")
    return lines


def render() -> str:
    rs = runs()
    lines = ["---",
             "description: >-",
             "  Benchmark results for MicroGoose against C, Rust (Embassy), TinyGo and",
             "  MicroPython on ESP32-S3, ESP32 WROOM-32 and WROVER-E, STM32H743 and",
             "  Raspberry Pi Pico 2 W: medians, p99, maxima, image sizes and free heap,",
             "  with every run's raw data.",
             'seo_title: "Benchmark results: Goose vs C, Rust, TinyGo, MicroPython"',
             "---",
             "",
             "<!-- Generated by bench/report.py from bench/results/. Do not edit by hand. -->",
             "# Benchmark results", "",
             "Medians of every sample from every boot of the latest run of each implementation "
             "on each board, with p99 and maximum where the tail is the point. MicroGoose as it "
             f"was at [`perf-baseline`](methodology.md#the-phases) is `{BASELINE}` (revision "
             f"`{BASELINE_REV}`), and `goose` is its latest run where there is a newer one. "
             "[Methodology](methodology.md) defines each benchmark; each run's folder holds its "
             "raw console output, every sample, its build log and its configuration.", "",
             "Drawn from the same runs by `bench/charts.py`; the tables below hold every figure.",
             "", '<figure class="mg-chart" markdown="0">',
             '--8<-- "docs/benchmarks/charts/vs-c.svg"', "</figure>", "",
             '<figure class="mg-chart" markdown="0">',
             '--8<-- "docs/benchmarks/charts/languages-s3.svg"', "</figure>", ""]
    for t in BOARDS:
        tr = [r for r in rs if board(r) == t]
        if tr:
            lines += board_table(t, tr)
    return "\n".join(lines).rstrip() + "\n"


def main():
    ap = argparse.ArgumentParser(description=__doc__.split("\n")[0])
    ap.add_argument("--check", action="store_true")
    a = ap.parse_args()
    text = render()
    if a.check:
        if not OUT.exists() or OUT.read_text(encoding="utf-8") != text:
            sys.exit(f"{OUT.relative_to(ROOT)} is stale: run python bench/report.py")
        return
    OUT.parent.mkdir(parents=True, exist_ok=True)
    OUT.write_text(text, encoding="utf-8")
    print(f"wrote {OUT.relative_to(ROOT)}")


if __name__ == "__main__":
    main()
