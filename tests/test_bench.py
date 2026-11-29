# SPDX-License-Identifier: Apache-2.0
# Copyright 2026 VoodooMods
"""The benchmark harness's parsing and statistics (bench/run.py, bench/stats.py)."""
import sys
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(ROOT))
from bench import run, stats  # noqa: E402

CONSOLE = """\
I (312) boot: ESP-IDF noise before the program
@meta impl goose
@meta cpu_mhz 240
@heap start 1000
@v crc32 us 10 11 12
@v crc32 us 13 14
@check crc32 2263583667
@heap crc32 990
garbage @v not at the start of a line
@done
"""


def test_parse_reads_the_protocol_and_nothing_else():
    p = run.parse(CONSOLE.replace("\n", "\r\n"))
    assert p["done"]
    assert p["meta"] == {"impl": "goose", "cpu_mhz": "240"}
    assert p["samples"] == {"crc32": [10, 11, 12, 13, 14]}
    assert p["unit"] == {"crc32": "us"}
    assert p["check"] == {"crc32": "2263583667"}
    assert p["heap"] == {"start": 1000, "crc32": 990}


def test_percentiles_are_values_that_were_measured():
    s = sorted([5, 1, 4, 2, 3, 100, 6, 7, 8, 9])
    assert stats.pct(s, 50) == 5
    assert stats.pct(s, 90) == 9
    assert stats.pct(s, 99) == 100
    assert stats.pct(s, 0.1) == 1
    d = stats.describe(s)
    assert (d["min"], d["max"], d["n"]) == (1, 100, 10)
    assert d["median"] == 5.5
    lo, hi = d["median_ci95"]
    assert lo <= d["median"] <= hi


def test_bootstrap_is_repeatable():
    vals = [3, 1, 4, 1, 5, 9, 2, 6, 5, 3, 5]
    assert stats.median_ci(vals) == stats.median_ci(list(vals))


def test_summary_flags_results_that_differ_between_boots():
    a = run.parse(CONSOLE)
    b = run.parse(CONSOLE.replace("@check crc32 2263583667", "@check crc32 1"))
    s = stats.summarize([a, a])
    assert s["crc32"]["check_consistent"] and s["crc32"]["boot_medians"] == [12, 12]
    assert not stats.summarize([a, b])["crc32"]["check_consistent"]


def test_scrub_hides_the_home_directory():
    home = str(Path.home())
    assert home not in run.scrub(f"compiling {home}/x.c and {Path.home().as_posix()}/y.c")
