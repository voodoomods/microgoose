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
   - Data stacks with MPU guards (8 regions), then canaries, as on the H7;
     native stacks with FreeRTOS's PSPLIM limit. A fault is reported by a
     task, since the USB console can't send from a fault handler; one it
     couldn't report, by the next boot, after the watchdog restarts it.

   What it doesn't have yet, each left marked SKELETON below:
   - The HAL of lib/mcu.goose beyond time, yields and the heap: a program
     that uses pins, ADC, PWM, UART, I2C, SPI or CAN is told which functions
     the port lacks before the build (missing_hal in core.py).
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
#include "hardware/watchdog.h"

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
/* os.random_seed and os.random_bytes ask for the system's entropy (Goose
   2026.5): the RP2350's TRNG, through the SDK's get_rand_32. */
int getentropy(void *buf, size_t n) {
    if (n > 256) { errno = EIO; return -1; }
    uint8_t *p = buf;
    while (n) {
        uint32_t r = get_rand_32();
        size_t k = n < 4 ? n : 4;
        memcpy(p, &r, k);
        p += k;
        n -= k;
    }
    return 0;
}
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
   Data stacks with MPU guards
   ====================================================================== */
/* The first data stacks get an MPU region over their guard: read-only and
   no-execute, so the first store past the stack's end faults (Armv8-M's MPU
   has no "no access" for privileged code; an overflow is a store). The
   RP2350 has 8 regions per core, and the program's tasks all run on core 0.
   Any more data stacks get a canary, checked every 100 ms and at exit, as
   on the ESP32-S3. A task's native stack is FreeRTOS's, with its limit in
   PSPLIM (a store below it is a UsageFault). */
#define GUARD_BYTES 32u
#define MAX_GUARDS 64
#define CANARY 0xA5u

#define SCB_SHCSR (*(volatile uint32_t *)0xE000ED24u)
#define SCB_CFSR  (*(volatile uint32_t *)0xE000ED28u)
#define SCB_MMFAR (*(volatile uint32_t *)0xE000ED34u)
#define SCB_BFAR  (*(volatile uint32_t *)0xE000ED38u)
#define MPU_TYPE  (*(volatile uint32_t *)0xE000ED90u)
#define MPU_CTRL  (*(volatile uint32_t *)0xE000ED94u)
#define MPU_RNR   (*(volatile uint32_t *)0xE000ED98u)
#define MPU_RBAR  (*(volatile uint32_t *)0xE000ED9Cu)
#define MPU_RLAR  (*(volatile uint32_t *)0xE000EDA0u)
#define MPU_MAIR0 (*(volatile uint32_t *)0xE000EDC0u)

typedef struct { uint8_t *base; uint8_t *guard; size_t usable; int region; } guard_t;
static guard_t s_guards[MAX_GUARDS];
static int s_nguards;
static unsigned s_regions;              /* the MPU's, read at boot */
static volatile int s_canaried;         /* guards with a canary, not a region */

static void mpu_set(unsigned region, uint32_t addr, int enable) {
    MPU_RNR = region;
    if (!enable) { MPU_RLAR = 0; MPU_RBAR = 0; }
    else {
        MPU_RBAR = (addr & ~31u) | (2u << 1) | 1u;  /* AP = read-only (privileged), XN */
        MPU_RLAR = (addr & ~31u) | 1u;              /* to addr + 31; attributes 0; on */
    }
    __dsb();
    __isb();
}

static void mpu_init(void) {
    s_regions = (MPU_TYPE >> 8) & 0xFFu;
    MPU_CTRL = 0;
    MPU_MAIR0 = 0xFFu;      /* attributes 0: normal memory, write-back, as SRAM is */
    for (unsigned r = 0; r < s_regions; r++) mpu_set(r, 0, 0);
    MPU_CTRL = (1u << 2) | 1u;          /* PRIVDEFENA: the default map elsewhere; on */
    SCB_SHCSR |= (1u << 16) | (1u << 17) | (1u << 18);   /* MemManage, BusFault, UsageFault */
    __dsb();
    __isb();
}

static int region_free(int r) {
    for (int j = 0; j < s_nguards; j++) if (s_guards[j].region == r) return 0;
    return 1;
}

