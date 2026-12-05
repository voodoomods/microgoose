// SPDX-License-Identifier: Apache-2.0
// Copyright 2026 VoodooMods
//
// What a spawn and wait costs, and what it's made of. The program has the
// bench's globals (bench/goose/bench.goose), so each worker's copy of them
// is as large as in the bench's spawn_wait:
//   1. spawn_wait as the bench runs it: an empty worker, spawned and
//      waited for, 200 times after 5 not counted. With a runtime built
//      with the spawn marks (an experiment patch), each step's time too.
//   2. Where a calloc of a worker's globals lands, and of sizes around
//      ESP-IDF's 16 KB line between internal RAM and PSRAM.
//   3. The pieces, each 100 times: calloc and free of the globals' size
//      where calloc puts it, in internal RAM and in PSRAM; memset of that
//      size in each; an empty pthread and an empty FreeRTOS task.
//   4. memset's results, at every alignment and small length.
//   5. spawn_wait again.
// From this folder:
//   microgoose run spawn_costs.goose --target s3 --include spawn_costs.h
import mcu;
extern fn sp_board() -> i32;
extern fn sp_reset_samples();
extern fn sp_sample(dt: i64);
extern fn sp_pct(p: i64) -> i64;
extern fn sp_mean_x100() -> i64;
extern fn sp_where_calloc(n: i64) -> i64;
extern fn sp_internal_free() -> i64;
extern fn sp_calloc_free(n: i64, where: i64, reps: i64);
extern fn sp_malloc_free(n: i64, where: i64, reps: i64);
extern fn sp_memset(n: i64, where: i64, reps: i64);
extern fn sp_memset_check() -> i64;
extern fn sp_pthread(reps: i64);
extern fn sp_task(reps: i64);
extern fn sp_failures() -> i64;
extern fn sp_marks_on() -> i32;
extern fn sp_mark_clear();
extern fn sp_mark_reset();
extern fn sp_mark_take();
extern fn sp_mark_count(k: i64) -> i64;
extern fn sp_mark_mean_x100(k: i64) -> i64;
extern fn sp_parked_runs() -> i64;

// The bench's globals.
var BUF: u8[16384] = [0; 16384];
var A: i32[2048] = [0; 2048];
var MA: f32[1024] = [0.0; 1024];
var MB: f32[1024] = [0.0; 1024];
var MC: f32[1024] = [0.0; 1024];

// Their bytes: what each worker's copy holds, less the few scalars that
// mcu and this program add.
let GLOBALS = 16384 + 2048 * 4 + 3 * 1024 * 4;
let N = 200;
let REPS = 100;

thread_fn noop() {}

fn spawn_wait(label: u8[:]) {
    sp_reset_samples();
    sp_mark_clear();
    for r in N + 5 {
        sp_mark_reset();
        let t0 = micros();
        thread_wait(thread_spawn(noop));
        let dt = micros() - t0;
        if r >= 5 {
            sp_sample(dt);
            sp_mark_take();
        }
    }
    print("@spawn ", label, " n ", N, " p10 ", sp_pct(10), " median ", sp_pct(50), " p90 ",
          sp_pct(90), " max ", sp_pct(100), " mean_x100 ", sp_mean_x100());
    if sp_parked_runs() >= 0 {
        print("@pool ", label, " parked_runs ", sp_parked_runs());
    }
    if sp_marks_on() == 1 {
        for k in 16 {
            if sp_mark_count(k) > 0 {
                print("@mark ", label, " ", k, " n ", sp_mark_count(k), " mean_us_x100 ",
                      sp_mark_mean_x100(k));
            }
        }
    }
}

fn per(name: u8[:], t: i64, n: i64) {
    print("@prof ", name, " ns_per ", t * 1000 / n);
}

fn pieces() {
    var t0 = micros();
    t0 = micros(); sp_calloc_free(GLOBALS, 0, REPS); per("calloc_free_globals", micros() - t0, REPS);
    t0 = micros(); sp_malloc_free(GLOBALS, 0, REPS); per("malloc_free_globals", micros() - t0, REPS);
    t0 = micros(); sp_memset(GLOBALS, 0, REPS); per("memset_globals", micros() - t0, REPS);
    if sp_board() == 1 {
        t0 = micros(); sp_calloc_free(GLOBALS, 1, REPS); per("calloc_free_globals_internal", micros() - t0, REPS);
        t0 = micros(); sp_calloc_free(GLOBALS, 2, REPS); per("calloc_free_globals_psram", micros() - t0, REPS);
        t0 = micros(); sp_malloc_free(GLOBALS, 2, REPS); per("malloc_free_globals_psram", micros() - t0, REPS);
        t0 = micros(); sp_memset(GLOBALS, 1, REPS); per("memset_globals_internal", micros() - t0, REPS);
        t0 = micros(); sp_memset(GLOBALS, 2, REPS); per("memset_globals_psram", micros() - t0, REPS);
    }
    t0 = micros(); sp_pthread(REPS); per("pthread_empty", micros() - t0, REPS);
    t0 = micros(); sp_task(REPS); per("task_empty", micros() - t0, REPS);
    print("@prof failures ", sp_failures());
    print("@memset wrong_bytes ", sp_memset_check());
}

fn main() {
    BUF[0] = 1;
    A[0] = 1;
    print("@heap internal_free ", sp_internal_free());
    print("@where globals ", GLOBALS, " lands ", sp_where_calloc(GLOBALS), " 16384 lands ",
          sp_where_calloc(16384), " 16385 lands ", sp_where_calloc(16385));
    spawn_wait("first");
    pieces();
    spawn_wait("again");
    print("@done ", BUF[0] + A[0]);
}
