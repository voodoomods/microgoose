// SPDX-License-Identifier: Apache-2.0
// Copyright 2026 VoodooMods
/* MicroGoose port: Raspberry Pi Pico 2 W (RP2350), on FreeRTOS and
   the Pico SDK. An early port: it runs the conformance samples.

   What it has:
   - Console: the SDK's stdio (USB CDC on this board). fds 0-2 are the
     console, 3 and up are files in the RAM tree (mg_fs.c), as on the H7. The
     SDK's own newlib calls are weak, so these replace them.
   - Time: the SDK's 64-bit microsecond timer.
   - The Goose program runs as a FreeRTOS task, on one core, and each
     thread_spawn worker as another (Threads).

   What it doesn't have yet, each left marked SKELETON below:
   - Data-stack guards in the MPU: every data stack gets a canary instead,
     checked when the program ends.
   - The HAL of lib/mcu.goose beyond time, yields and the heap: a program
     that uses pins, ADC, PWM, UART, I2C, SPI or CAN doesn't link.
   - WiFi (`import net;`). */
#undef main   /* the build passes -Dmain=goose_main for the generated C */

#include <errno.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <malloc.h>
#include <time.h>
#include <unistd.h>
#include <sys/stat.h>
#include <sys/mman.h>
#include <dlfcn.h>
#include <pthread.h>
#include <signal.h>

#include "pico/stdlib.h"
#include "pico/stdio_usb.h"
#include "pico/rand.h"
#include "pico/time.h"
#include "hardware/clocks.h"
#include "FreeRTOS.h"
#include "task.h"
#include "semphr.h"
#include "hardware/sync.h"

int goose_main(int argc, char **argv);

/* ======================================================================
   newlib calls (the SDK defines them weak)
   ====================================================================== */
#define FS_FD(fd) ((fd) - 3)
/* stderr shows in red, as on the other boards (the colour changes only where
   stdout and stderr take turns). One task's write at a time, so a colour
   change and the text it belongs to stay together. */
static SemaphoreHandle_t s_console;
static int s_red;
static void console_write(const char *p, int n, int red) {
    int locked = s_console && xTaskGetSchedulerState() == taskSCHEDULER_RUNNING &&
                 __get_current_exception() == 0;
    if (locked) xSemaphoreTakeRecursive(s_console, portMAX_DELAY);
    if (red != s_red) {
        stdio_put_string(red ? "\x1b[31m" : "\x1b[0m", red ? 5 : 4, false, true);
        s_red = red;
    }
    stdio_put_string(p, n, false, true);
    if (locked) xSemaphoreGiveRecursive(s_console);
}
int _write(int fd, char *p, int n) {
    if (fd == 1 || fd == 2) { console_write(p, n, fd == 2); return n; }
    if (fd >= 3) return (int)mgfs_write(FS_FD(fd), p, (size_t)n);
    errno = EBADF;
    return -1;
}
int _read(int fd, char *p, int n) {
    if (fd >= 3) return (int)mgfs_read(FS_FD(fd), p, (size_t)n);
    return 0;                       /* stdin comes from --stdin, through the tree */
}
int _open(const char *path, int flags, ...) {
    int fd = mgfs_open(path, flags);
    return fd < 0 ? -1 : fd + 3;
}
int _close(int fd) { return fd >= 3 ? mgfs_close(FS_FD(fd)) : 0; }
off_t _lseek(int fd, off_t off, int whence) {
    return fd >= 3 ? mgfs_lseek(FS_FD(fd), off, whence) : 0;
}
int _fstat(int fd, struct stat *st) {
    if (fd >= 3) return mgfs_fstat(FS_FD(fd), st);
    memset(st, 0, sizeof *st);
    st->st_mode = S_IFCHR;
    return 0;
}
int _isatty(int fd) { return fd <= 2; }
int fsync(int fd) { (void)fd; return 0; }
void flockfile(FILE *f) { (void)f; }
void funlockfile(FILE *f) { (void)f; }

