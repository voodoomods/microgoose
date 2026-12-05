# SPDX-License-Identifier: Apache-2.0
# Copyright 2026 VoodooMods
"""The benchmark harness's parsing and statistics (bench/run.py, bench/stats.py)."""
import re
import sys
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(ROOT))
from bench import report, run, stats  # noqa: E402

# Lines of a boot that arrived whole:
# bench/results/dev/20261202T094537Z-s3-goose-6192126/boot1.txt
CONSOLE = """\
I (312) boot: ESP-IDF noise before the program
@meta impl goose
@meta cpu_mhz 240
@heap start 8605983
@v crc32 us 3564 3568 3563 3568 3568 3563 3568 3563 3568 3564 3567 3568 3564 3567 3564
@check crc32 2263583667
@heap crc32 8605983
@v spawn_wait us 208 215 209 216 208 208 213 208 215 208 208 208 208 208 207 208 208 208 209 209
@v spawn_wait us 208 208 214 208 209 212 208 214 208 210 208 208 211 208 208 209 208 209 207 208
@v spawn_wait us 207 213 207 207 211 207 213 207 214 208
@check spawn_wait 50
garbage @v not at the start of a line
@done
"""
CRC32 = [3564, 3568, 3563, 3568, 3568, 3563, 3568, 3563, 3568, 3564, 3567, 3568, 3564, 3567, 3564]

GAP = "@v timer_idle_gap us" + " 1000" * 20 + "\n"
WAKE = "@v timer_idle_wake us" + " 10" * 20 + "\n"
# Where the host lost console bytes, lines 200 to 206 of
# bench/results/dev/20261202T080107Z-s3-goose-6192126/boot1.txt: three sample
# lines arrived cut, and six more not at all.
CUT = GAP + """\
@v timer_idle_gap us 1000 1000 1000 1000 1000 1000
@v ti000 1000 1000 1000 1000 1000 1000 1000 1000 1000 1000 11000 1000
""" + GAP * 2 + "@v t000\n" + GAP
TIMER_END = "@check timer_idle 0\n@heap timer_idle 8603843\n@done\n"


def test_parse_reads_the_protocol_and_nothing_else():
    p = run.parse(CONSOLE.replace("\n", "\r\n"))
    assert p["done"]
    assert p["meta"] == {"impl": "goose", "cpu_mhz": "240"}
    assert list(p["samples"]) == ["crc32", "spawn_wait"]
    assert p["samples"]["crc32"] == CRC32
    assert len(p["samples"]["spawn_wait"]) == 50 and p["samples"]["spawn_wait"][-1] == 208
    assert p["unit"] == {"crc32": "us", "spawn_wait": "us"}
    assert p["check"] == {"crc32": "2263583667", "spawn_wait": "50"}
    assert p["heap"] == {"start": 8605983, "crc32": 8605983}
    assert p["damage"] == []


def test_a_cut_line_is_damage_and_never_a_benchmark():
    whole = run.parse(GAP * 50 + WAKE * 50 + TIMER_END)
    assert whole["damage"] == [] and len(whole["samples"]["timer_idle_gap"]) == 1000

    p = run.parse(GAP * 37 + CUT + WAKE * 50 + TIMER_END)
    assert p["done"]
    assert list(p["samples"]) == ["timer_idle_gap", "timer_idle_wake"]
    assert p["unit"] == {"timer_idle_gap": "us", "timer_idle_wake": "us"}
    assert len(p["samples"]["timer_idle_gap"]) == 826
    assert set(p["samples"]["timer_idle_gap"]) == {1000}      # 11000 was two values
    assert p["damage"] == [
        "line 40: not a line the suite prints: "
        "@v ti000 1000 1000 1000 1000 1000 1000 1000 1000 1000 1000 1...",
        "line 43: not a line the suite prints: @v t000",
        "timer_idle_gap: 826 samples, 174 short of 1000"]


