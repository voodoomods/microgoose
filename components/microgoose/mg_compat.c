// SPDX-License-Identifier: Apache-2.0
// Copyright 2026 VoodooMods
/* MicroGoose: the POSIX the Goose runtime expects, on ESP-IDF/FreeRTOS.

   Data stacks. On a desktop the runtime reserves GS_STACK_RESERVE bytes of
   address space per data stack with mmap and makes the GS_STACK_GAP bytes
   behind it PROT_NONE, so runaway growth faults. The generated code relies
   on that: a push is an unchecked bump-pointer write.

   The ESP32-S3 has no page protection over internal SRAM, so here:
     - mmap allocates only the usable part (plus a small guard zone) from the
       heap, internal RAM or PSRAM per CONFIG_MICROGOOSE_STACKS_IN_PSRAM;
     - mprotect(PROT_NONE) on the gap arms the guard zone: it is filled with a
       canary and, while free hardware watchpoints last, covered by one, so
       the first write past the end of a data stack traps immediately;
     - mg_check_guards() re-verifies every canary (called periodically and
       when a program ends), catching overflows the watchpoints didn't cover.

   A program built with --stack-report has each data stack filled with a
   pattern when it is reserved, so how far it was written can be read back:
   mg_stack_report_print() prints that, and each native stack's fullest.
*/
#include <errno.h>
#include <pthread.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <sys/mman.h>
#include <dlfcn.h>
#include <signal.h>

#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "freertos/semphr.h"
#include "esp_heap_caps.h"
#include "esp_cpu.h"
#include "esp_rom_sys.h"
#include "sdkconfig.h"

#include "microgoose.h"

#define MG_GUARD_BYTES 64           /* watchpoint granule: 64-byte aligned */
#define MG_CANARY 0xA5u
#define MG_MAX_GUARDS 32
#define MG_NUM_WATCHPOINTS 2        /* SOC_CPU_WATCHPOINTS_NUM on the S3 */

typedef struct {
    uint8_t *base;     /* what heap_caps_malloc returned */
    uint8_t *guard;    /* MG_GUARD_BYTES of canary right after the usable part */
    size_t usable;
    int wp;            /* watchpoint number, or -1 */
    int core;
    TaskHandle_t owner;    /* the task that reserved it: the main program's, or a worker's */
    uint8_t aligned;       /* an aligned allocation of its own, not a block (mg_block) */
} mg_guard_t;

static mg_guard_t s_guards[MG_MAX_GUARDS];
static int s_nguards;
static uint8_t s_wp_used[2][MG_NUM_WATCHPOINTS];
static portMUX_TYPE s_lock = portMUX_INITIALIZER_UNLOCKED;
static size_t s_bytes_reserved;

/* Internal SRAM is fast; PSRAM is large. Data stacks go to internal RAM while
   that leaves room for everything else that allocates there, then spill to
   PSRAM. How much room depends on what the alternative is:
     - With PSRAM, MG_INTERNAL_KEEP. A stack kept out of internal RAM still
       gets memory, only slower memory. A worker's is kept out too unless
       the keep is left in one piece (mg_alloc_internal).
     - With WiFi (a networked program), MG_INTERNAL_KEEP too, PSRAM or not:
       WiFi and its servers allocate as they run, whatever the program does.
     - With neither (a WROOM-32 running a program without networking), the
       alternative is to refuse the stack, which ends the program, and
       64 KB held back was a third of the RAM the program starts with: the
       benchmark suite's second worker was refused with 130 KB free. Nothing
       but the program's own calls allocates then, and the largest thing one
       call of the port's takes is a UART's 2.5 KB
       (tests/stress/heap_needs.goose). MG_INTERNAL_FLOOR is kept for those. */
#define MG_INTERNAL_KEEP (64 * 1024)
#define MG_INTERNAL_FLOOR (8 * 1024)

#if CONFIG_SPIRAM
static int8_t s_has_psram = -1;     /* not yet known; any task may settle it */
static int mg_has_psram(void) {
    if (s_has_psram < 0) s_has_psram = heap_caps_get_total_size(MALLOC_CAP_SPIRAM) > 0;
    return s_has_psram;
}
#else
static int mg_has_psram(void) { return 0; }
#endif

static uint8_t s_wifi;      /* a networked program: mg_cfg_boot says so before WiFi starts */

void mg_heap_for_wifi(void) { s_wifi = 1; }

static size_t mg_internal_keep(void) {
    return mg_has_psram() || s_wifi ? MG_INTERNAL_KEEP : MG_INTERNAL_FLOOR;
}

/* A pool set aside at boot, before WiFi and its servers take (and split up)
   the internal RAM: a networked program's main data stacks come from it. */
static uint8_t *s_pool;
static size_t s_pool_size, s_pool_used;

void mg_stack_pool_reserve(size_t bytes) {
    if (s_pool || !bytes) return;
    s_pool = heap_caps_aligned_alloc(MG_GUARD_BYTES, bytes, MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT);
    s_pool_size = s_pool ? bytes : 0;
}

static int in_pool(const void *p) {
    return s_pool && (const uint8_t *)p >= s_pool && (const uint8_t *)p < s_pool + s_pool_size;
}