static int check_canaries(void);
static void report_end(const char *how, int code) {
    fflush(stdout);
    fflush(stderr);
    struct mallinfo mi = mallinfo();
    if (code == 0 && check_canaries()) { how = "ended by a fault"; code = -1; }
    /* The SDK's printf goes to the console without _write: end a red
       stderr line first, so the end line isn't taken for stderr. */
    console_write("", 0, 0);
    printf("\n[microgoose] program %s with code %d (heap in use %u)\n", how, code,
           (unsigned)mi.uordblks);
    fflush(stdout);
}

void _exit(int code) {
    report_end("exited", code);
    for (;;) __wfi();
}

/* ======================================================================
   Time
   ====================================================================== */
int clock_gettime(clockid_t id, struct timespec *ts) {
    (void)id;
    uint64_t us = time_us_64();
    ts->tv_sec = (time_t)(us / 1000000u);
    ts->tv_nsec = (long)(us % 1000000u) * 1000;
    return 0;
}

/* Blocks for the whole ticks, then waits out the rest on the timer. */
int nanosleep(const struct timespec *req, struct timespec *rem) {
    uint64_t us = (uint64_t)req->tv_sec * 1000000u + (uint64_t)req->tv_nsec / 1000u;
    uint64_t end = time_us_64() + us;
    if (xTaskGetSchedulerState() == taskSCHEDULER_RUNNING && us >= 2000)
        vTaskDelay((TickType_t)(us / 1000u - 1));
    busy_wait_until(from_us_since_boot(end));
    if (rem) rem->tv_sec = 0, rem->tv_nsec = 0;
    return 0;
}

/* ======================================================================
   Data stacks. SKELETON: canaries only, no MPU guards yet.
   ====================================================================== */
#define GUARD_BYTES 32u
#define MAX_GUARDS 64
#define CANARY 0xA5u
typedef struct { uint8_t *base; uint8_t *guard; size_t usable; } guard_t;
static guard_t s_guards[MAX_GUARDS];
static int s_nguards;

void *mmap(void *addr, size_t len, int prot, int flags, int fd, off_t off) {
    (void)addr; (void)prot; (void)fd; (void)off;
    if (!(flags & MAP_ANONYMOUS) || (flags & MAP_FIXED)) { errno = ENOTSUP; return MAP_FAILED; }
    uint8_t *p = memalign(GUARD_BYTES, len);
    if (!p) { errno = ENOMEM; return MAP_FAILED; }
    taskENTER_CRITICAL();
    if (s_nguards < MAX_GUARDS) s_guards[s_nguards++] = (guard_t){ p, NULL, len };
    taskEXIT_CRITICAL();
    return p;
}

int mprotect(void *addr, size_t len, int prot) {
    (void)len;
    if (prot != PROT_NONE) return 0;
    taskENTER_CRITICAL();
    for (int i = 0; i < s_nguards; i++) {
        guard_t *g = &s_guards[i];
        if ((uint8_t *)addr >= g->base && (uint8_t *)addr < g->base + g->usable) {
            g->guard = (uint8_t *)(((uintptr_t)addr + GUARD_BYTES - 1) & ~(uintptr_t)(GUARD_BYTES - 1));
            g->usable = (size_t)((uint8_t *)addr - g->base);
            memset(g->guard, CANARY, GUARD_BYTES);
            break;
        }
    }
    taskEXIT_CRITICAL();
    return 0;
}

int munmap(void *addr, size_t len) {
    (void)len;
    taskENTER_CRITICAL();
    for (int i = 0; i < s_nguards; i++)
        if (s_guards[i].base == addr) { s_guards[i] = s_guards[--s_nguards]; break; }
    taskEXIT_CRITICAL();
    free(addr);
    return 0;
}

int madvise(void *a, size_t l, int adv) { (void)a; (void)l; (void)adv; return 0; }

static int check_canaries(void) {
    for (int i = 0; i < s_nguards; i++) {
        guard_t *g = &s_guards[i];
        if (!g->guard) continue;
        for (unsigned b = 0; b < GUARD_BYTES; b++)
            if (g->guard[b] != CANARY) {
                printf("\ngoose runtime error: data stack overflow (the %u-byte data stack at %p "
                       "ran past its end; raise --reserve)\n", (unsigned)g->usable, g->base);
                return 1;
            }
    }
    return 0;
}

/* ======================================================================
   POSIX stand-ins the runtime links against
   ====================================================================== */
