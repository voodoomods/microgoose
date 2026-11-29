# Changelog

## Unreleased

- `--emulate` runs a target's firmware in an emulator of its chip instead of
  on a board: Espressif's QEMU for `s3` (octal PSRAM) and `esp32` (as a
  WROOM-32), Renode for `h7`. `tests/conformance.py --emulate` runs the
  stock samples there. CI does both on every pull request for all three
  targets, along with a check that a data stack overflow hits the hardware
  guard.
- `tests/conformance.py` exits non-zero unless every sample passes.
- Networking on the ESP32s: `import net;` brings WiFi, mDNS names
  (`microgoose.local`), NTP time, an HTTP and HTTPS client, an HTTP server
  the program answers itself, and TCP and UDP sockets. `microgoose wifi SSID`
  saves the network; `--net` makes any program networked. See the new
  Networking page.
- Updates over WiFi: once a board runs a networked program, `run --ota`,
  `flash --ota` and `monitor --ota` work without a cable. Updates are signed
  with a key `microgoose wifi` makes, go to the app slot not running, and roll
  back if the new app never gets online. Images sent over WiFi carry no WiFi
  password; the board keeps the one a USB flash gave it.
- MQTT in `import net;`: connect (`mqtt://`, `mqtts://`, `ws://`, `wss://`,
  with a login and a last will), publish and subscribe at QoS 0 to 2, and
  `mqtt_next` for incoming messages. The board reconnects and subscribes
  again by itself. `examples/mqtt.goose` reports its temperature and answers
  commands.
- SSH and SFTP on networked boards, port 22: `microgoose ssh` opens a small
  shell (`ls`, `cat`, `rm`, `mkdir`, `mv`, `info`, `log`, `restart`) or runs
  one command, and `microgoose sftp` moves files in and out of the board's
  file tree. Logins take the PC's own Ed25519 key, made on first use, and any
  in `~/.microgoose/authorized_keys`; no passwords. The board keeps its host
  key across updates. The server is MicroGoose's own, on Monocypher
  (curve25519-sha256 with strict key exchange, Ed25519, chacha20-poly1305),
  and `tests/test_ssh.py` drives it with OpenSSH on the PC.
- A network console on port 3233 mirrors everything the board prints and
  replays the run from its start. It keeps the run across a crash and notes
  how it ended.
- The ESP32 firmware uses its own partition table: two 1.9 MB app slots.
- Files on the board: Goose's file functions work against a RAM filesystem
  that starts with the files given to `--data`. `--stdin FILE` feeds
  `read_line` and `read_stdin`.
- `--include HEADER` passes a C header to the Goose compiler, for `extern fn`s
  that bind C functions written alongside the program.
- stderr shows in red on every board's console.
- The STM32H7 can be reflashed after a program ends, without a manual reset.
- The conformance run covers every stock sample a board can run (26 of 32;
  five draw in desktop windows and two need over 8 MB). Every sample that
  fits a board's memory matches the PC: 24 of 24 on the ESP32-S3, 21 of 21
  on the WROOM-32, 20 of 20 on the STM32H743.
- Goose runtime errors on ESP-IDF 6 print their message instead of crashing
  (picolibc's `fflush(NULL)`).
- An ESP-IDF build rebuilds from clean when its build configuration changed,
  instead of linking with stale flags.
- Copyright holder spelled VoodooMods; the trademark policy is withdrawn.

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