/* ---- the stack report (microgoose --stack-report) ---------------------------
   The program's C says whether it was built with the option. With it, a
   data stack costs a fill when it is reserved and a read when it is
   released, and a worker's native stack a read when the worker ends (as
   long as the part it never used: about 250 us for 16 KB), so it is off
   unless asked for. Native stacks need no fill: FreeRTOS fills each task's
   stack when it creates it. Without the option the report has the main
   program's native stack alone. */
#define MG_FILL 0xC3u
/* A native stack's use is where its untouched bytes begin, and a call's
   frame doesn't touch every byte it takes: a stack read as nearly full may
   have been run past. A 2 KB worker that needed 2.8 KB read as 1,908 of
   2,048 and didn't crash. So a reading this close to the size says so. */
#define MG_NATIVE_NEAR 256
#define MG_NATIVE_NEAR_SAYS " (too close to tell: it may have run past the end)"
extern const unsigned char mg_stack_report_on;
extern const unsigned long long mg_worker_stack;      /* --worker-stack, or 0 */
static TaskHandle_t s_main_task;
static uint32_t s_wrk_started, s_wrk_ended;
static uint32_t s_wrk_data_max, s_wrk_data_size, s_wrk_native_max;

void mg_stack_report_main(void *task) { s_main_task = (TaskHandle_t)task; }

static uint32_t mg_native_size(int worker) {
    if (!worker) return CONFIG_MICROGOOSE_TASK_STACK;
    return mg_worker_stack ? (uint32_t)mg_worker_stack : CONFIG_PTHREAD_TASK_STACK_SIZE_DEFAULT;
}

/* How far a data stack was written: it grows up from its base. */
static uint32_t mg_data_written(const uint8_t *base, size_t usable) {
    size_t n = usable;
    while (n && base[n - 1] == MG_FILL) n--;
    return (uint32_t)n;
}

/* A worker's data stack as it is released, on the worker's own thread. */
static void mg_report_release(const mg_guard_t *g) {
    if (!mg_stack_report_on || g->owner == s_main_task) return;
    uint32_t written = mg_data_written(g->base, g->usable);
    taskENTER_CRITICAL(&s_lock);
    if (written > s_wrk_data_max) s_wrk_data_max = written;
    if (g->usable > s_wrk_data_size) s_wrk_data_size = (uint32_t)g->usable;
    taskEXIT_CRITICAL(&s_lock);
}

/* A worker's native stack as the worker ends. Not every worker has a data
   stack to release, so with the report on a worker's thread starts in
   mg_worker_entry (below), and comes back there when its own function
   returns. */
static void mg_report_native(void) {
    uint32_t left = (uint32_t)uxTaskGetStackHighWaterMark(NULL);
    uint32_t size = mg_native_size(1), used = left < size ? size - left : size;
    taskENTER_CRITICAL(&s_lock);
    if (used > s_wrk_native_max) s_wrk_native_max = used;
    s_wrk_ended++;
    taskEXIT_CRITICAL(&s_lock);
}

/* ---- a finished worker's native stack, freed as it ends ---------------------
   The runtime starts each worker as a detached pthread (mg_worker_create:
   on a board with PSRAM the thread may park for the next worker when its
   own is done, and ends when it doesn't), and a detached pthread on
   ESP-IDF deletes its own task when it ends. A task can't free the stack
   it is running on, so FreeRTOS leaves its stack and control block to an
   idle task, and an idle task runs only when its core has nothing else to
   do. While other workers keep both cores busy, a finished worker's 16 KB
   stays taken. On the WROVER-E that stopped the suite at scale_4w in every
   boot: its fourth spawn found a worker of the round before still holding
   one of the four places a 16 KB stack fits, with both idle tasks ready
   and not running (docs/benchmarks/optimizations.md, section 16). Waiting
   ticks didn't help: the three running workers kept the cores.

   So a thread the runtime asks for detached is created joinable. When its
   function returns (a pool thread's, mg_pool_thread, only as the thread
   ends: never while it is parked), it puts itself on s_ended, takes the
   reaper's priority and wakes the reaper, a task above any priority the
   program's own tasks take (mg_task_priority in mg_hal.c: 5 to 8), so busy
   workers can't hold it off. pthread_exit then suspends the thread. Once
   it is on neither core, the reaper joins it, and pthread_join deletes a
   task that runs nowhere, which frees its stack and control block there
   and then. Joined while it still ran on the other core, it would be left
   to an idle task like a detached one; at the reaper's priority it gets
   from waking the reaper to suspended in microseconds, on its own core,
   while the reaper waits on the other. A spawn, a data stack or a worker's
   globals that finds no room joins the stopped ones itself before it
   waits (mg_reap). A thread that ends through pthread_exit is put on the
   list there (__wrap_pthread_exit).

   Only on a board with PSRAM, where the threads park (mg_worker_create)
   and the internal RAM left holds few native stacks: the WROVER-E's four.
   On the WROOM-32, which has neither, every spawn starts a thread that
   ends, and joining each one at priority 9 put its end on the program's
   path: the suite's spawn_wait took 234 us against 157, fault_contained
   561 against 242, and low_heap was refused a data stack taking its
   workers again, which it isn't on main. A reaper at priority 1, joining
   when a core had nothing else to do, cost less there, but with it the
   WROVER-E's scale_4w stopped again. So on a board without PSRAM a
   detached thread deletes itself as before, and a refused allocation
   waits ticks for an idle task (MG_REFUSE_RETRIES). */