static struct mg_sigaction s_segv;
int mg_sigaction(int sig, const struct mg_sigaction *act, struct mg_sigaction *old) {
    if (old) *old = s_segv;
    if (act && sig == SIGSEGV) s_segv = *act;
    return 0;
}
int sigaltstack(const stack_t *ss, stack_t *old) { (void)ss; (void)old; errno = ENOSYS; return -1; }
int pause(void) { for (;;) __wfi(); }

void *dlopen(const char *f, int m) { (void)f; (void)m; return NULL; }
void *dlsym(void *h, const char *n) { (void)h; (void)n; return NULL; }
int dlclose(void *h) { (void)h; return 0; }
char *dlerror(void) { return (char *)"MicroGoose has no dynamic libraries"; }

long sysconf(int name) {
    switch (name) {
    case _SC_PAGESIZE: return GUARD_BYTES;
    case _SC_NPROCESSORS_ONLN: case _SC_NPROCESSORS_CONF: return 1;
    default: errno = EINVAL; return -1;
    }
}

void *mg_globals_alloc(size_t n) { return calloc(1, n); }

/* ======================================================================
   Threads: FreeRTOS tasks behind the pthread calls the runtime makes
   ====================================================================== */
/* As on the H7: every Goose thread is a task at one priority, sharing the
   CPU in 1 ms time slices, on one core. A worker's native stack comes from
   the heap; FreeRTOS checks it at each switch (configCHECK_FOR_STACK_OVERFLOW). */
#define WORKER_STACK (16 * 1024)    /* bytes, as on the ESP32s and the H7 */
#define GOOSE_PRIO   1

static volatile int s_workers;      /* alive */
static int rtos_running(void) { return xTaskGetSchedulerState() == taskSCHEDULER_RUNNING; }
static int in_isr(void) { return __get_current_exception() != 0; }
static int tasks_on(void) { return xTaskGetSchedulerState() != taskSCHEDULER_NOT_STARTED && !in_isr(); }

/* Critical sections that also work before the scheduler starts. */
static uint32_t crit_enter(void) {
    if (!tasks_on()) return save_and_disable_interrupts() | 0x100u;
    taskENTER_CRITICAL();
    return 0;
}
static void crit_exit(uint32_t k) {
    if (k & 0x100u) restore_interrupts(k & 0xFFu);
    else taskEXIT_CRITICAL();
}

/* newlib's malloc, and memalign (which the SDK's malloc wrappers miss): one
   caller at a time. Suspending nests. */
void __malloc_lock(struct _reent *r) { (void)r; if (tasks_on()) vTaskSuspendAll(); }
void __malloc_unlock(struct _reent *r) { (void)r; if (tasks_on()) (void)xTaskResumeAll(); }

/* Goose's thread-locals: GCC emulates TLS through __emutls_get_address. The
   SDK's version keeps one copy per core (PICO_THREAD_LOCAL_MODE_NONE turns
   it off in platformio.ini); here each task has its own array of the
   variables, in its FreeRTOS TLS slot. The H7's code. */
typedef struct { uintptr_t size, align; union { uintptr_t index; void *ptr; } loc; void *templ; } emutls_obj_t;
typedef struct { uintptr_t n; void *v[]; } emutls_arr_t;
static uintptr_t s_tls_vars;
static emutls_arr_t *s_tls_boot;        /* before the scheduler runs */

void __emutls_register_common(emutls_obj_t *o, uintptr_t size, uintptr_t align, void *templ) {
    if (o->size < size) { o->size = size; o->templ = NULL; }
    if (o->align < align) o->align = align;
    if (templ && size == o->size) o->templ = templ;
}

