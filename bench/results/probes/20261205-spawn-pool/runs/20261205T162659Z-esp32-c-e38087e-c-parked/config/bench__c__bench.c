// SPDX-License-Identifier: Apache-2.0
// Copyright 2026 VoodooMods
/* MicroGoose benchmark suite, native C implementation: the workloads of
   bench/goose/bench.goose, written the way a C programmer would write them
   for FreeRTOS, with the same parameters and the same output protocol
   (see that file, and docs/benchmarks/methodology.md).

   Threads are FreeRTOS tasks at the priority and stack size Goose's workers
   get; queues are FreeRTOS queues deep enough that a put never waits,
   as a put on a Goose queue never does. There is no contained-fault
   benchmark: C has nothing that ends one task's bug without the program. */
#include "bench_port.h"

#include <stddef.h>
#include <stdint.h>
#include <string.h>

#ifdef ESP_PLATFORM
#include "freertos/FreeRTOS.h"
#include "freertos/queue.h"
#include "freertos/semphr.h"
#include "freertos/task.h"
#else
#include "FreeRTOS.h"
#include "queue.h"
#include "semphr.h"
#include "task.h"
#endif

#define WARMUP 2
#define REPS 15

#define CRC_BYTES 16384
#define SORT_N 2048
#define MANDEL_W 48
#define MANDEL_H 32
#define MANDEL_IT 128
#define MAT_N 32
#define SCALE_W 64
#define SCALE_H 48
#define SCALE_IT 256
#define QUEUE_MSGS 2000
#define PING_ROUNDS 200
#define SPAWN_N 50
#define TIMER_TICKS 1000
#define TIMER_US 1000
#define PIN_EDGES 1000
#define PIN_HZ 997
#define CLOCK_READS 1000

/* What bench/run.py sets for one run, in bench_local.h: a file of its own
   beside this one that git ignores. A build without the file is the whole
   suite as every published table has it.
     BENCH_ONLY <group>   that group alone (--only; `events` is timers and pins)
     BENCH_PRIO_UP <n>    the suite's task n priorities above its workers (--prio-up)
     BENCH_BUSY <n>       n tasks spin beside timer_busy and pin_busy (--busy) */
#if __has_include("bench_local.h")
#include "bench_local.h"
#endif
#ifndef BENCH_PRIO_UP
#define BENCH_PRIO_UP 0
#endif
#ifndef BENCH_BUSY
#define BENCH_BUSY 1
#endif

/* ---- output: no printf, whose int64 support varies by libc ---- */

static char s_line[512];
static int s_len;

static void out_s(const char *s) {
    while (*s && s_len < (int)sizeof s_line - 1) s_line[s_len++] = *s++;
}
static void out_i(int64_t v) {
    char b[24];
    int n = 0;
    uint64_t u = v < 0 ? (uint64_t)0 - (uint64_t)v : (uint64_t)v;
    do { b[n++] = (char)('0' + u % 10); u /= 10; } while (u);
    if (v < 0) b[n++] = '-';
    while (n && s_len < (int)sizeof s_line - 1) s_line[s_len++] = b[--n];
}
static void out_end(void) {
    s_line[s_len++] = '\n';
    bp_write(s_line, s_len);
    s_len = 0;
}

static void emit(const char *name, const char *unit, const int64_t *v, int n) {
    int k = 0;
    for (int i = 0; i < n; i++) {
        if (k == 0) { out_s("@v "); out_s(name); out_s(" "); out_s(unit); }
        out_s(" ");
        out_i(v[i]);
        if (++k == 20) { out_end(); k = 0; }
    }
    if (k) out_end();
}
static void check(const char *name, int64_t v) { out_s("@check "); out_s(name); out_s(" "); out_i(v); out_end(); }
static void meta(const char *key, int64_t v) { out_s("@meta "); out_s(key); out_s(" "); out_i(v); out_end(); }
static void heap(const char *after) { out_s("@heap "); out_s(after); out_s(" "); out_i(bp_free_heap()); out_end(); }

/* ---- compute workloads ---- */

static uint8_t BUF[CRC_BYTES];
static int32_t A[SORT_N];
static float MA[MAT_N * MAT_N], MB[MAT_N * MAT_N], MC[MAT_N * MAT_N];

static inline uint32_t lcg(uint32_t s) { return s * 1103515245u + 12345u; }