#define MG_REAPER_PRIO (CONFIG_PTHREAD_TASK_PRIO_DEFAULT + 4)
#define MG_REAPER_STACK 2048
#define MG_REAPER_SPIN_US 200   /* waiting on a worker still on a core, before a tick */

typedef struct mg_worker {
    void *(*fn)(void *);
    void *arg;
    pthread_t self;
    TaskHandle_t task;
    struct mg_worker *next;
    uint8_t reap;           /* joinable, for the reaper to join */
    uint8_t report;         /* counted by the stack report */
} mg_worker_t;

static mg_worker_t *volatile s_ended;     /* ended, not yet joined: changed under s_lock */
static TaskHandle_t volatile s_reaper;
static volatile int8_t s_reaper_state;    /* 0 not yet, 1 starting, 2 running, -1 refused */
static __thread mg_worker_t *t_worker;    /* this thread's record, while it runs */

/* Joins every worker on s_ended that pthread_exit has suspended and that
   runs on neither core (eTaskGetState says eRunning while a task is either
   core's current one), and returns how many. The rest stay on the list;
   *on_core, if given, says whether one of them is still running. */
static unsigned mg_reap(int *on_core) {
    taskENTER_CRITICAL(&s_lock);
    mg_worker_t *w = s_ended;
    s_ended = NULL;
    taskEXIT_CRITICAL(&s_lock);
    unsigned n = 0;
    while (w) {
        mg_worker_t *next = w->next;
        eTaskState st = eTaskGetState(w->task);
        if (st == eSuspended) {
            pthread_join(w->self, NULL);
            free(w);
            n++;
        } else {
            if (st == eRunning && on_core) *on_core = 1;
            taskENTER_CRITICAL(&s_lock);
            w->next = s_ended;
            s_ended = w;
            taskEXIT_CRITICAL(&s_lock);
        }
        w = next;
    }
    return n;
}

static void mg_reaper(void *arg) {
    (void)arg;
    for (;;) {
        ulTaskNotifyTake(pdTRUE, portMAX_DELAY);
        unsigned spun = 0;
        for (;;) {
            int on_core = 0;
            mg_reap(&on_core);
            if (!s_ended) break;
            /* One still ending on the other core takes microseconds; one held
               off by a task above it, or by this one on this core, gets a tick. */
            if (on_core && spun++ < MG_REAPER_SPIN_US) {
                esp_rom_delay_us(1);
            } else {
                vTaskDelay(1);
                spun = 0;
            }
        }
    }
}

/* Started by the first spawn that needs it, so a program without workers
   doesn't pay for its stack. */
static int mg_reaper_ready(void) {
    if (s_reaper_state == 2) return 1;
    int start = 0;
    taskENTER_CRITICAL(&s_lock);
    if (s_reaper_state == 0) {
        s_reaper_state = 1;
        start = 1;
    }
    taskEXIT_CRITICAL(&s_lock);
    if (!start) return 0;           /* refused, or another task is starting it: detached as before */
    TaskHandle_t h = NULL;
    int ok = xTaskCreatePinnedToCore(mg_reaper, "mg_reaper", MG_REAPER_STACK, NULL, MG_REAPER_PRIO, &h,
                                     tskNO_AFFINITY) == pdPASS;
    s_reaper = h;
    s_reaper_state = ok ? 2 : -1;
    return ok;
}

static void mg_worker_ended(mg_worker_t *w) {
    t_worker = NULL;
    if (w->report) mg_report_native();
    if (!w->reap) {
        free(w);
        return;
    }
    w->self = pthread_self();
    w->task = xTaskGetCurrentTaskHandle();
    /* At the reaper's priority, waking it doesn't take this core from this
       worker: it runs on the other one, while this one goes on to stop. */
    vTaskPrioritySet(NULL, MG_REAPER_PRIO);
    taskENTER_CRITICAL(&s_lock);
    w->next = s_ended;
    s_ended = w;
    taskEXIT_CRITICAL(&s_lock);
    xTaskNotifyGive(s_reaper);
}

static void *mg_worker_entry(void *p) {
    mg_worker_t *w = (mg_worker_t *)p;
    t_worker = w;
    void *r = w->fn(w->arg);
    mg_worker_ended(w);
    return r;
}

void __real_pthread_exit(void *value) __attribute__((noreturn));
void __wrap_pthread_exit(void *value) {
    if (t_worker) mg_worker_ended(t_worker);
    __real_pthread_exit(value);
}