void *__emutls_get_address(emutls_obj_t *o) {
    uintptr_t i = __atomic_load_n(&o->loc.index, __ATOMIC_ACQUIRE);
    if (!i) {
        uint32_t k = crit_enter();
        if (!o->loc.index) o->loc.index = ++s_tls_vars;
        i = o->loc.index;
        crit_exit(k);
    }
    int tasks = xTaskGetSchedulerState() != taskSCHEDULER_NOT_STARTED;
    emutls_arr_t *a = tasks ? pvTaskGetThreadLocalStoragePointer(NULL, 0) : s_tls_boot;
    if (!a || a->n < i) {
        uintptr_t n = a ? a->n * 2 : 16;
        while (n < i) n *= 2;
        emutls_arr_t *b = realloc(a, sizeof *a + n * sizeof(void *));
        if (!b) abort();
        memset(b->v + (a ? b->n : 0), 0, (n - (a ? b->n : 0)) * sizeof(void *));
        b->n = n;
        a = b;
        if (tasks) vTaskSetThreadLocalStoragePointer(NULL, 0, a);
        else s_tls_boot = a;
    }
    void *p = a->v[i - 1];
    if (!p) {
        p = memalign(o->align > sizeof(void *) ? o->align : sizeof(void *), o->size);
        if (!p) abort();
        if (o->templ) memcpy(p, o->templ, o->size);
        else memset(p, 0, o->size);
        a->v[i - 1] = p;
    }
    return p;
}

static void emutls_free(void) {
    emutls_arr_t *a = pvTaskGetThreadLocalStoragePointer(NULL, 0);
    if (!a) return;
    for (uintptr_t i = 0; i < a->n; i++) free(a->v[i]);
    free(a);
    vTaskSetThreadLocalStoragePointer(NULL, 0, NULL);
}

/* A worker that has finished suspends itself; the next wait that wakes
   (thread_wait's, a queue's), the next spawn or the idle task deletes it,
   which frees its stack and TCB at once (it isn't deleting itself). */
typedef struct worker {
    struct worker *next;
    TaskHandle_t task;
    void *(*fn)(void *);
    void *arg;
    volatile int done;
} worker_t;
static worker_t *s_worker_list;
static volatile int s_finished;     /* workers done but not yet reaped */

static void reap_workers(void) {
    worker_t *dead = NULL;
    taskENTER_CRITICAL();
    for (worker_t **p = &s_worker_list; *p;) {
        worker_t *w = *p;
        if (w->done && eTaskGetState(w->task) == eSuspended) {
            *p = w->next;
            w->next = dead;
            dead = w;
            s_finished--;
        } else {
            p = &w->next;
        }
    }
    taskEXIT_CRITICAL();
    while (dead) {
        worker_t *w = dead;
        dead = w->next;
        vTaskDelete(w->task);
        free(w);
    }
}

static void worker_main(void *p) {
    worker_t *w = p;
    w->fn(w->arg);
    emutls_free();
    __atomic_sub_fetch(&s_workers, 1, __ATOMIC_SEQ_CST);
    taskENTER_CRITICAL();
    w->done = 1;
    s_finished++;
    taskEXIT_CRITICAL();
    vTaskSuspend(NULL);         /* until reap_workers deletes the task */
}

int pthread_create(pthread_t *t, const pthread_attr_t *a, void *(*fn)(void *), void *arg) {
    if (!rtos_running()) return EAGAIN;
    reap_workers();
    size_t bytes = a && a->stacksize > 0 ? (size_t)a->stacksize : WORKER_STACK;
    worker_t *w = calloc(1, sizeof *w);
    if (!w) return EAGAIN;
    w->fn = fn;
    w->arg = arg;
    __atomic_add_fetch(&s_workers, 1, __ATOMIC_SEQ_CST);
    vTaskSuspendAll();          /* listed before it runs */
    BaseType_t ok = xTaskCreate(worker_main, "goose", (configSTACK_DEPTH_TYPE)(bytes / sizeof(StackType_t)),
                                w, GOOSE_PRIO, &w->task);
    if (ok == pdPASS) {
        w->next = s_worker_list;
        s_worker_list = w;
    }
    xTaskResumeAll();
    if (ok != pdPASS) {
        __atomic_sub_fetch(&s_workers, 1, __ATOMIC_SEQ_CST);
        free(w);
        return EAGAIN;
    }
    if (t) *t = (pthread_t)w->task;
    return 0;
}
pthread_t pthread_self(void) { return (pthread_t)xTaskGetCurrentTaskHandle(); }
int pthread_attr_init(pthread_attr_t *a) { memset(a, 0, sizeof *a); a->is_initialized = 1; return 0; }
int pthread_attr_destroy(pthread_attr_t *a) { (void)a; return 0; }
int pthread_attr_setdetachstate(pthread_attr_t *a, int s) { a->detachstate = s; return 0; }
int pthread_attr_setstacksize(pthread_attr_t *a, size_t s) { a->stacksize = (int)s; return 0; }