static void crc_fill(void) {
    uint32_t s = 1;
    for (int i = 0; i < CRC_BYTES; i++) { s = lcg(s); BUF[i] = (uint8_t)(s >> 16); }
}

static uint32_t crc32(void) {
    uint32_t c = 0xFFFFFFFFu;
    for (int i = 0; i < CRC_BYTES; i++) {
        c ^= BUF[i];
        for (int k = 0; k < 8; k++) c = (c & 1) ? (c >> 1) ^ 0xEDB88320u : c >> 1;
    }
    return ~c;
}

static void sort_fill(void) {
    uint32_t s = 2;
    for (int i = 0; i < SORT_N; i++) { s = lcg(s); A[i] = (int32_t)(s >> 1); }
}

static void sift_down(int start, int end) {
    int root = start;
    for (;;) {
        int child = 2 * root + 1;
        if (child > end) break;
        int sw = root;
        if (A[sw] < A[child]) sw = child;
        if (child + 1 <= end && A[sw] < A[child + 1]) sw = child + 1;
        if (sw == root) break;
        int32_t t = A[root];
        A[root] = A[sw];
        A[sw] = t;
        root = sw;
    }
}

static void heapsort(void) {
    int n = SORT_N;
    for (int start = (n - 2) / 2; start >= 0; start--) sift_down(start, n - 1);
    for (int end = n - 1; end > 0;) {
        int32_t t = A[end];
        A[end] = A[0];
        A[0] = t;
        end--;
        sift_down(0, end);
    }
}

static uint32_t sort_check(void) {
    uint32_t h = 0;
    for (int i = 0; i < SORT_N; i++) {
        if (i > 0 && A[i - 1] > A[i]) return 0;
        h = h * 31u + (uint32_t)A[i];
    }
    return h;
}

static int64_t mandel_row64(int py, int w, int h, int maxit) {
    int64_t total = 0;
    double cy = -1.0 + 2.0 * (double)py / (double)h;
    for (int px = 0; px < w; px++) {
        double cx = -2.0 + 3.0 * (double)px / (double)w;
        double x = 0.0, y = 0.0;
        int i = 0;
        while (i < maxit && x * x + y * y <= 4.0) {
            double nx = x * x - y * y + cx;
            y = 2.0 * x * y + cy;
            x = nx;
            i++;
        }
        total += i;
    }
    return total;
}

static int64_t mandel64(int w, int h, int maxit) {
    int64_t total = 0;
    for (int py = 0; py < h; py++) total += mandel_row64(py, w, h, maxit);
    return total;
}

static int64_t mandel32(int w, int h, int maxit) {
    int64_t total = 0;
    for (int py = 0; py < h; py++) {
        float cy = -1.0f + 2.0f * (float)py / (float)h;
        for (int px = 0; px < w; px++) {
            float cx = -2.0f + 3.0f * (float)px / (float)w;
            float x = 0.0f, y = 0.0f;
            int i = 0;
            while (i < maxit && x * x + y * y <= 4.0f) {
                float nx = x * x - y * y + cx;
                y = 2.0f * x * y + cy;
                x = nx;
                i++;
            }
            total += i;
        }
    }
    return total;
}

static void mat_fill(void) {
    for (int i = 0; i < MAT_N; i++)
        for (int j = 0; j < MAT_N; j++) {
            MA[i * MAT_N + j] = (float)((i * j) % 7 - 3) * 0.25f;
            MB[i * MAT_N + j] = (float)((i + j) % 5 - 2) * 0.5f;
        }
}

static void matmul(void) {
    for (int i = 0; i < MAT_N; i++)
        for (int j = 0; j < MAT_N; j++) {
            float s = 0.0f;
            for (int k = 0; k < MAT_N; k++) s += MA[i * MAT_N + k] * MB[k * MAT_N + j];
            MC[i * MAT_N + j] = s;
        }
}

static int64_t mat_check(void) {
    double s = 0.0;
    for (int i = 0; i < MAT_N * MAT_N; i++) s += MC[i];
    return (int64_t)(s * 4.0);
}

#define TIMED(name, prep, work, result)                                  \
    do {                                                                 \
        int64_t t_[REPS], c_ = 0;                                        \
        for (int r = 0; r < WARMUP + REPS; r++) {                        \
            prep;                                                        \
            int64_t t0 = bp_now_us();                                    \
            work;                                                        \
            int64_t dt = bp_now_us() - t0;                               \
            if (r >= WARMUP) t_[r - WARMUP] = dt;                        \
            c_ = (result);                                               \
        }                                                                \
        emit(name, "us", t_, REPS);                                      \
        check(name, c_);                                                 \
        heap(name);                                                      \
    } while (0)