void mg_stack_report_print(void) {
    if (!s_main_task) return;
    uint32_t msize = mg_native_size(0), mleft = (uint32_t)uxTaskGetStackHighWaterMark(s_main_task);
    printf("[microgoose] stack report: bytes used, of bytes reserved\n");
    printf("[microgoose]   main: native stack %u of %u", (unsigned)(msize - mleft), (unsigned)msize);
    if (mleft < MG_NATIVE_NEAR) fputs(MG_NATIVE_NEAR_SAYS, stdout);
    taskENTER_CRITICAL(&s_lock);
    uint32_t started = s_wrk_started, ended = s_wrk_ended, native = s_wrk_native_max;
    uint32_t data = s_wrk_data_max, dsize = s_wrk_data_size;
    taskEXIT_CRITICAL(&s_lock);
    if (mg_stack_report_on) {
        /* The main program's data stacks last as long as it does, so each is
           read outside the lock: the k-th of its entries is found again
           each time, with no copy of the table to keep. A worker's are
           counted when it releases them. */
        uint32_t size = 0;
        printf("; data stacks");
        for (int k = 0;; k++) {
            const uint8_t *base = NULL;
            size_t usable = 0;
            taskENTER_CRITICAL(&s_lock);
            for (int i = 0, seen = 0; i < s_nguards; i++) {
                if (s_guards[i].owner != s_main_task || seen++ != k) continue;
                base = s_guards[i].base;
                usable = s_guards[i].usable;
                break;
            }
            taskEXIT_CRITICAL(&s_lock);
            if (!base) break;
            printf(" %u", (unsigned)mg_data_written(base, usable));
            if (usable > size) size = (uint32_t)usable;
        }
        printf(" of %u each\n", (unsigned)size);
    } else {
        printf("\n");
    }
    if (started) {
        printf("[microgoose]   workers: %u started", (unsigned)started);
        if (ended) {
            printf("; in those that ended, native stack at most %u of %u", (unsigned)native,
                   (unsigned)mg_native_size(1));
            if (native + MG_NATIVE_NEAR > mg_native_size(1)) fputs(MG_NATIVE_NEAR_SAYS, stdout);
            if (mg_stack_report_on && dsize)
                printf(", a data stack at most %u of %u", (unsigned)data, (unsigned)dsize);
        }
        printf("\n");
    }
    if (!mg_stack_report_on)
        printf("[microgoose]   workers and data stacks aren't measured: build with --stack-report\n");
    fflush(stdout);
}

/* A worker's data stack: a block whose hole can hold the next data stack
   of its size.

   An aligned allocation asks ESP-IDF's heap (TLSF) for the size plus the
   alignment and a block header, then gives the extra back. The hole it
   leaves is the size alone, and the same call doesn't fit it. And the heap
   looks for a free block in the size class at or above the request's:
   above 256 bytes there are 32 classes to each power of two, and a plain
   allocation is given a block of the class's size. A 4 KB data stack
   (4,160 bytes, aligned to 64) left a hole that the next 4 KB data stack
   couldn't take. With the heap nearly full that ended the program: 13 to
   19 workers on a WROOM, all ended and taken again at once, were refused
   their data stacks with 14 to 29 KB free in holes of that size
   (tests/stress/low_heap.goose, built with --worker-stack).

   So a worker's stack is a plain block, with the stack placed at a 64-byte
   boundary inside it and the block's own address in the word below the
   stack, where munmap finds it. The heap gives it the class's size: 192
   bytes more than the aligned call kept for a 4 KB stack, 448 for a 16 KB
   one. The main program's stacks last as long as it does and leave no
   hole to fill, so they stay aligned allocations (mmap), which take only
   what they need. */
#define MG_RAW_BYTES (MG_GUARD_BYTES + sizeof(void *))    /* room to align, and for that word */
static size_t mg_block_size(size_t want) {
    size_t n = want + MG_RAW_BYTES, step = 1;
    while ((step << 6) <= n) step <<= 1;        /* a 32nd of the power of two at or below n */
    return (n + step - 1) & ~(step - 1);
}
static uint8_t *mg_block(size_t want, uint32_t caps) {
    uint8_t *raw = heap_caps_malloc(want + MG_RAW_BYTES, caps);
    if (!raw) return NULL;
    uint8_t *p = (uint8_t *)(((uintptr_t)raw + sizeof(void *) + MG_GUARD_BYTES - 1)
                             & ~(uintptr_t)(MG_GUARD_BYTES - 1));
    ((void **)p)[-1] = raw;
    return p;
}
static void mg_block_free(void *p) { heap_caps_free(((void **)p)[-1]); }

/* `plain`: a block as above, for a stack that will be released while the
   program runs: a worker's. With PSRAM it takes internal RAM only from a
   block that holds it and the MG_INTERNAL_KEEP beside it, so that what is
   kept stays in one piece. A worker's native stack has to be in internal
   RAM, in one piece of 16 KB, and the keep in small pieces doesn't hold
   one. On the WROVER-E, once finished workers' stacks were freed as they
   ended (the reaper, above), the next workers' data stacks took their
   places, and a spawn found no room for its native stack with 59 KB of
   internal RAM free, none of it in a piece over 15 KB
   (tests/stress/low_heap.goose). Without PSRAM the alternative is to
   refuse the stack, so the free total decides there, as before. */
static uint8_t *mg_alloc_internal(size_t want, int plain) {
#if !CONFIG_MICROGOOSE_STACKS_IN_PSRAM
    if (plain) {
        size_t need = mg_block_size(want) + mg_internal_keep();
        if (heap_caps_get_free_size(MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT) >= need &&
            (!mg_has_psram() ||
             heap_caps_get_largest_free_block(MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT) >= need))
            return mg_block(want, MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT);
        return NULL;
    }
    if (heap_caps_get_largest_free_block(MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT) >= want &&
        heap_caps_get_free_size(MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT) >= want + mg_internal_keep())
        return heap_caps_aligned_alloc(MG_GUARD_BYTES, want, MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT);
#endif
    (void)want; (void)plain;
    return NULL;
}