def test_a_boot_is_counted_against_the_suite():
    # whole lines gone, nothing cut: only the count shows it
    p = run.parse(CONSOLE.replace(CONSOLE.splitlines()[8] + "\n", ""))
    assert p["damage"] == ["spawn_wait: 30 samples, 20 short of 50"]
    # a line joined to the next one
    joined = "@v crc32 us 3564 35@heap crc32 8605983\n@check crc32 2263583667\n"
    assert run.parse(joined)["damage"] == [
        "line 1: not a line the suite prints: @v crc32 us 3564 35@heap crc32 8605983",
        "crc32: 0 samples, 15 short of 15"]
    assert run.parse(CONSOLE.replace("@check crc32 2263583667\n", ""))["damage"] == [
        "crc32: no @check line"]
    # a boot that stopped early, or ran one group, has no damage for what it didn't run
    assert run.parse("@meta only compute\n" + CONSOLE.split("@v spawn_wait")[0])["damage"] == []


def test_a_timers_missed_ticks_give_no_samples():
    end = "@check timer_idle 3\n@done\n"
    gap = "@v timer_idle_gap us" + " 1000" * 17 + "\n"
    wake = "@v timer_idle_wake us" + " 10" * 17 + "\n"
    assert run.parse(GAP * 49 + gap + WAKE * 49 + wake + end)["damage"] == []
    assert run.parse(GAP * 49 + gap + WAKE * 49 + end)["damage"] == [
        "timer_idle_wake: 980 samples, 17 short of 997"]
    # every tick missed, as bench/results/20261130T000101Z-s3-tinygo-cores-06500d6 has it
    assert run.parse("@check timer_busy 1010\n@done\n")["damage"] == []


def test_counts_are_the_suites_parameters():
    src = (ROOT / "bench/goose/bench.goose").read_text(encoding="utf-8")
    p = {k: int(v) for k, v in re.findall(r"^let (\w+) = (\d+);", src, re.M)}
    assert run.COUNTS == {**dict.fromkeys(run.COUNTS, p["REPS"]),
                          "pingpong": p["PING_ROUNDS"] * 5, "spawn_wait": p["SPAWN_N"],
                          **dict.fromkeys(run.TIMERS, p["TIMER_TICKS"]),
                          **dict.fromkeys(run.PINS, p["PIN_EDGES"]),
                          "fault_contained": p["FAULT_N"]}
    assert sorted(run.COUNTS) == sorted(report.ORDER)
    assert "if k == 20 { print(line);" in src and run.PER_LINE == 20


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
    assert s["crc32"]["check_consistent"] and s["crc32"]["boot_medians"] == [3567, 3567]
    assert not stats.summarize([a, b])["crc32"]["check_consistent"]


def test_scrub_hides_the_home_directory():
    home = str(Path.home())
    assert home not in run.scrub(f"compiling {home}/x.c and {Path.home().as_posix()}/y.c")


def test_a_wrover_label_names_the_board():
    """The WROVER-E runs the WROOM's images (--target esp32): its runs are
    told apart by their label, which then names no variant of its own."""
    def r(target, label, only=""):
        env = {"utc": "20261205T165404Z", "target": target, "impl": "goose",
               "source": {"rev": "e38087e0"}, "only": only}
        name = f"20261205T165404Z-{target}-goose-e38087e" + (f"-{label}" if label else "")
        return {"dir": name, "env": env}
    assert report.board(r("esp32", "wrover")) == "wrover"
    assert report.key(r("esp32", "wrover")) == "goose"
    assert report.board(r("esp32", "wrover-worker-reserve-4k")) == "wrover"
    assert report.key(r("esp32", "wrover-worker-reserve-4k")) == "goose (worker-reserve-4k)"
    assert report.key(r("esp32", "wrover-events", only="events")) == "goose"
    assert report.board(r("esp32", "")) == "esp32"
    assert report.board(r("esp32", "wroverish")) == "esp32"
    assert report.board(r("s3", "wrover")) == "s3"


def test_the_final_reports_tables_are_current():
    """docs/benchmarks/report.md includes bench/tables/*.md, which
    bench/final.py writes from the stored runs: a table that no longer
    matches them is stale."""
    from bench import final
    for name, text in final.render().items():
        assert (final.OUT / name).read_text(encoding="utf-8") == text, name


def test_code_lines_skips_comments_and_blank_lines(tmp_path):
    from bench import final
    c = tmp_path / "a.c"
    c.write_text("/* one\n   two */\nint x;  // kept: code comes first\n\n// gone\nint y;\n",
                 encoding="utf-8")
    assert final.code_lines(c) == 2
    py = tmp_path / "a.py"
    py.write_text('"""doc\nstring"""\nimport os\n# gone\n\nx = 1  # kept\n', encoding="utf-8")
    assert final.code_lines(py) == 2