static void compute(void) {
    uint32_t c = 0;
    int64_t n = 0, t0c = 0, last = 0;
    {
        int64_t t_[REPS];
        for (int r = 0; r < WARMUP + REPS; r++) {
            t0c = bp_now_us();
            for (int i = 0; i < CLOCK_READS; i++) last = bp_now_us();
            if (r >= WARMUP) t_[r - WARMUP] = last - t0c;
        }
        emit("clock_1000", "us", t_, REPS);
        check("clock_1000", CLOCK_READS);
    }
    crc_fill();
    TIMED("crc32", (void)0, c = crc32(), c);
    TIMED("heapsort", sort_fill(), heapsort(), sort_check());
    TIMED("mandel_f64", (void)0, n = mandel64(MANDEL_W, MANDEL_H, MANDEL_IT), n);
    TIMED("mandel_f32", (void)0, n = mandel32(MANDEL_W, MANDEL_H, MANDEL_IT), n);
    mat_fill();
    TIMED("matmul_f32", (void)0, matmul(), mat_check());
}

/* ---- tasks and queues ---- */

typedef struct { int64_t seq, v; } msg_t;
typedef struct { int64_t k; } word_t;

static QueueHandle_t q_ready, q_go, q_msg, q_ping, q_pong, q_part, q_stop, q_spun;

typedef struct {
    void (*fn)(void *);
    void *arg;
    SemaphoreHandle_t done;
    TaskHandle_t task;
} thread_t;

/* A finished worker waits to be deleted by its joiner: a task that deletes
   itself is freed only when the idle task runs, which a busy program may
   not let it do for a long time. */
static void thread_entry(void *p) {
    thread_t *t = p;
    for (;;) {
        t->fn(t->arg);
        xSemaphoreGive(t->done);
        ulTaskNotifyTake(pdTRUE, portMAX_DELAY);    /* parked: the next spawn wakes it */
    }
}

/* C with the pool the MicroGoose runtime has on the ESP32s (mg_compat.c):
   a joined worker's task waits for the next spawn, two at most. Only the
   suite's own task spawns and joins. */
#define BP_PARKED 2
static thread_t *s_parked[BP_PARKED];
static int s_nparked;

/* A worker the way Goose starts one: its own task, joined by a wait. */
static thread_t *spawn(void (*fn)(void *), void *arg) {
    if (s_nparked) {
        thread_t *t = s_parked[--s_nparked];
        t->fn = fn;
        t->arg = arg;
        xTaskNotifyGive(t->task);
        return t;
    }
    thread_t *t = pvPortMalloc(sizeof *t);
    t->fn = fn;
    t->arg = arg;
    t->done = xSemaphoreCreateBinary();
    if (xTaskCreate(thread_entry, "w", bp_stack_depth(BP_WORKER_STACK_BYTES), t, bp_worker_prio(),
                    &t->task) != pdPASS) {
        out_s("@meta error cannot_create_task"); out_end();
        for (;;) vTaskDelay(portMAX_DELAY);
    }
    return t;
}

static void join(thread_t *t) {
    xSemaphoreTake(t->done, portMAX_DELAY);
    if (s_nparked < BP_PARKED) {
        s_parked[s_nparked++] = t;
        return;
    }
    vTaskDelete(t->task);
    vSemaphoreDelete(t->done);
    vPortFree(t);
}

static void put(QueueHandle_t q, const void *v) { xQueueSend(q, v, portMAX_DELAY); }
static void get(QueueHandle_t q, void *v) { xQueueReceive(q, v, portMAX_DELAY); }

static void producer(void *arg) {
    (void)arg;
    word_t ready = { bp_core_id() }, go;
    put(q_ready, &ready);
    get(q_go, &go);
    for (int64_t i = 0; i < go.k; i++) {
        msg_t m = { i, i * 3 };
        put(q_msg, &m);
    }
}

static void ponger(void *arg) {
    (void)arg;
    word_t ready = { bp_core_id() }, p;
    put(q_ready, &ready);
    for (;;) {
        get(q_ping, &p);
        if (p.k < 0) break;
        put(q_pong, &p);
    }
}