void *mmap(void *addr, size_t len, int prot, int flags, int fd, off_t off) {
    (void)addr; (void)prot; (void)fd; (void)off;
    if (!(flags & MAP_ANONYMOUS) || (flags & MAP_FIXED)) { errno = ENOTSUP; return MAP_FAILED; }
    uint8_t *p = memalign(GUARD_BYTES, len);
    if (!p) { errno = ENOMEM; return MAP_FAILED; }
    taskENTER_CRITICAL();
    if (s_nguards < MAX_GUARDS) s_guards[s_nguards++] = (guard_t){ p, NULL, len, -1 };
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
            for (unsigned r = 0; r < s_regions; r++)
                if (region_free((int)r)) { g->region = (int)r; mpu_set(r, (uint32_t)g->guard, 1); break; }
            if (g->region < 0) {
                memset(g->guard, CANARY, GUARD_BYTES);
                s_canaried++;
            }
            break;
        }
    }
    taskEXIT_CRITICAL();
    return 0;
}

int munmap(void *addr, size_t len) {
    (void)len;
    taskENTER_CRITICAL();
    for (int i = 0; i < s_nguards; i++) {
        if (s_guards[i].base != addr) continue;
        if (s_guards[i].region >= 0) mpu_set((unsigned)s_guards[i].region, 0, 0);
        else if (s_guards[i].guard) s_canaried--;
        s_guards[i] = s_guards[--s_nguards];
        break;
    }
    taskEXIT_CRITICAL();
    free(addr);
    return 0;
}

int madvise(void *a, size_t l, int adv) { (void)a; (void)l; (void)adv; return 0; }

/* First canary-guarded data stack whose guard was written, or NULL. */
static guard_t *broken_canary(void) {
    for (int i = 0; i < s_nguards; i++) {
        guard_t *g = &s_guards[i];
        if (!g->guard || g->region >= 0) continue;
        for (unsigned b = 0; b < GUARD_BYTES; b++)
            if (g->guard[b] != CANARY) return g;
    }
    return NULL;
}

static int check_canaries(void) {
    guard_t *g = broken_canary();
    if (!g) return 0;
    printf("\ngoose runtime error: data stack overflow (the %u-byte data stack at %p "
           "ran past its end; raise --reserve, or --worker-reserve for a worker's)\n",
           (unsigned)g->usable, g->base);
    return 1;
}

/* Faults. The console is USB, which an interrupt services, so nothing a
   fault handler prints would leave the board: the handler sends the task
   that faulted to fault_park, which hands the report to s_reporter, a task
   above the program's that prints it and ends the program. */
#define FAULT_MPU    1    /* plain numbers: the handlers' asm takes them */
#define FAULT_NATIVE 2
#define FAULT_CANARY 3
#define FAULT_OTHER  4
static volatile int s_fault;
static volatile int s_overflow_seen;    /* vApplicationStackOverflowHook */
static volatile uint32_t s_fault_addr, s_fault_cfsr, s_fault_pc;
static TaskHandle_t s_reporter;

/* What a fault the board couldn't report left for the next boot: RAM the
   SDK's startup doesn't clear, and a watchdog reboot keeps. `stage` says
   how far the report got: 1 the handler, 2 the spare stack, 3 fault_park,
   4 the reporter. */
typedef struct { uint32_t magic, check, kind, stage, cfsr, addr, pc, exc_return; } crash_t;
#define CRASH_MAGIC 0x6D67F417u
static crash_t s_crash __attribute__((section(".uninitialized_data")));

static void fault_park(void) {
    s_crash.stage = 3;
    xTaskNotifyGive(s_reporter);
    for (;;) vTaskSuspend(NULL);
}

/* A small stack for a task whose own one is full (a native stack overflow),
   to run fault_park on. One is enough: the first fault ends the program. */
static uint32_t s_spare_stack[256] __attribute__((aligned(8)));

/* Called from the handlers below with the exception's frame and EXC_RETURN;
   returns the EXC_RETURN to leave with. */
