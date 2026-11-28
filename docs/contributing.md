# Contributing

## Development setup

```bash
python -m pip install -r requirements-dev.txt
python -m pytest            # unit tests for mg.py's fixes
ruff check .                # lint
mkdocs serve                # this site, live at http://127.0.0.1:8000
```

## What CI checks

Every pull request runs the jobs below. `main` only accepts changes that pass
all of them.

| Job | What it catches |
|---|---|
| lint | Python style and common bugs (`ruff`) |
| unit tests | regressions in `xtensa_abi_fix` and `ptr64_layout`, and compiler/runtime version mismatches |
| host 32-bit conformance | stock samples built with `gcc -m32` through the full pipeline and diffed against `goose run`; catches layout bugs without hardware |
| firmware (s3, esp32, h7) | every example builds for every target |
| docs | this site builds with no broken links (`mkdocs build --strict`) |

The Goose compiler CI uses is pinned by version and SHA-256 in
`.github/actions/setup-goose`. The PlatformIO platforms and the Python tools
are pinned as well, in the `platformio.ini` files and `requirements-dev.txt`.

## Testing on hardware

CI can't run on a board, so if a change touches a port, the HAL or the
fixes, run the stock samples on real hardware:

```bash
python tests/conformance.py --target s3
python tests/conformance.py --target h7
MG_PORT=COM7 python tests/conformance.py --target esp32
```

Each sample's PC output and board output are saved to
`build/conformance/<target>/`. Say in the pull request which boards you ran.

## Layout

| Path | What |
|---|---|
| `mg.py` | the driver: staging, Goose → C, fixes, build, flash, console |
| `lib/esp.goose` | the Goose side of the hardware API |
| `components/microgoose/` | ESP-IDF component: POSIX shim, HAL, main task |
| `firmware/` | ESP-IDF project for `s3` and `esp32` |
| `ports/stm32h7/` | bare-metal STM32H743 port |
| `ports/nano/` | AVR build probe (not a working port) |
| `tests/` | unit tests, host 32-bit check, board conformance |
| `docs/` | this site |
