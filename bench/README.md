# Benchmarks

MicroGoose against native C and Rust, and later TinyGo and MicroPython, on
the same boards. [docs/benchmarks/methodology.md](../docs/benchmarks/methodology.md)
says what is measured and how. [docs/benchmarks/results.md](../docs/benchmarks/results.md)
holds the tables, generated from `results/`.

| Path | What it is |
|---|---|
| `goose/bench.goose` | the suite in Goose |
| `c/bench.c` | the suite in C, on FreeRTOS; `c/esp/` and `c/h7/` are its projects |
| `rust/` | the suite in Rust, on Embassy: `common/` is the suite, `esp/` and `h7/` the boards |
| `run.py` | builds, flashes, captures each boot, keeps everything in `results/<run>/` |
| `stats.py` | the statistics, in plain Python |
| `report.py` | `results/` → `docs/benchmarks/results.md` |
| `results/` | every published run: raw console, samples, build log, configuration |
| `results/dev/` | runs of earlier versions of the suite, made while writing it; not in the report |
| `results/correctness/` | runs for the [correctness issues](../docs/benchmarks/findings.md#correctness-issues-found-while-measuring) (`--dir correctness`); not in the report |

```bash
python bench/run.py --target s3 --impl goose --boots 5
```

```bash
python bench/report.py
```