/* Mutexes and condition variables: mg_sync.c (shared with the ESP32s),
   which asks the port these two things. */
int mg_port_tasks_running(void) { return rtos_running(); }
void mg_port_after_wait(void) { if (s_finished) reap_workers(); }
int pthread_condattr_init(pthread_condattr_t *a) { (void)a; return 0; }
int pthread_condattr_destroy(pthread_condattr_t *a) { (void)a; return 0; }
int pthread_condattr_setclock(pthread_condattr_t *a, int c) { (void)a; (void)c; return 0; }

void vApplicationIdleHook(void) {
    if (s_worker_list) reap_workers();
}

void mg_rtos_assert(const char *file, int line) {
    printf("\n[microgoose] FreeRTOS assertion failed: %s:%d\n", file, line);
    report_end("ended by a fault", -1);
    for (;;) __wfi();
}

void vApplicationStackOverflowHook(TaskHandle_t t, char *name) {
    (void)t;
    printf("\ngoose runtime error: native call stack overflow (task %s)\n", name);
    report_end("ended by a fault", -1);
    for (;;) __wfi();
}

/* ======================================================================
   HAL. SKELETON: time, yields and the heap only.
   ====================================================================== */
void mg_delay_ms(int32_t ms) {
    if (ms <= 0) return;
    struct timespec t = { ms / 1000, (long)(ms % 1000) * 1000000L };
    nanosleep(&t, NULL);
}
int64_t mg_millis(void) { return (int64_t)(time_us_64() / 1000u); }
int64_t mg_micros(void) { return (int64_t)time_us_64(); }
void mg_yield(void) { if (rtos_running()) taskYIELD(); }
uint32_t mg_random(void) { return get_rand_32(); }
int32_t mg_free_heap(void) {
    extern char __StackLimit, __bss_end__;
    struct mallinfo mi = mallinfo();
    return (int32_t)((&__StackLimit - &__bss_end__) - (ptrdiff_t)mi.uordblks);
}
int32_t mg_cpu_mhz(void) { return (int32_t)(clock_get_hz(clk_sys) / 1000000u); }
int32_t mg_core_id(void) { return (int32_t)get_core_num(); }

/* ======================================================================
   Boot
   ====================================================================== */
#define GOOSE_PRIO 1
#define GOOSE_STACK_WORDS (16 * 1024 / sizeof(StackType_t))

/* Up to this long after boot for the PC to open the USB console, so the
   program's first lines aren't lost; then it runs without one. Here, not in
   the SDK's stdio_usb_init: the USB device is only serviced once FreeRTOS
   runs, so the PC can't open the port before the scheduler starts. */
#define CONSOLE_WAIT_MS 10000

static void goose_task(void *arg) {
    (void)arg;
    while (!stdio_usb_connected() && mg_millis() < CONSOLE_WAIT_MS) vTaskDelay(pdMS_TO_TICKS(10));
    vTaskDelay(pdMS_TO_TICKS(50));  /* the PC's terminal settles after it opens */
    printf("\n[microgoose] starting Goose program on RP2350 at %lu MHz\n",
           (unsigned long)(clock_get_hz(clk_sys) / 1000000u));
    static char *argv[] = { "goose", NULL };
    int code = goose_main(1, argv);
    report_end("exited", code);
    for (;;) vTaskDelay(portMAX_DELAY);
}

int main(void) {
    stdio_init_all();
    s_console = xSemaphoreCreateRecursiveMutex();
    setvbuf(stdout, NULL, _IONBF, 0);
    setvbuf(stderr, NULL, _IONBF, 0);
    mgfs_init();            /* the --data files */
    mgfs_attach_stdin();    /* --stdin */
    xTaskCreate(goose_task, "main", GOOSE_STACK_WORDS, NULL, GOOSE_PRIO, NULL);
    vTaskStartScheduler();
    return 0;
}
