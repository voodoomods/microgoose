# Checks for the event_wait fix (0b52e83)

- **Conformance, in Renode.** `tests/conformance.py --target h7 --emulate`,
  on the fix and on main's port (main's `mg_h7.c` and `FreeRTOSConfig.h`
  put in place, nothing else changed): 22 of 22 pass on both, and
  `02_memory`, `21_raytrace` and `22_image_filters` are skipped on the H7
  on both. Renode was 1.16.1, from the `docker.io/antmicro/renode:latest`
  image, run with Podman through `renode_podman.py` (`MG_RENODE` pointed
  at a `.bat` that runs it). Renode on Windows, 1.17.1, was blocked by the
  machine's application control.
- **Conformance, on the board.** Two tries, kept here: `01_tour`,
  `03_strings` and `04_errors` passed, and `02_memory` was skipped, before
  the ST-Link stopped answering between back-to-back flashes, at
  `05_shapes` and then at `03_strings`.
- **`sync_stress`, on the board, with the fix:** @pass. 60 timed waits,
  none early, the latest 1,001 us after its deadline.
- **`sync_stress`, in Renode:** it stops after step 2 (turns), on the fix
  and on main's port alike. Step 3's timed waits read the port's clock,
  which counts with the DWT cycle counter, and Renode doesn't model the
  DWT: its log shows reads of `0xE0001004` from a non-existing
  peripheral. So the emulator can't run it.