/* Ticks to wait for finished workers' memory before a data stack, a
   worker's native stack or its globals are refused. */
#define MG_REFUSE_RETRIES 5
static volatile unsigned s_stack_waits;
static void mg_unpark_all(void);

/* The part of the program's globals a worker uses (mg_prefix.h): calloc
   puts a block over CONFIG_SPIRAM_MALLOC_ALWAYSINTERNAL (16 KB) in PSRAM,
   where zeroing 37 KB takes 1.1 ms on the S3, against 0.05 ms in internal
   RAM (tests/stress/spawn_costs.goose). So internal RAM first, on the data
   stacks' terms: while it leaves MG_INTERNAL_KEEP. A thread entry reserves
   its data stacks before its globals, so a worker's own stacks come first.
   Without PSRAM (the WROOM's build has CONFIG_SPIRAM but finds none),
   calloc is internal RAM already, and it's left to choose as before. If
   it is refused, it waits as a data stack does (mg_alloc). */
void *mg_globals_alloc(size_t n) {
#if CONFIG_SPIRAM && !CONFIG_MICROGOOSE_STACKS_IN_PSRAM
    if (mg_has_psram() &&
        heap_caps_get_free_size(MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT) >= n + MG_INTERNAL_KEEP) {
        void *p = heap_caps_calloc(1, n, MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT);
        if (p) return p;
    }
#endif
    void *p = calloc(1, n);
    if (p || xTaskGetSchedulerState() != taskSCHEDULER_RUNNING) return p;
    /* Refused: parked threads, and finished ones not yet freed, may hold
       what it needs. The data stacks' wait, below. */
    s_stack_waits++;
    mg_unpark_all();
    if (mg_reap(NULL)) p = calloc(1, n);
    for (int i = 0; i < MG_REFUSE_RETRIES && !p; i++) {
        vTaskDelay(1);
        mg_reap(NULL);
        p = calloc(1, n);
    }
    return p;
}

unsigned mg_stack_waits(void) { return s_stack_waits; }

/* ---- parked workers ----------------------------------------------------------
   Each thread_spawn used to create a pthread, which ended with its worker:
   pthread_create took 76 to 92 us of a spawn before the worker ran
   (docs/benchmarks/optimizations.md, section 4). Now a worker's thread that
   has finished parks, while fewer than MG_PARKED are parked, and the next
   spawn that asks for a native stack of its size hands it the new worker
   and wakes it (mg_worker_create, which the runtime calls in place of
   pthread_create: core.py's worker_pool).

   A parked thread keeps its native stack and its task, about 16.5 KB of
   internal RAM with the default stack, so free_heap() reads that much lower
   while it waits. So a thread parks only while MG_PARK_ROOM of internal RAM
   stays free, and ends after MG_PARK_MS with no spawn to take it: a
   program's memory is back within a second of its last spawn. A data stack,
   a native stack or a worker's globals that can't be had sends the parked
   threads away first (mg_unpark_all), and the reaper frees their stacks as
   they end, as it does any finished thread's.

   Only a board with PSRAM parks. Without it (the WROOM-32), a data stack
   and every native stack come from the same internal RAM a parked thread
   holds, and holding it changed how the heap was packed: with the pool,
   tests/stress/low_heap.goose was refused a data stack, and 2 boots of 5 of
   the benchmark suite were refused scale_4w's threads, where main got
   through every round and every boot (docs/benchmarks/optimizations.md,
   section 15).

   Everything the Goose runtime keeps per thread is set as a worker starts
   or given back as it ends: its data stacks, its globals, its id. core.py
   stops the build if the runtime keeps something per thread that isn't on
   the list it checked (worker_pool), and sets a program's own thread-locals
   back at each worker's entry (fresh_thread_locals), so a parked thread
   starts the next worker as a new thread would. Its priority, which
   task_priority() may have changed, goes back to pthread's default before
   it parks.

   A build with --stack-report doesn't park: the report reads a worker's
   native stack as its thread ends. */
#define MG_PARKED 2
#define MG_PARK_ROOM (32 * 1024)    /* internal RAM left free for a thread to park */
#define MG_PARK_MS 1000             /* how long a parked thread waits for a spawn */
typedef struct {
    TaskHandle_t task;              /* parked here, or NULL: the slot is free */
    pthread_t self;
    size_t stack;                   /* its native stack's size */
    void *(*fn)(void *);            /* the worker it is given */
    void *arg;
    uint8_t given, retire;
    SemaphoreHandle_t go;
    StaticSemaphore_t go_buf;
} mg_park_t;
static mg_park_t s_park[MG_PARKED];
static portMUX_TYPE s_park_lock = portMUX_INITIALIZER_UNLOCKED;

__attribute__((constructor)) static void mg_park_init(void) {
    for (int i = 0; i < MG_PARKED; i++)
        s_park[i].go = xSemaphoreCreateBinaryStatic(&s_park[i].go_buf);
}
static volatile unsigned s_parked_runs;    /* workers run on a parked thread */

unsigned mg_parked_runs(void) { return s_parked_runs; }

/* What a pool thread is created with: its first worker, and its stack's size. */
typedef struct { void *(*fn)(void *); void *arg; size_t stack; } mg_job_t;