uint32_t mg_fault(uint32_t *frame, uint32_t exc_return, int kind) {
    uint32_t cfsr = SCB_CFSR;
    /* the address before clearing: MMFAR and BFAR are one register here */
    uint32_t addr = (cfsr & (1u << 7)) ? SCB_MMFAR : (cfsr & (1u << 15)) ? SCB_BFAR : 0;
    SCB_CFSR = cfsr;                    /* clear what it records (write 1s) */
    int from_task = (exc_return & 4u) && s_reporter;   /* thread mode, PSP */
    int stkof = (cfsr >> 16) & (1u << 4);   /* UsageFault: past PSPLIM */
    if (!s_fault) {
        s_fault = stkof ? FAULT_NATIVE : kind;
        s_fault_cfsr = cfsr;
        s_fault_addr = addr;
        s_fault_pc = stkof ? 0 : frame[6];
        s_crash = (crash_t){ CRASH_MAGIC, ~CRASH_MAGIC, (uint32_t)s_fault, 1, cfsr, addr,
                             s_fault_pc, exc_return };
    }
    if (!from_task) {                   /* in a handler: nothing to hand it to */
        watchdog_reboot(0, 0, 1);       /* the next boot reports it (crash_t) */
        for (;;) {}
    }
    if (stkof || (cfsr & ((1u << 3) | (1u << 4) | (1u << 11) | (1u << 12)))) {
        s_crash.stage = 2;
        /* The task's stack is full, or its frame wasn't stacked: give it a
           fresh basic frame on the spare stack. */
        uint32_t *f = &s_spare_stack[256 - 8];
        memset(f, 0, 8 * sizeof *f);
        f[6] = (uint32_t)fault_park & ~1u;
        f[7] = 1u << 24;                /* Thumb */
        __asm volatile("msr psplim, %0" :: "r" (s_spare_stack));
        __asm volatile("msr psp, %0" :: "r" (f));
        return exc_return | (1u << 4);  /* a basic frame: no FPU state */
    }
    frame[6] = (uint32_t)fault_park & ~1u;
    frame[7] = (frame[7] & (1u << 9)) | (1u << 24);   /* Thumb, no IT block; keep the realign bit */
    return exc_return;
}

#define FAULT_HANDLER(name, kind)                                       \
    __attribute__((naked)) void name(void) {                            \
        __asm volatile("tst   lr, #4\n"                                 \
                       "ite   eq\n"                                     \
                       "mrseq r0, msp\n"                                \
                       "mrsne r0, psp\n"                                \
                       "mov   r1, lr\n"                                 \
                       "movs  r2, #" #kind "\n"                         \
                       "push  {r3, lr}\n"                               \
                       "bl    mg_fault\n"                               \
                       "pop   {r3, lr}\n"                               \
                       "bx    r0\n");                                   \
    }
FAULT_HANDLER(isr_memmanage, 1)    /* FAULT_MPU */
FAULT_HANDLER(isr_busfault, 4)      /* FAULT_OTHER */
FAULT_HANDLER(isr_usagefault, 4)    /* FAULT_OTHER */

static void reporter_task(void *arg) {
    (void)arg;
    ulTaskNotifyTake(pdTRUE, portMAX_DELAY);
    s_crash.stage = 4;
    guard_t *hit = NULL;
    if (s_fault == FAULT_MPU)
        for (int i = 0; i < s_nguards; i++) {
            guard_t *g = &s_guards[i];
            if (g->guard && s_fault_addr >= (uint32_t)g->guard &&
                s_fault_addr < (uint32_t)g->guard + GUARD_BYTES) hit = g;
        }
    if (hit)
        printf("\ngoose runtime error: data stack overflow (the %u-byte data stack at %p "
               "is full; raise --reserve, or --worker-reserve for a worker's)\n",
               (unsigned)hit->usable, hit->base);
    else if (s_fault == FAULT_NATIVE)
        printf("\ngoose runtime error: native call stack overflow\n");
    else if (s_fault == FAULT_CANARY)
        check_canaries();
    else
        printf("\ngoose runtime error: memory fault at 0x%08lx (pc 0x%08lx, CFSR 0x%08lx)\n",
               (unsigned long)s_fault_addr, (unsigned long)s_fault_pc, (unsigned long)s_fault_cfsr);
    report_end("ended by a fault", -1);
    s_crash.magic = 0;                  /* reported */
    vTaskSuspendAll();                  /* nothing else runs; USB still sends */
    for (;;) __wfi();
}

/* The canaries, every 100 ms: the program is interrupted here, so its stacks
   hold still for the check. */
