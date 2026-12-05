# Benchmarks

MicroGoose against native C, Rust, TinyGo and MicroPython, on the same
boards. [docs/benchmarks/methodology.md](../docs/benchmarks/methodology.md)
says what is measured and how. [docs/benchmarks/results.md](../docs/benchmarks/results.md)
holds the tables, generated from `results/`.

| Path | What it is |
|---|---|
| `goose/bench.goose` | the suite in Goose |
| `c/bench.c` | the suite in C, on FreeRTOS; `c/esp/`, `c/h7/` and `c/rp2350/` (the Pico 2 W) are its projects |
| `rust/` | the suite in Rust, on Embassy: `common/` is the suite, `esp/` and `h7/` the boards |
| `tinygo/` | the suite in Go, built with TinyGo: `main.go` is the suite, `board_*.go` the boards, `h7/` the DevEBox board file and target |
| `micropython/` | the suite in MicroPython: `bench.py` is the suite (frozen into the firmware as `main.py`), `rtt.py` the H7's console, `boards/DEVEBOX_H743` the H7 board definition |
| `run.py` | builds, flashes, captures each boot, keeps everything in `results/<run>/` |
| `stats.py` | the statistics, in plain Python |
| `report.py` | `results/` → `docs/benchmarks/results.md` |
| `charts.py` | `results/` → the SVG charts in `docs/benchmarks/charts/` |
| `results/` | every published run: raw console, samples, build log, configuration |
| `results/dev/` | runs of earlier versions of the suite, made while writing it; not in the report |
| `results/before/` | runs of main just before an [optimization](../docs/benchmarks/optimizations.md), where it had changed since the last published run; not in the report |
| `results/priority/` | runs with `--prio-up` or `--busy`: the suite's main program above its workers' priority, or two busy workers ([Optimizations, section 11](../docs/benchmarks/optimizations.md#11-events-ahead-of-the-workers)); not in the report |
| `results/correctness/` | runs for the [correctness issues](../docs/benchmarks/findings.md#correctness-issues-found-while-measuring) (`--dir correctness`); not in the report |

```bash
python bench/run.py --target s3 --impl goose --boots 5
```

The WROVER-E runs the WROOM-32's images: run it with `--target esp32
--label wrover` (or `wrover-` and a name, for a variant). The label is
how the report tells its runs from the WROOM-32's.

```bash
python bench/report.py
python bench/charts.py
```

Both take `--check`, which fails if what they would write differs from
what is committed.
