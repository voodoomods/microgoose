## What and why

## How it was tested

- [ ] `python -m pytest` and `ruff check .`
- [ ] Ran on hardware (which boards, which programs):
- [ ] `tests/conformance.py --target ...` still 12/12 where relevant

CI builds every example for every target and runs the 32-bit host
conformance check. It cannot run anything on a real board, so say what you
ran by hand.