static void *mg_pool_thread(void *p) {
    mg_job_t job = *(mg_job_t *)p;
    free(p);
    /* Read once, here: pthread_self() takes pthread's own lock, a mutex, and
       newlib aborts a mutex take inside a critical section that finds it
       held ("Tried to block on mutex from ISR"). Read as the thread parked,
       under s_park_lock, it aborted whenever another task held that lock
       (creating, joining or ending a pthread) at that moment: in every run
       of tests/stress/spawn_costs.goose on the WROVER-E once the reaper
       (above) changed when those happen. */
    pthread_t self = pthread_self();
    for (;;) {
        job.fn(job.arg);
        vTaskPrioritySet(NULL, CONFIG_PTHREAD_TASK_PRIO_DEFAULT);
        if (heap_caps_get_free_size(MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT) < MG_PARK_ROOM)
            return NULL;                    /* memory is short: this one ends */
        mg_park_t *k = NULL;
        taskENTER_CRITICAL(&s_park_lock);
        for (int i = 0; i < MG_PARKED && !k; i++)
            if (!s_park[i].task) k = &s_park[i];
        if (k) {
            k->task = xTaskGetCurrentTaskHandle();
            k->self = self;
            k->stack = job.stack;
            k->given = k->retire = 0;
        }
        taskEXIT_CRITICAL(&s_park_lock);
        if (!k) return NULL;                /* enough are parked: this one ends */
        if (xSemaphoreTake(k->go, pdMS_TO_TICKS(MG_PARK_MS)) != pdTRUE) {
            taskENTER_CRITICAL(&s_park_lock);
            int taken = k->given || k->retire;
            if (!taken) k->task = NULL;
            taskEXIT_CRITICAL(&s_park_lock);
            if (!taken) return NULL;        /* no spawn came: this one ends */
            xSemaphoreTake(k->go, portMAX_DELAY);   /* given as it timed out */
        }
        taskENTER_CRITICAL(&s_park_lock);
        int given = k->given;
        job.fn = k->fn;
        job.arg = k->arg;
        k->task = NULL;
        taskEXIT_CRITICAL(&s_park_lock);
        if (!given) return NULL;            /* sent away */
    }
}

/* Sends the parked threads away, so that their stacks can be freed: by the
   reaper, as each one ends, as for any thread that has ended. */
static void mg_unpark_all(void) {
    SemaphoreHandle_t go[MG_PARKED];
    int n = 0;
    taskENTER_CRITICAL(&s_park_lock);
    for (int i = 0; i < MG_PARKED; i++)
        if (s_park[i].task && !s_park[i].given && !s_park[i].retire) {
            s_park[i].retire = 1;
            go[n++] = s_park[i].go;
        }
    taskEXIT_CRITICAL(&s_park_lock);
    while (n) xSemaphoreGive(go[--n]);
}

int mg_worker_create(pthread_t *t, const pthread_attr_t *attr, void *(*fn)(void *), void *arg) {
    if (mg_stack_report_on || !mg_has_psram()) return pthread_create(t, attr, fn, arg);
    size_t want = 0;
    if (pthread_attr_getstacksize(attr, &want)) return EINVAL;
    mg_park_t *k = NULL;
    taskENTER_CRITICAL(&s_park_lock);
    for (int i = 0; i < MG_PARKED && !k; i++)
        if (s_park[i].task && !s_park[i].given && !s_park[i].retire && s_park[i].stack == want)
            k = &s_park[i];
    if (k) {
        k->fn = fn;
        k->arg = arg;
        k->given = 1;
        *t = k->self;
        s_parked_runs++;
        if (s_main_task) s_wrk_started++;
    }
    taskEXIT_CRITICAL(&s_park_lock);
    if (k) {
        xSemaphoreGive(k->go);
        return 0;
    }
    mg_job_t *j = malloc(sizeof *j);
    if (!j) return ENOMEM;
    *j = (mg_job_t){ fn, arg, want };
    int r = pthread_create(t, attr, mg_pool_thread, j);
    if (r) free(j);
    return r;
}

