# SPDX-License-Identifier: Apache-2.0
# Copyright 2026 VoodooMods
"""Statistics for benchmark samples: plain Python, so anyone can check them.

Percentiles are nearest-rank on the sorted samples (no interpolation): every
reported percentile, minimum and maximum is a value the board printed. The
95% confidence interval of the median is a percentile bootstrap with a fixed
seed, so recomputing it from samples.json gives the same numbers.
"""
import math
import random
import statistics

BOOTSTRAP = 2000
SEED = 1


def pct(sorted_vals: list, p: float):
    """Nearest-rank percentile: the smallest value with at least p% at or below it."""
    if not sorted_vals:
        return None
    k = max(1, math.ceil(p / 100 * len(sorted_vals)))
    return sorted_vals[k - 1]


def median_ci(vals: list) -> tuple:
    rng = random.Random(SEED)
    n = len(vals)
    meds = sorted(statistics.median(rng.choices(vals, k=n)) for _ in range(BOOTSTRAP))
    return meds[int(0.025 * BOOTSTRAP)], meds[int(0.975 * BOOTSTRAP) - 1]


def describe(vals: list) -> dict:
    s = sorted(vals)
    mean = statistics.fmean(s)
    sd = statistics.stdev(s) if len(s) > 1 else 0.0
    lo, hi = median_ci(s) if len(s) > 1 else (s[0], s[0])
    return {"n": len(s), "min": s[0], "p5": pct(s, 5), "p25": pct(s, 25),
            "median": statistics.median(s), "p75": pct(s, 75), "p90": pct(s, 90),
            "p99": pct(s, 99), "max": s[-1], "mean": round(mean, 3), "stdev": round(sd, 3),
            "cv_pct": round(100 * sd / mean, 2) if mean else None,
            "median_ci95": [lo, hi]}


def summarize(boots: list) -> dict:
    """Per benchmark: all boots' samples pooled, each boot's median, whether
    every boot computed the same result, and the free heap after it."""
    names = []
    for b in boots:
        names += [n for n in b["samples"] if n not in names]
    out = {}
    for n in names:
        per_boot = [b["samples"].get(n, []) for b in boots]
        pooled = [v for vs in per_boot for v in vs]
        checks = sorted({b["check"].get(n) for b in boots if n in b["check"]} |
                        {b["check"].get(n.rsplit("_", 1)[0]) for b in boots
                         if n.rsplit("_", 1)[0] in b["check"] and n not in b["check"]})
        out[n] = {
            "unit": next(b["unit"][n] for b in boots if n in b["unit"]),
            "all": describe(pooled) if pooled else None,
            "boot_medians": [statistics.median(vs) if vs else None for vs in per_boot],
            "check": checks[0] if len(checks) == 1 else checks,
            "check_consistent": len(checks) == 1,
            "heap_after": [b["heap"].get(n) for b in boots],
        }
    out["_heap"] = {k: [b["heap"].get(k) for b in boots]
                    for k in dict.fromkeys(k for b in boots for k in b["heap"])}
    out["_meta"] = boots[0]["meta"] if boots else {}
    return out


def table(summary: dict) -> str:
    rows = [f"{'benchmark':18} {'unit':4} {'n':>5} {'min':>8} {'median':>9} {'p99':>8} "
            f"{'max':>8} {'cv%':>6}  boot medians          check"]
    for n, s in summary.items():
        if n.startswith("_") or not s["all"]:
            continue
        a = s["all"]
        bm = " ".join(f"{m:g}" for m in s["boot_medians"] if m is not None)
        ck = s["check"] if s["check_consistent"] else f"DIFFERS {s['check']}"
        rows.append(f"{n:18} {s['unit']:4} {a['n']:5} {a['min']:8} {a['median']:9g} {a['p99']:8} "
                    f"{a['max']:8} {a['cv_pct'] if a['cv_pct'] is not None else '':>6}  {bm:21} {ck}")
    return "\n".join(rows)
