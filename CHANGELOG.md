# Changelog

## 0.1.1 (2026-11-28)

- The first release on PyPI. 0.1.0 was tagged but never published,
  because its release workflow also targeted TestPyPI, which isn't used.
- The release workflow publishes to PyPI only.

## 0.1.0 (2026-11-28)

The first release.

- The `microgoose` command: `new`, `build`, `run`, `flash`, `monitor` and `setup`.
- Targets:
  - `s3`: ESP32-S3
  - `esp32`: ESP32 WROOM-32 and WROVER-E
  - `h7`: STM32H743
- Goose v2026.4, downloaded on first use and verified by SHA-256.
- Data-stack overflow guards: hardware watchpoints on the ESP32s, MPU regions
  on the STM32H7, and canaries for any stacks beyond those.
- `import esp;`: time, GPIO, WS2812 LED, ADC, chip temperature, RNG and
  system info.
- Tested: all 12 stock Goose samples match the PC output on the ESP32-S3,
  WROOM-32, WROVER-E and STM32H743.