static uint8_t *mg_alloc(size_t want, int plain) {
    size_t rounded = (want + MG_GUARD_BYTES - 1) & ~(size_t)(MG_GUARD_BYTES - 1);
    if (s_pool && s_pool_used + rounded <= s_pool_size) {
        uint8_t *p = s_pool + s_pool_used;
        s_pool_used += rounded;
        return p;
    }
    uint8_t *p = mg_alloc_internal(want, plain);
    if (p) return p;
#if CONFIG_SPIRAM
    p = plain ? mg_block(want, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT)
              : heap_caps_aligned_alloc(MG_GUARD_BYTES, want, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (p) return p;
#endif
    /* Refused, and a refused data stack ends the program. The workers that
       have just finished may still hold their native stacks: thread_wait
       returns once a worker is done, before its thread has ended. So join
       the ones that have stopped and the reaper hasn't reached yet, then
       wait a tick at a time for the rest (one still stopping, or a
       detached thread, which only an idle task frees). */
    if (xTaskGetSchedulerState() != taskSCHEDULER_RUNNING) return NULL;
    s_stack_waits++;
    mg_unpark_all();
    if (mg_reap(NULL)) p = mg_alloc_internal(want, plain);
    for (int i = 0; i < MG_REFUSE_RETRIES && !p; i++) {
        vTaskDelay(1);
        mg_reap(NULL);
        p = mg_alloc_internal(want, plain);
    }
    return p;
}

/* A worker's native stack gets the same wait. While 64 KB was held back,
   its data stack was the first thing a spawn on a full board couldn't
   have, and the wait above freed the finished workers' native stacks in
   time for both. With MG_INTERNAL_FLOOR a spawn can run out at its native
   stack first: with 4 KB worker stacks, in one boot of ten, the suite's
   scale_4w found no block for one while a worker that had just ended
   still held its own. The firmware links with --wrap=pthread_create and
   --wrap=pthread_exit (CMakeLists.txt), so every pthread_create in the
   image comes through here: with PSRAM a detached one is made joinable for
   the reaper, and the program's threads get the stack report's start. Only
   one that fails for lack of memory joins and waits. */
int __real_pthread_create(pthread_t *t, const pthread_attr_t *attr, void *(*fn)(void *), void *arg);

#define MG_REFUSED(r) ((r) == EAGAIN || (r) == ENOMEM)

int __wrap_pthread_create(pthread_t *t, const pthread_attr_t *attr, void *(*fn)(void *), void *arg) {
    int detach = PTHREAD_CREATE_JOINABLE;
    if (attr) pthread_attr_getdetachstate(attr, &detach);
    int reap = detach == PTHREAD_CREATE_DETACHED && mg_has_psram() && mg_reaper_ready();
    int report = mg_stack_report_on && s_main_task;    /* the program's threads */
    pthread_attr_t joinable;
    mg_worker_t *w = NULL;
    if (reap || report) {
        w = malloc(sizeof *w);
        if (w) {
            *w = (mg_worker_t){ .fn = fn, .arg = arg, .reap = (uint8_t)reap, .report = (uint8_t)report };
            fn = mg_worker_entry;
            arg = w;
            if (reap) {
                joinable = *attr;
                pthread_attr_setdetachstate(&joinable, PTHREAD_CREATE_JOINABLE);
                attr = &joinable;
            }
        }
    }
    int r = __real_pthread_create(t, attr, fn, arg);
    if (MG_REFUSED(r) && xTaskGetSchedulerState() == taskSCHEDULER_RUNNING) {
        s_stack_waits++;
        mg_unpark_all();
        if (mg_reap(NULL)) r = __real_pthread_create(t, attr, fn, arg);
        for (int i = 0; i < MG_REFUSE_RETRIES && MG_REFUSED(r); i++) {
            vTaskDelay(1);
            mg_reap(NULL);
            r = __real_pthread_create(t, attr, fn, arg);
        }
    }
    if (!r && s_main_task) s_wrk_started++;     /* for the stack report; the program's threads only */
    if (r) free(w);
    return r;
}

void *mmap(void *addr, size_t len, int prot, int flags, int fd, off_t off) {
    (void)addr; (void)prot; (void)fd; (void)off;
    if (!(flags & MAP_ANONYMOUS)) { errno = ENODEV; return MAP_FAILED; }
    if (flags & MAP_FIXED) { errno = ENOTSUP; return MAP_FAILED; }
    /* `len` is usable + GS_STACK_GAP. MicroGoose builds set GS_STACK_GAP to
       MG_GUARD_BYTES (firmware/src/CMakeLists.txt), so the whole request is
       the usable part plus the guard zone; the runtime then calls
       mprotect(p + usable, gap). */
    size_t want = len;
    /* The main program's stacks are aligned allocations while the table
       below has a slot to say so when one is released; any other stack is
       a block (mg_block). */
    TaskHandle_t me = xTaskGetCurrentTaskHandle();
    int plain = me != s_main_task || s_nguards >= MG_MAX_GUARDS;
    uint8_t *p = mg_alloc(want, plain);
    if (!p) { errno = ENOMEM; return MAP_FAILED; }
    int aligned = !plain && !in_pool(p);
    taskENTER_CRITICAL(&s_lock);
    mg_guard_t *g = s_nguards < MG_MAX_GUARDS ? &s_guards[s_nguards++] : NULL;
    if (g) *g = (mg_guard_t){ .base = p, .usable = len, .wp = -1, .core = -1, .owner = me,
                              .aligned = (uint8_t)aligned };
    taskEXIT_CRITICAL(&s_lock);
    if (!g && aligned) {            /* the table filled meanwhile: a block in its place */
        heap_caps_free(p);
        p = mg_alloc(want, 1);
        if (!p) { errno = ENOMEM; return MAP_FAILED; }
    }
    if (mg_stack_report_on) memset(p, MG_FILL, want);
    taskENTER_CRITICAL(&s_lock);
    s_bytes_reserved += want;
    taskEXIT_CRITICAL(&s_lock);
    return p;
}

static mg_guard_t *mg_find(void *base) {
    for (int i = 0; i < s_nguards; i++)
        if (s_guards[i].base == base) return &s_guards[i];
    return NULL;
}

static mg_guard_t *mg_find_containing(const void *a) {
    for (int i = 0; i < s_nguards; i++) {
        mg_guard_t *g = &s_guards[i];
        if ((const uint8_t *)a >= g->base && (const uint8_t *)a < g->base + g->usable + MG_GUARD_BYTES)
            return g;
    }
    return NULL;
}

int mprotect(void *addr, size_t len, int prot) {
    (void)len;
    if (prot != PROT_NONE) return 0;
    mg_guard_t *g = mg_find_containing(addr);
    if (!g) return 0;
    /* Round the guard up to the watchpoint granule, inside the allocation. */
    uintptr_t a = ((uintptr_t)addr + MG_GUARD_BYTES - 1) & ~(uintptr_t)(MG_GUARD_BYTES - 1);
    g->guard = (uint8_t *)a;
    g->usable = (size_t)((uint8_t *)addr - g->base);
    memset(g->guard, MG_CANARY, MG_GUARD_BYTES);
#if CONFIG_MICROGOOSE_WATCHPOINT_GUARDS
    /* Watchpoints are per core: arm one only from a task pinned to its core
       (the Goose main task is), or it would guard the wrong CPU and could
       outlive munmap on the other one. Unpinned workers get the canary. */
    if (xTaskGetCoreID(NULL) == tskNO_AFFINITY) return 0;
    int core = esp_cpu_get_core_id();
    taskENTER_CRITICAL(&s_lock);
    for (int w = 0; w < MG_NUM_WATCHPOINTS; w++) {
        if (!s_wp_used[core][w]) {
            s_wp_used[core][w] = 1;
            g->wp = w;
            g->core = core;
            break;
        }
    }
    taskEXIT_CRITICAL(&s_lock);
    if (g->wp >= 0)
        esp_cpu_set_watchpoint(g->wp, g->guard, MG_GUARD_BYTES, ESP_CPU_WATCHPOINT_STORE);
#endif
    return 0;
}

int munmap(void *addr, size_t len) {
    (void)len;
    taskENTER_CRITICAL(&s_lock);
    mg_guard_t *g = mg_find(addr);
    mg_guard_t copy = {0};
    if (g) {
        copy = *g;
        *g = s_guards[--s_nguards];
    }
    taskEXIT_CRITICAL(&s_lock);
    if (copy.wp >= 0 && copy.core == esp_cpu_get_core_id()) {
        esp_cpu_clear_watchpoint(copy.wp);
        s_wp_used[copy.core][copy.wp] = 0;
    }
    if (copy.base) mg_report_release(&copy);
    if (in_pool(addr)) return 0;                /* pool regions live as long as the program */
    if (copy.aligned) heap_caps_free(addr);
    else mg_block_free(addr);
    return 0;
}

int madvise(void *addr, size_t len, int advice) {
    (void)addr; (void)len; (void)advice;
    return 0;   /* nothing to give back: the memory is ours either way */
}

size_t mg_stack_bytes_reserved(void) { return s_bytes_reserved; }

/* Verifies every armed canary; reports and returns the first broken one. */
int mg_check_guards(void) {
    void *bad = NULL;
    size_t bad_usable = 0;
    /* Under the lock, so munmap can't free a zone mid-check (and a reused
       block be mistaken for a broken canary). */
    taskENTER_CRITICAL(&s_lock);
    for (int i = 0; i < s_nguards && !bad; i++) {
        mg_guard_t *g = &s_guards[i];
        if (!g->guard) continue;
        for (int b = 0; b < MG_GUARD_BYTES; b++) {
            if (g->guard[b] != MG_CANARY) {
                bad = g->base;
                bad_usable = g->usable;
                break;
            }
        }
    }
    taskEXIT_CRITICAL(&s_lock);
    if (bad) {
        esp_rom_printf("\ngoose runtime error: data stack overflow "
                       "(the %u-byte data stack at %p ran past its end; raise --reserve, "
                       "or --worker-reserve for a worker's)\n",
                       (unsigned)bad_usable, bad);
        return 1;
    }
    return 0;
}

/* Which data stack a watchpoint guards, for the panic hook (mg_main.c). */
int mg_guard_for_watchpoint(int core, int wp, void **base, size_t *usable) {
    for (int i = 0; i < s_nguards; i++) {
        if (s_guards[i].wp == wp && s_guards[i].core == core) {
            *base = s_guards[i].base;
            *usable = s_guards[i].usable;
            return 1;
        }
    }
    return 0;
}

/* ---- signals: kept, never delivered (see mg_prefix.h) -------------------- */
static struct mg_sigaction s_segv;

int mg_sigaction(int sig, const struct mg_sigaction *act, struct mg_sigaction *old) {
    if (sig != SIGSEGV && sig != SIGBUS) { errno = EINVAL; return -1; }
    if (old) *old = s_segv;
    if (act && sig == SIGSEGV) s_segv = *act;
    return 0;
}

int sigaltstack(const stack_t *ss, stack_t *old) {
    (void)ss; (void)old;
    errno = ENOSYS;
    return -1;
}

int pause(void) {
    for (;;) vTaskDelay(portMAX_DELAY);
}

/* ---- dynamic libraries: none ---------------------------------------------- */
void *dlopen(const char *file, int mode) { (void)file; (void)mode; return NULL; }
void *dlsym(void *h, const char *name) { (void)h; (void)name; return NULL; }
int dlclose(void *h) { (void)h; return 0; }
char *dlerror(void) { return (char *)"MicroGoose has no dynamic libraries: bind C with extern fn instead"; }