static void noop(void *arg) { (void)arg; }

typedef struct { int j, k; } part_arg_t;

static void mandel_part(void *arg) {
    part_arg_t *a = arg;
    word_t total = { 0 };
    for (int py = a->j; py < SCALE_H; py += a->k) total.k += mandel_row64(py, SCALE_W, SCALE_H, SCALE_IT);
    put(q_part, &total);
}

static void spinner(void *arg) {
    (void)arg;
    word_t n = { 0 }, s;
    for (;;) {
        n.k++;
        if (n.k % 4096 == 0 && xQueueReceive(q_stop, &s, 0)) break;
    }
    put(q_spun, &n);
}

static void queue_tput(void) {
    int64_t t[REPS], sum = 0;
    word_t ready, go = { QUEUE_MSGS };
    for (int r = 0; r < WARMUP + REPS; r++) {
        thread_t *id = spawn(producer, NULL);
        get(q_ready, &ready);
        int64_t t0 = bp_now_us();
        put(q_go, &go);
        sum = 0;
        for (int i = 0; i < QUEUE_MSGS; i++) {
            msg_t m;
            get(q_msg, &m);
            sum += m.v;
        }
        int64_t dt = bp_now_us() - t0;
        join(id);
        if (r >= WARMUP) t[r - WARMUP] = dt;
    }
    out_s("@meta queue_worker_core "); out_i(ready.k); out_s(" main_core "); out_i(bp_core_id()); out_end();
    emit("queue_2000", "us", t, REPS);
    check("queue_2000", sum);
    heap("queue_2000");
}

static int64_t s_samples[TIMER_TICKS + 16];

static void pingpong(void) {
    int n = 0;
    word_t ready, p;
    thread_t *id = spawn(ponger, NULL);
    get(q_ready, &ready);
    for (int r = 0; r < WARMUP * 10 + PING_ROUNDS * 5; r++) {
        word_t ping = { r };
        int64_t t0 = bp_now_us();
        put(q_ping, &ping);
        get(q_pong, &p);
        int64_t dt = bp_now_us() - t0;
        if (r >= WARMUP * 10 && p.k == r) s_samples[n++] = dt;
    }
    word_t quit = { -1 };
    put(q_ping, &quit);
    join(id);
    emit("pingpong", "us", s_samples, n);
    check("pingpong", n);
    heap("pingpong");
}

static void spawn_wait(void) {
    int n = 0;
    for (int r = 0; r < WARMUP + SPAWN_N; r++) {
        int64_t t0 = bp_now_us();
        join(spawn(noop, NULL));
        int64_t dt = bp_now_us() - t0;
        if (r >= WARMUP) s_samples[n++] = dt;
    }
    emit("spawn_wait", "us", s_samples, n);
    check("spawn_wait", n);
    heap("spawn_wait");
}

static void scaling(void) {
    static const int ks[] = { 1, 2, 4 };
    for (unsigned w = 0; w < 3; w++) {
        int k = ks[w];
        int64_t t[REPS], total = 0;
        for (int r = 0; r < WARMUP + REPS; r++) {
            part_arg_t args[4];
            thread_t *ids[4];
            int64_t t0 = bp_now_us();
            for (int j = 0; j < k; j++) { args[j] = (part_arg_t){ j, k }; ids[j] = spawn(mandel_part, &args[j]); }
            total = 0;
            for (int j = 0; j < k; j++) { word_t p; get(q_part, &p); total += p.k; }
            for (int j = 0; j < k; j++) join(ids[j]);
            int64_t dt = bp_now_us() - t0;
            if (r >= WARMUP) t[r - WARMUP] = dt;
        }
        char name[16] = "scale_?w";
        name[6] = (char)('0' + k);
        emit(name, "us", t, REPS);
        check(name, total);
        heap(name);
    }
    int64_t serial = 0;
    TIMED("scale_main", (void)0, serial = mandel64(SCALE_W, SCALE_H, SCALE_IT), serial);
}

/* `count` stamped events after 10 not counted, each taken with `wait`: the
   time between stamps, and from each stamp to the task having it. */