void vApplicationTickHook(void) {
    /* The watchdog (main): fed while ticks come, which they don't while the
       CPU is stuck in a handler, or locked up. */
    watchdog_update();
    BaseType_t woken = pdFALSE;
    if (s_overflow_seen && s_reporter) {        /* vApplicationStackOverflowHook */
        s_overflow_seen = 0;
        vTaskNotifyGiveFromISR(s_reporter, &woken);
        portYIELD_FROM_ISR(woken);
        return;
    }
    static unsigned n;
    if (!s_canaried || ++n % 100 || s_fault || !s_reporter) return;
    if (broken_canary()) {
        s_fault = FAULT_CANARY;
        vTaskNotifyGiveFromISR(s_reporter, &woken);
        portYIELD_FROM_ISR(woken);
    }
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
int pthread_attr_getstacksize(const pthread_attr_t *a, size_t *s) {
    *s = a->stacksize > 0 ? (size_t)a->stacksize : WORKER_STACK;
    return 0;
}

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

/* FreeRTOS's check at each task switch, which runs inside the switch: it
   can't print, so the next tick hands it to the reporter. PSPLIM catches an
   overflow first as a rule; and a task already sent to fault_park is on the
   spare stack, outside its own, which this check takes for an overflow. */
void vApplicationStackOverflowHook(TaskHandle_t t, char *name) {
    (void)t;
    (void)name;
    if (s_fault) return;
    s_fault = FAULT_NATIVE;
    s_overflow_seen = 1;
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

/* After a reboot the board did because of a fault it couldn't report then:
   say so, with the end line, and don't start the program again (it would
   likely do the same). Flashing or `microgoose monitor` starts it afresh. */
static crash_t s_last;
static int s_hung;          /* the watchdog fired: stuck with no fault seen */

static int report_last_boot(void) {
    static const char *const what[] = { "a fault", "a data stack overflow (MPU guard)",
                                        "a native call stack overflow", "a data stack overflow",
                                        "a memory fault" };
    if (s_last.magic == CRASH_MAGIC && s_last.check == ~CRASH_MAGIC) {
        printf("\ngoose runtime error: %s, which the board couldn't report until it restarted "
               "(reached stage %lu; CFSR 0x%08lx, address 0x%08lx, pc 0x%08lx, EXC_RETURN 0x%08lx)\n",
               what[s_last.kind < 5 ? s_last.kind : 0], (unsigned long)s_last.stage,
               (unsigned long)s_last.cfsr, (unsigned long)s_last.addr, (unsigned long)s_last.pc,
               (unsigned long)s_last.exc_return);
    } else if (s_hung) {
        printf("\ngoose runtime error: the board stopped responding, and its watchdog "
               "restarted it\n");
    } else {
        return 0;
    }
    printf("\n[microgoose] program ended by a fault with code -1\n");
    return 1;
}

static void goose_task(void *arg) {
    (void)arg;
    while (!stdio_usb_connected() && mg_millis() < CONSOLE_WAIT_MS) vTaskDelay(pdMS_TO_TICKS(10));
    vTaskDelay(pdMS_TO_TICKS(50));  /* the PC's terminal settles after it opens */
    if (report_last_boot())
        for (;;) vTaskDelay(portMAX_DELAY);
    printf("\n[microgoose] starting Goose program on RP2350 at %lu MHz\n",
           (unsigned long)(clock_get_hz(clk_sys) / 1000000u));
    static char *argv[] = { "goose", NULL };
    int code = goose_main(1, argv);
    report_end("exited", code);
    for (;;) vTaskDelay(portMAX_DELAY);
}

int main(void) {
    s_last = s_crash;
    s_crash.magic = 0;
    s_hung = watchdog_enable_caused_reboot();
    mpu_init();
    stdio_init_all();
    s_console = xSemaphoreCreateRecursiveMutex();
    setvbuf(stdout, NULL, _IONBF, 0);
    setvbuf(stderr, NULL, _IONBF, 0);
    mgfs_init();            /* the --data files */
    mgfs_attach_stdin();    /* --stdin */
    xTaskCreate(goose_task, "main", GOOSE_STACK_WORDS, NULL, GOOSE_PRIO, NULL);
    xTaskCreate(reporter_task, "fault", 512, NULL, configMAX_PRIORITIES - 1, &s_reporter);
    /* Restarts the board if no tick feeds it for 2 s (vApplicationTickHook). */
    watchdog_enable(2000, true);
    vTaskStartScheduler();
    return 0;
}