static void stamps_run(const char *name, int count, int (*wait)(int64_t *, uint32_t)) {
    static int64_t gaps[TIMER_TICKS > PIN_EDGES ? TIMER_TICKS : PIN_EDGES];
    static int64_t wake[TIMER_TICKS > PIN_EDGES ? TIMER_TICKS : PIN_EDGES];
    int ng = 0, nw = 0;
    int64_t missed = 0, last = -1;
    for (int i = 0; i < count + 10; i++) {
        int64_t at;
        int got = wait(&at, 100);
        int64_t now = bp_now_us();
        if (!got) { missed++; continue; }
        if (i >= 10) {
            wake[nw++] = now - at;
            if (last >= 0) gaps[ng++] = at - last;
        }
        last = at;
    }
    char gn[32], wn[32];
    size_t l = strlen(name);
    memcpy(gn, name, l); memcpy(gn + l, "_gap", 5);
    memcpy(wn, name, l); memcpy(wn + l, "_wake", 6);
    emit(gn, "us", gaps, ng);
    emit(wn, "us", wake, nw);
    check(name, missed);
}

/* BENCH_BUSY spinners, started and stopped around a "with a busy worker" run. */
static thread_t *s_spinners[4];
static void busy_start(void) {
    for (int k = 0; k < BENCH_BUSY; k++) s_spinners[k] = spawn(spinner, NULL);
}
static void busy_stop(void) {
    word_t stop = { 0 }, spun;
    for (int k = 0; k < BENCH_BUSY; k++) put(q_stop, &stop);
    for (int k = 0; k < BENCH_BUSY; k++) get(q_spun, &spun);
    for (int k = 0; k < BENCH_BUSY; k++) join(s_spinners[k]);
}

static void timer_run(const char *name) {
    bp_timer_start(TIMER_US);
    stamps_run(name, TIMER_TICKS, bp_timer_wait);
    bp_timer_stop();
}

static void timers(void) {
    timer_run("timer_idle");
    heap("timer_idle");
    busy_start();
    timer_run("timer_busy");
    busy_stop();
    heap("timer_busy");
}

/* A pin's rising edges: a PWM wave the pin puts out and watches itself.
   Its period (1,003 us) doesn't divide the scheduler's 1 ms tick. */
static void pin_run(const char *name) {
    bp_pin_watch(1);
    stamps_run(name, PIN_EDGES, bp_pin_wait);
    bp_pin_watch(0);
}

static void pins(void) {
    if (!bp_pin_wave(PIN_HZ)) return;
    pin_run("pin_idle");
    heap("pin_idle");
    busy_start();
    pin_run("pin_busy");
    busy_stop();
    bp_pin_wave(0);
    heap("pin_busy");
}

/* BENCH_ONLY <group> builds a suite of that group alone (bench/run.py --only). */
#define BENCH_STR2(x) #x
#define BENCH_STR(x) BENCH_STR2(x)
#ifdef BENCH_ONLY
static const char k_only[] = BENCH_STR(BENCH_ONLY);
#else
static const char k_only[] = "";
#endif
static int group(const char *name) { return !k_only[0] || !strcmp(k_only, name); }

void bench_main(void) {
    q_ready = xQueueCreate(4, sizeof(word_t));
    q_go = xQueueCreate(1, sizeof(word_t));
    q_msg = xQueueCreate(QUEUE_MSGS, sizeof(msg_t));
    q_ping = xQueueCreate(4, sizeof(word_t));
    q_pong = xQueueCreate(4, sizeof(word_t));
    q_part = xQueueCreate(4, sizeof(word_t));
    q_stop = xQueueCreate(4, sizeof(word_t));
    q_spun = xQueueCreate(4, sizeof(word_t));
    out_s("@meta impl c"); out_end();
    meta("cpu_mhz", bp_cpu_mhz());
    meta("main_core", bp_core_id());
    meta("hardware_threads", bp_hardware_threads());
    out_s("@meta only "); out_s(k_only); out_end();
    out_s("@meta prio_up "); out_i(BENCH_PRIO_UP); out_s(" busy "); out_i(BENCH_BUSY); out_end();
    if (BENCH_PRIO_UP) vTaskPrioritySet(NULL, uxTaskPriorityGet(NULL) + BENCH_PRIO_UP);
    heap("start");
    if (group("compute")) compute();
    if (group("threads")) { queue_tput(); pingpong(); spawn_wait(); }
    if (group("scaling")) scaling();
    if (group("timers") || group("events")) timers();
    if (group("pins") || group("events")) pins();
    out_s("@done"); out_end();
}
