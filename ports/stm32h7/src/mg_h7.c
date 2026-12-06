// SPDX-License-Identifier: Apache-2.0
// Copyright 2026 VoodooMods
/* MicroGoose port: STM32H743 (DevEBox H743VITX), on FreeRTOS.

   - 400 MHz from HSI via PLL1, I/D caches on.
   - Console: SEGGER-RTT-compatible up buffer in DTCM, read by OpenOCD over
     the ST-Link (no UART wiring). DTCM is never cached, so the debugger
     always sees what the CPU wrote.
   - Goose data stacks: heap (AXI SRAM), each followed by a 32-byte guard
     made no-access with the Cortex-M7 MPU -- a real hardware guard, so a
     runaway push faults exactly like hitting the guard page on a desktop.
   - The Goose program runs as a FreeRTOS task, on a stack in DTCM with its
     own MPU guard, so native stack overflow faults too.
   - Threads: thread_spawn's workers are FreeRTOS tasks too (see Threads). */
#undef main   /* the build passes -Dmain=goose_main for the generated C */

#include <errno.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <malloc.h>
#include <math.h>
#include <time.h>
#include <sys/stat.h>
#include <sys/mman.h>
#include <dlfcn.h>
#include <dirent.h>
#include <pthread.h>
#include <signal.h>

#include "stm32h7xx_hal.h"
#include "stm32h7xx_ll_adc.h"   /* the factory-calibration macros */
#include "FreeRTOS.h"
#include "task.h"
#include "semphr.h"

int goose_main(int argc, char **argv);

/* ======================================================================
   RTT console (layout per SEGGER's published control block format)
   ====================================================================== */
typedef struct {
    const char *sName;
    char *pBuffer;
    unsigned SizeOfBuffer;
    volatile unsigned WrOff;
    volatile unsigned RdOff;
    unsigned Flags;
} rtt_buf_t;

typedef struct {
    char acID[16];
    int MaxNumUpBuffers;
    int MaxNumDownBuffers;
    rtt_buf_t aUp[1];
    rtt_buf_t aDown[1];
} rtt_cb_t;

#define DTCM_BASE_ADDR   0x20000000u
#define DTCM_END_ADDR    0x20020000u
#define RTT_CB_ADDR      DTCM_BASE_ADDR                 /* OpenOCD: rtt setup 0x20000000 64 */
#define RTT_UP_ADDR      (DTCM_BASE_ADDR + 0x100u)
#define RTT_UP_SIZE      0x2000u                         /* 8 KB */
#define RTT_DOWN_ADDR    (RTT_UP_ADDR + RTT_UP_SIZE)
#define RTT_DOWN_SIZE    16u
#define PSP_GUARD_ADDR   0x20002400u                     /* 32 bytes, MPU no-access */
#define PSP_STACK_LO     (PSP_GUARD_ADDR + 32u)
#define PSP_STACK_HI     DTCM_END_ADDR

static rtt_cb_t *const s_rtt = (rtt_cb_t *)RTT_CB_ADDR;

static void rtt_init(void) {
    memset(s_rtt, 0, sizeof *s_rtt);
    s_rtt->MaxNumUpBuffers = 1;
    s_rtt->MaxNumDownBuffers = 1;
    s_rtt->aUp[0] = (rtt_buf_t){ "Terminal", (char *)RTT_UP_ADDR, RTT_UP_SIZE, 0, 0, 0 };
    s_rtt->aDown[0] = (rtt_buf_t){ "Terminal", (char *)RTT_DOWN_ADDR, RTT_DOWN_SIZE, 0, 0, 0 };
    __DMB();
    memcpy(s_rtt->acID, "SEGGER RTT", 11);   /* the ID last: the host looks for it */
    __DMB();
}

static uint32_t cycles(void) { return DWT->CYCCNT; }

/* Copies into the up buffer. When it is full (host not reading yet), waits
   up to ~2 s for room, then drops -- so a detached board never hangs. */
static void rtt_raw(const char *p, size_t n) {
    rtt_buf_t *b = &s_rtt->aUp[0];
    uint32_t waited_from = 0;
    while (n) {
        unsigned wr = b->WrOff, rd = b->RdOff;
        unsigned space = rd > wr ? rd - wr - 1 : b->SizeOfBuffer - wr + rd - 1;
        if (!space) {
            if (!waited_from) waited_from = cycles() | 1;
            if (cycles() - waited_from > 2u * SystemCoreClock) return;
            continue;
        }
        waited_from = 0;
        unsigned chunk = b->SizeOfBuffer - wr;
        if (chunk > space) chunk = space;
        if (chunk > n) chunk = (unsigned)n;
        memcpy(b->pBuffer + wr, p, chunk);
        __DMB();
        wr += chunk;
        if (wr == b->SizeOfBuffer) wr = 0;
        b->WrOff = wr;
        p += chunk;
        n -= chunk;
    }
}

/* stderr shows in red. newlib-nano writes an unbuffered stream a character
   at a time, so the colour changes only where stdout and stderr take turns. */
static int s_red;
static void console_lock(void);
static void console_unlock(void);
static void rtt_write(const char *p, size_t n) {          /* stdout, and ours */
    console_lock();
    if (s_red) { rtt_raw("[0m", 4); s_red = 0; }
    rtt_raw(p, n);
    console_unlock();
}
static void rtt_write_err(const char *p, size_t n) {
    console_lock();
    if (!s_red) { rtt_raw("[31m", 5); s_red = 1; }
    rtt_raw(p, n);
    console_unlock();
}

static void rtt_puts(const char *s) { rtt_write(s, strlen(s)); }

#include <stdarg.h>
static void rtt_printf(const char *fmt, ...) {
    char buf[200];
    va_list ap;
    va_start(ap, fmt);
    int n = vsnprintf(buf, sizeof buf, fmt, ap);
    va_end(ap);
    if (n > 0) rtt_write(buf, (size_t)(n < (int)sizeof buf ? n : (int)sizeof buf - 1));
}

/* ======================================================================
   newlib syscalls
   ====================================================================== */
extern char end;        /* linker: end of .bss */
extern char _estack;    /* linker: top of RAM (main stack, used by handlers) */
#define MSP_RESERVE (8 * 1024)
static char *s_brk = &end;

void *_sbrk(ptrdiff_t incr) {
    char *prev = s_brk;
    if (s_brk + incr > &_estack - MSP_RESERVE) { errno = ENOMEM; return (void *)-1; }
    s_brk += incr;
    return prev;
}
/* fds 0-2 are the console; 3 and up are files in the RAM tree (mg_fs.c).
   stderr shows in red, so diagnostics and timings stand apart from output. */
#define FS_FD(fd) ((fd) - 3)
int _write(int fd, const char *p, int n) {
    if (fd == 1) { rtt_write(p, (size_t)n); return n; }
    if (fd == 2) { rtt_write_err(p, (size_t)n); return n; }
    if (fd >= 3) return (int)mgfs_write(FS_FD(fd), p, (size_t)n);
    errno = EBADF;
    return -1;
}
/* newlib-nano, built for size, writes fwrite's and fputs's bytes one at a
   time through the stream's one-byte buffer: two tasks printing at once
   overwrote each other's bytes. On the console, each call is one write (under
   the console lock), as a desktop's unbuffered stdout does. The build wraps
   both (-Wl,--wrap). */
size_t __real_fwrite(const void *p, size_t size, size_t n, FILE *f);
int __real_fputs(const char *str, FILE *f);
static int console_fd(FILE *f) {
    int fd = f ? f->_file : -1;
    if (fd != 1 && fd != 2) return -1;
    if (!(f->_flags & __SNBF)) fflush(f);
    return fd;
}
size_t __wrap_fwrite(const void *p, size_t size, size_t n, FILE *f) {
    int fd = console_fd(f);
    if (fd < 0) return __real_fwrite(p, size, n, f);
    if (size && n) _write(fd, p, (int)(size * n));
    return n;
}
int __wrap_fputs(const char *str, FILE *f) {
    int fd = console_fd(f);
    if (fd < 0) return __real_fputs(str, f);
    _write(fd, str, (int)strlen(str));
    return 0;
}
int _read(int fd, char *p, int n) {
    if (fd >= 3) return (int)mgfs_read(FS_FD(fd), p, (size_t)n);
    return 0;                                   /* the console has no input */
}
int _close(int fd) {
    if (fd >= 3) return mgfs_close(FS_FD(fd));
    return 0;
}
int _fstat(int fd, struct stat *st) {
    if (fd >= 3) return mgfs_fstat(FS_FD(fd), st);
    memset(st, 0, sizeof *st);
    st->st_mode = S_IFCHR;
    return 0;
}
int _isatty(int fd) { return fd <= 2; }
int _lseek(int fd, int off, int whence) {
    if (fd >= 3) return (int)mgfs_lseek(FS_FD(fd), off, whence);
    return 0;
}
int _kill(int pid, int sig) { (void)pid; (void)sig; errno = EINVAL; return -1; }
int _getpid(void) { return 1; }
/* os.random_seed and os.random_bytes ask for the system's entropy (Goose
   2026.5). The port has none to give yet (the RNG peripheral isn't set up),
   so it says so: random_bytes returns false and random_seed mixes the
   clocks, as it did before. newlib declares getentropy but leaves its
   _getentropy to the system, which a program then failed to link without. */
int getentropy(void *buf, size_t n) { (void)buf; (void)n; errno = ENOSYS; return -1; }
/* newlib-nano's aligned_alloc, which the runtime's thread blocks come from
   (gs_aligned_calloc, Goose 2026.5), is posix_memalign, which nano leaves
   out; its memalign is there, and free takes back what it gives. */
int posix_memalign(void **out, size_t align, size_t n) {
    if (!align || (align & (align - 1)) || align % sizeof(void *)) return EINVAL;
    void *p = memalign(align, n);
    if (!p) return ENOMEM;
    *out = p;
    return 0;
}
int _open(const char *path, int flags, int mode) {
    (void)mode;
    int fd = mgfs_open(path, flags);
    return fd < 0 ? -1 : fd + 3;
}
int fsync(int fd) { (void)fd; return 0; }
/* Only the runtime's stdin reads take these, and only the program's task
   reads stdin, so they have nothing to exclude. */
void flockfile(FILE *f) { (void)f; }
void funlockfile(FILE *f) { (void)f; }

static volatile int s_ended;
static void reap_workers(void);
static volatile int s_workers, s_spawned;   /* worker tasks alive, and ever (Threads) */
static int check_canaries(void);
static int s_unguarded_max;
static void report_end(const char *how, int code) {
    /* The program has ended: no other task runs again. Workers that ended
       before it are freed first, so the heap figure below is what's left. */
    if (xTaskGetSchedulerState() == taskSCHEDULER_RUNNING && __get_IPSR() == 0) {
        if (s_spawned) reap_workers();
        vTaskSuspendAll();
    }
    fflush(stdout);
    fflush(stderr);
    struct mallinfo mi = mallinfo();
    if (code == 0 && check_canaries()) { how = "ended by a fault"; code = -1; }
    rtt_printf("\n[microgoose] program %s with code %d (heap in use %u", how, code,
               (unsigned)mi.uordblks);
    if (s_unguarded_max)
        rtt_printf("; %d data stacks beyond the MPU's 14 guard regions were canary-checked",
                   s_unguarded_max);
    rtt_puts(")\n");
    s_ended = 1;
}

extern const unsigned char mg_stack_report_on;     /* the program's C: --stack-report */
void mg_stack_report(void);
void _exit(int code) {
    if (mg_stack_report_on && xTaskGetSchedulerState() == taskSCHEDULER_RUNNING && __get_IPSR() == 0)
        mg_stack_report();
    report_end("exited", code);
    for (;;) __WFI();
}

/* ======================================================================
   Time
   ====================================================================== */
/* The time since the DWT counter started, kept as seconds, the microseconds
   in the second and the cycles past the microsecond. Every read moves it
   forward by the cycles the 32-bit counter has counted since the last one,
   with one 32-bit division. The counter wraps every ~10.7 s at 400 MHz;
   SysTick reads the time every 1 ms, so no wrap is ever missed.

   A 64-bit count of cycles would have to be divided to become a time, and
   this core divides 64 bits in software: 72 cycles for one division, and
   mg_micros() made three (docs/benchmarks/optimizations.md, section 7).

   time_now() gives the seconds and the microseconds through its pointers
   and returns the cycles. It is inline and hands back plain integers. Its
   first version built the three in a struct and returned that: this code
   is built with -fno-tree-sra, GCC copied the struct through the stack,
   and a read of micros() took 70 cycles against 50. */
static struct { uint32_t last, cyc, usec, sec; } s_t;
static inline __attribute__((always_inline)) uint32_t time_now(uint32_t *sec, uint32_t *usec) {
    uint32_t per_us = SystemCoreClock / 1000000u;
    uint32_t primask = __get_PRIMASK();
    __disable_irq();
    uint32_t c = DWT->CYCCNT;
    uint32_t d = c - s_t.last + s_t.cyc, s = s_t.sec, u = s_t.usec;
    s_t.last = c;
    if (d >= per_us) {
        uint32_t q = d / per_us;
        d -= q * per_us;
        u += q;
        while (u >= 1000000u) { u -= 1000000u; s++; }
        s_t.usec = u;
        s_t.sec = s;
    }
    s_t.cyc = d;
    __set_PRIMASK(primask);
    *sec = s;
    *usec = u;
    return d;
}

/* SysTick calls this every 1 ms, before it reads the time.

   Renode has no model of the cycle counter: in the emulator CYCCNT reads
   the same value for ever, so the time above stood still, and delay_ms()
   and every wait with a timeout never returned. A counter that hasn't
   moved since the last read isn't counting, so here the tick moves the
   time on itself, by its millisecond: the emulator's clock steps 1 ms at
   a time, in step with millis(). On a board the counter has always moved,
   and the time comes from it alone, as before.

   It keeps no flag of its own. A first version did, set at start-up: that
   one byte moved s_t by 4 bytes, and a read of micros() on the board took
   49,870 cycles per 1,000 against 49,746
   (bench/results/probes/20261203-h7-renode-clock). */
static inline void time_tick(void) {
    if (DWT->CYCCNT != s_t.last) return;
    uint32_t primask = __get_PRIMASK();
    __disable_irq();
    s_t.usec += 1000u;
    if (s_t.usec >= 1000000u) { s_t.usec -= 1000000u; s_t.sec++; }
    __set_PRIMASK(primask);
}

/* The counter starts here, from 0 (main). */
static void time_start(void) {
    uint32_t primask = __get_PRIMASK();
    __disable_irq();
    DWT->CYCCNT = 0;
    DWT->CTRL |= DWT_CTRL_CYCCNTENA_Msk;
    s_t.last = s_t.cyc = s_t.usec = s_t.sec = 0;
    __set_PRIMASK(primask);
}

static int64_t now_us(void) {
    uint32_t sec, usec;
    (void)time_now(&sec, &usec);
    return (int64_t)((uint64_t)sec * 1000000u + usec);
}

/* All the cycles counted, for waits shorter than a microsecond can say. */
static uint64_t cycles64(void) {
    uint32_t sec, usec, cyc = time_now(&sec, &usec);
    return ((uint64_t)sec * 1000000u + usec) * (SystemCoreClock / 1000000u) + cyc;
}

int clock_gettime(clockid_t id, struct timespec *ts) {
    (void)id;
    uint32_t sec, usec, cyc = time_now(&sec, &usec);
    ts->tv_sec = (time_t)sec;
    ts->tv_nsec = (long)(usec * 1000u + cyc * 1000u / (SystemCoreClock / 1000000u));
    return 0;
}

/* Waits n cycles, sleeping (WFI, woken at least by the 1 ms tick) until the
   last millisecond, then spinning. HAL_Delay waits a tick longer than asked. */
static void sleep_cycles(uint64_t n) {
    uint64_t per_ms = SystemCoreClock / 1000u;
    uint64_t end = cycles64() + n;
    /* With workers, block for all but the last 1 to 2 ms, so they run. */
    if (s_workers && xTaskGetSchedulerState() == taskSCHEDULER_RUNNING && n / per_ms >= 3)
        vTaskDelay((TickType_t)(n / per_ms - 1));
    for (uint64_t now; (now = cycles64()) < end;)
        if (end - now > per_ms && !s_workers) __WFI();
}

int nanosleep(const struct timespec *req, struct timespec *rem) {
    uint64_t us = (uint64_t)req->tv_sec * 1000000u + (uint64_t)req->tv_nsec / 1000u;
    sleep_cycles(us * (SystemCoreClock / 1000000u));
    if (rem) rem->tv_sec = 0, rem->tv_nsec = 0;
    return 0;
}

/* ======================================================================
   Data stacks with MPU guards
   ====================================================================== */
#define GUARD_BYTES 32u
#define MPU_FIRST_GUARD 2u       /* region 0: none; 1: PSP stack guard */
#define MPU_REGIONS 16u
#define MAX_GUARDS 64
#define CANARY 0xA5u

/* The first 14 data stacks get an MPU no-access region over their guard (the
   first stray store faults); any more get a canary, checked every 100 ms and
   at exit, as on the ESP32-S3. */
typedef struct { uint8_t *base; uint8_t *guard; size_t usable; int region; void *owner; } guard_t;
static guard_t s_guards[MAX_GUARDS];
static int s_nguards;

/* ---- the stack report (microgoose --stack-report) ---------------------------
   The program's C says whether it was built with the option. With it, every
   data stack is filled with a pattern when it is reserved, and how far each
   was written is read back: when a worker ends, when the program ends, and
   at stack_report(). Native stacks need no fill: FreeRTOS fills each task's
   stack when it creates it (configUSE_TRACE_FACILITY). A worker's is read
   as it ends, which the option turns on too; without it the report has the
   main program's native stack alone. */
#define STACK_FILL 0xC3u
#define NATIVE_FILL 0xA5u           /* tasks.c's tskSTACK_FILL_BYTE */
extern const unsigned char mg_stack_report_on;
static void *s_main_task;
static uint32_t s_wrk_started, s_wrk_data_max, s_wrk_data_size, s_wrk_native_max, s_wrk_native_size;

/* A data stack grows up from its base; a native stack down to its lowest byte. */
static uint32_t data_written(const uint8_t *base, size_t usable) {
    size_t n = usable;
    while (n && base[n - 1] == STACK_FILL) n--;
    return (uint32_t)n;
}
static uint32_t native_used(const uint8_t *lo, size_t bytes) {
    size_t n = 0;
    while (n < bytes && lo[n] == NATIVE_FILL) n++;
    return (uint32_t)(bytes - n);
}

static void mpu_set(uint32_t region, uint32_t addr, int enable) {
    MPU->RNR = region;
    if (!enable) { MPU->RASR = 0; MPU->RBAR = 0; return; }
    MPU->RBAR = addr & MPU_RBAR_ADDR_Msk;
    /* 32 bytes (SIZE = 4), no access (AP = 0), execute-never, enabled. */
    MPU->RASR = (1u << MPU_RASR_XN_Pos) | (0u << MPU_RASR_AP_Pos) |
                (4u << MPU_RASR_SIZE_Pos) | MPU_RASR_ENABLE_Msk;
    __DSB();
    __ISB();
}

/* Workers' native stacks take MPU guards from the same regions (Threads). */
#define MAX_NATIVE 16
typedef struct { void *task; uint32_t lo; int region; } native_t;
static native_t s_native[MAX_NATIVE];
static uint32_t crit_enter(void);
static void crit_exit(uint32_t k);

static int mpu_region_free(int r) {
    for (int j = 0; j < s_nguards; j++) if (s_guards[j].region == r) return 0;
    for (int j = 0; j < MAX_NATIVE; j++) if (s_native[j].task && s_native[j].region == r) return 0;
    return 1;
}

void *mmap(void *addr, size_t len, int prot, int flags, int fd, off_t off) {
    (void)addr; (void)prot; (void)fd; (void)off;
    if (!(flags & MAP_ANONYMOUS) || (flags & MAP_FIXED)) { errno = ENOTSUP; return MAP_FAILED; }
    uint8_t *p = memalign(GUARD_BYTES, len);   /* len = usable + GS_STACK_GAP (32) */
    if (!p) { errno = ENOMEM; return MAP_FAILED; }
    if (mg_stack_report_on) memset(p, STACK_FILL, len);
    uint32_t k = crit_enter();
    if (s_nguards < MAX_GUARDS)
        s_guards[s_nguards++] = (guard_t){ p, NULL, len, -1, xTaskGetCurrentTaskHandle() };
    crit_exit(k);
    return p;
}

int mprotect(void *addr, size_t len, int prot) {
    (void)len;
    if (prot != PROT_NONE) return 0;
    uint32_t k = crit_enter();
    for (int i = 0; i < s_nguards; i++) {
        guard_t *g = &s_guards[i];
        if ((uint8_t *)addr >= g->base && (uint8_t *)addr < g->base + g->usable) {
            g->guard = (uint8_t *)(((uintptr_t)addr + GUARD_BYTES - 1) & ~(uintptr_t)(GUARD_BYTES - 1));
            g->usable = (size_t)((uint8_t *)addr - g->base);
            for (uint32_t r = MPU_FIRST_GUARD; r < MPU_REGIONS; r++)
                if (mpu_region_free((int)r)) { g->region = (int)r; mpu_set(r, (uint32_t)g->guard, 1); break; }
            if (g->region < 0) {
                memset(g->guard, CANARY, GUARD_BYTES);
                int n = 0;
                for (int j = 0; j < s_nguards; j++) n += s_guards[j].guard && s_guards[j].region < 0;
                if (n > s_unguarded_max) s_unguarded_max = n;
            }
            break;
        }
    }
    crit_exit(k);
    return 0;
}

int munmap(void *addr, size_t len) {
    (void)len;
    guard_t gone = {0};
    uint32_t k = crit_enter();
    for (int i = 0; i < s_nguards; i++) {
        if (s_guards[i].base == addr) {
            if (s_guards[i].region >= 0) mpu_set((uint32_t)s_guards[i].region, 0, 0);
            gone = s_guards[i];
            s_guards[i] = s_guards[--s_nguards];
            break;
        }
    }
    crit_exit(k);
    if (mg_stack_report_on && gone.base && gone.owner != s_main_task) {    /* a worker's, as it ends */
        uint32_t w = data_written(gone.base, gone.usable);
        k = crit_enter();
        if (w > s_wrk_data_max) s_wrk_data_max = w;
        if (gone.usable > s_wrk_data_size) s_wrk_data_size = (uint32_t)gone.usable;
        crit_exit(k);
    }
    free(addr);
    return 0;
}

int madvise(void *a, size_t l, int adv) { (void)a; (void)l; (void)adv; return 0; }

static void mpu_init(void) {
    MPU->CTRL = 0;
    for (uint32_t r = 0; r < MPU_REGIONS; r++) mpu_set(r, 0, 0);
    mpu_set(1, PSP_GUARD_ADDR, 1);                         /* below the Goose native stack */
    MPU->CTRL = MPU_CTRL_PRIVDEFENA_Msk | MPU_CTRL_ENABLE_Msk;   /* default map elsewhere */
    SCB->SHCSR |= SCB_SHCSR_MEMFAULTENA_Msk | SCB_SHCSR_BUSFAULTENA_Msk | SCB_SHCSR_USGFAULTENA_Msk;
    __DSB();
    __ISB();
}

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
    rtt_printf("\ngoose runtime error: data stack overflow (the %u-byte data stack at %p "
               "ran past its end; raise --reserve, or --worker-reserve for a worker's)\n",
               (unsigned)g->usable, g->base);
    return 1;
}

/* setjmp and longjmp with the FPU's callee-saved registers (see
   mg_baremetal.h): r4-r11, sp and lr, then d8-d15. sp goes through ip,
   since Thumb-2 can't store or load it in a register list. */
__attribute__((naked, returns_twice)) int mg_setjmp(mg_jmp_buf env) {
    (void)env;
    __asm volatile("mov    ip, sp\n"
                   "stmia  r0!, {r4-r11, ip, lr}\n"
                   "vstmia r0, {d8-d15}\n"
                   "movs   r0, #0\n"
                   "bx     lr\n");
}

__attribute__((naked, noreturn)) void mg_longjmp(mg_jmp_buf env, int val) {
    (void)env;
    (void)val;
    __asm volatile("ldmia  r0!, {r4-r11, ip, lr}\n"
                   "vldmia r0, {d8-d15}\n"
                   "mov    sp, ip\n"
                   "movs   r0, r1\n"           /* setjmp returns val, or 1 for 0 */
                   "it     eq\n"
                   "moveq  r0, #1\n"
                   "bx     lr\n");
}

static int native_guard_hit(uint32_t addr);
static void fault_report(const char *kind) {
    uint32_t cfsr = SCB->CFSR, mmfar = SCB->MMFAR;
    int mmarvalid = (cfsr & SCB_CFSR_MMARVALID_Msk) != 0;
    /* Stacking an exception frame, or its FPU part later (lazily), into a guard. */
    int stacking = (cfsr & (SCB_CFSR_MSTKERR_Msk | SCB_CFSR_MUNSTKERR_Msk | SCB_CFSR_MLSPERR_Msk)) != 0;
    if ((mmarvalid && native_guard_hit(mmfar)) || stacking) {
        rtt_puts("\ngoose runtime error: native call stack overflow\n");
    } else if (mmarvalid) {
        for (int i = 0; i < s_nguards; i++) {
            guard_t *g = &s_guards[i];
            if (g->guard && mmfar >= (uint32_t)g->guard && mmfar < (uint32_t)g->guard + GUARD_BYTES) {
                rtt_printf("\ngoose runtime error: data stack overflow (the %u-byte data stack at %p "
                           "is full; raise --reserve, or --worker-reserve for a worker's)\n",
                           (unsigned)g->usable, g->base);
                goto done;
            }
        }
        rtt_printf("\n%s: access to 0x%08lx (CFSR 0x%08lx)\n", kind, mmfar, cfsr);
    } else {
        rtt_printf("\n%s (CFSR 0x%08lx, HFSR 0x%08lx, BFAR 0x%08lx)\n", kind, cfsr, SCB->HFSR, SCB->BFAR);
    }
done:
    report_end("ended by a fault", -1);
    for (;;) {}
}

void MemManage_Handler(void) { fault_report("MemManage fault"); }
void HardFault_Handler(void) { fault_report("HardFault"); }
void BusFault_Handler(void) { fault_report("BusFault"); }
void UsageFault_Handler(void) { fault_report("UsageFault"); }
extern void xPortSysTickHandler(void);
void SysTick_Handler(void) {
    HAL_IncTick();
    time_tick();
    (void)now_us();
    if (xTaskGetSchedulerState() != taskSCHEDULER_NOT_STARTED) xPortSysTickHandler();
    static uint32_t n;
    /* The program is interrupted here, so its stacks hold still for the check. */
    if (++n % 100 == 0 && !s_ended && broken_canary()) {
        __disable_irq();
        check_canaries();
        report_end("ended by a fault", -1);
        for (;;) {}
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
int pause(void) { for (;;) __WFI(); }

void *dlopen(const char *f, int m) { (void)f; (void)m; return NULL; }
void *dlsym(void *h, const char *n) { (void)h; (void)n; return NULL; }
int dlclose(void *h) { (void)h; return 0; }
char *dlerror(void) { return (char *)"MicroGoose has no dynamic libraries"; }


/* ======================================================================
   Threads: FreeRTOS tasks behind the pthread calls the runtime makes
   ====================================================================== */
/* Every Goose thread is a task at one priority, sharing the CPU in 1 ms time
   slices. The program's own task runs on the DTCM stack (its MPU guard is
   below it); a worker's stack comes from the heap, with an MPU guard at its
   end while a region is free. While no worker is alive, the waits and sleeps
   below behave exactly as they did before there were threads. */
#define WORKER_STACK (16 * 1024)    /* bytes, as on the ESP32s */
#define GOOSE_PRIO   1

static SemaphoreHandle_t s_console;     /* one print at a time */

static int rtos_running(void) { return xTaskGetSchedulerState() == taskSCHEDULER_RUNNING; }
static int in_isr(void) { return __get_IPSR() != 0; }

/* Critical sections that also work before the scheduler starts (FreeRTOS's
   own keep interrupts masked until then). */
static uint32_t crit_enter(void) {
    if (xTaskGetSchedulerState() == taskSCHEDULER_NOT_STARTED || in_isr()) {
        uint32_t m = __get_PRIMASK();
        __disable_irq();
        return m | 2u;
    }
    taskENTER_CRITICAL();
    return 0;
}
static void crit_exit(uint32_t k) {
    if (k & 2u) __set_PRIMASK(k & 1u);
    else taskEXIT_CRITICAL();
}

static void console_lock(void) {
    if (s_console && rtos_running() && !in_isr()) xSemaphoreTakeRecursive(s_console, portMAX_DELAY);
}
static void console_unlock(void) {
    if (s_console && rtos_running() && !in_isr()) xSemaphoreGiveRecursive(s_console);
}

/* newlib's malloc: one caller at a time (tasks only; no handler allocates).
   Suspending nests, so it pairs up even while the scheduler is suspended. */
static int tasks_on(void) { return xTaskGetSchedulerState() != taskSCHEDULER_NOT_STARTED && !in_isr(); }
void __malloc_lock(struct _reent *r) { (void)r; if (tasks_on()) vTaskSuspendAll(); }
void __malloc_unlock(struct _reent *r) { (void)r; if (tasks_on()) (void)xTaskResumeAll(); }
void *pvPortMalloc(size_t n) { return malloc(n); }
void vPortFree(void *p) { free(p); }

/* A worker's copy of the program's globals (mg_prefix.h): one heap here. */
void *mg_globals_alloc(size_t n) { return calloc(1, n); }

/* newlib-nano's memset writes a byte at a time: 2 or 3 cycles a byte,
   depending on where the linker puts it (Optimizations, sections 1 and 2).
   A spawn zeroes the worker's copy of the globals with it (calloc), 37 KB
   in the bench, and FreeRTOS fills the worker's 16 KB stack with it
   (configUSE_TRACE_FACILITY). This one writes aligned words, 32 bytes a
   loop. The attribute keeps GCC from turning its loops back into a call to
   memset. tests/stress/spawn_costs.goose times it. */
typedef uint32_t __attribute__((may_alias)) mg_word;
__attribute__((optimize("no-tree-loop-distribute-patterns")))
void *memset(void *dst, int c, size_t n) {
    uint8_t *p = dst;
    uint8_t b = (uint8_t)c;
    while (n && ((uintptr_t)p & 3u)) {
        *p++ = b;
        n--;
    }
    mg_word w = 0x01010101u * b;
    mg_word *q = (mg_word *)(void *)p;
    for (; n >= 32; n -= 32, q += 8) {
        q[0] = w; q[1] = w; q[2] = w; q[3] = w;
        q[4] = w; q[5] = w; q[6] = w; q[7] = w;
    }
    for (; n >= 4; n -= 4) *q++ = w;
    p = (uint8_t *)q;
    while (n--) *p++ = b;
    return dst;
}

/* newlib-nano's realloc, in this toolchain, copies the new size out of the
   old block when it moves one to grow it, so it reads past the old block's
   end: into the next block, and when that is a worker's stack, into the
   stack's guard, which faults. newlib fixed it in 4.0.0 ("don't read past
   source in nano_realloc"); this is the toolchain's realloc with that fix,
   which copies what the old block holds. tests/stress/realloc_copy.goose */
void *_realloc_r(struct _reent *r, void *p, size_t n) {
    if (!p) return _malloc_r(r, n);
    if (!n) {
        _free_r(r, p);
        return NULL;
    }
    size_t had = _malloc_usable_size_r(r, p);
    if (n <= had) return p;
    void *q = _malloc_r(r, n);
    if (q) {
        memcpy(q, p, had);
        _free_r(r, p);
    }
    return q;
}

/* Waiting for something an interrupt brings, in a loop that checks for it
   again. Each round arms the wait before it checks:

       for (;;) {
           IRQ_WAIT(w);
           ... check, and return if it's there ...
           irq_sleep(&w);
       }

   so an interrupt that comes between the check and the sleep still ends the
   sleep, instead of waking nobody and leaving the wait to the next 1 ms
   tick. With no worker, the sleep is WFI until any interrupt or the tick,
   skipped if a handler that ends waits (wake_waiters) ran since the arming;
   otherwise the task blocks until such a handler wakes it, or 1 ms passes,
   and other tasks run meanwhile. A task that finds all MAX_WAITERS slots
   taken isn't woken, and waits for the tick. */
#define MAX_WAITERS 8
static TaskHandle_t volatile s_waiters[MAX_WAITERS];
static volatile uint32_t s_wakes;           /* wake_waiters calls so far: it only has to change */

typedef struct { int slot; uint32_t wakes; } irq_wait_t;

static irq_wait_t irq_arm(void) {
    irq_wait_t w = { -1, s_wakes };
    if (!s_workers || !rtos_running()) return w;
    TaskHandle_t me = xTaskGetCurrentTaskHandle();
    taskENTER_CRITICAL();
    for (int i = 0; i < MAX_WAITERS; i++)
        if (!s_waiters[i]) { s_waiters[i] = me; w.slot = i; break; }
    taskEXIT_CRITICAL();
    return w;
}

static void irq_disarm(irq_wait_t *w) {
    if (w->slot >= 0) s_waiters[w->slot] = NULL;
    w->slot = -1;
}
/* Arms a wait, disarmed when `w` goes out of scope. */
#define IRQ_WAIT(w) irq_wait_t w __attribute__((cleanup(irq_disarm))) = irq_arm()

/* A thread's own priority, in steps above GOOSE_PRIO: task_priority().
   The kernel has four priorities (FreeRTOSConfig.h): the idle task's 0,
   GOOSE_PRIO, one step up, and one more for a wait's boost below. */
#define PRIO_UP_MAX 1
#define MAX_RAISED 8
static TaskHandle_t s_raised[MAX_RAISED];       /* the threads one step up */
static UBaseType_t prio_up(TaskHandle_t t) {
    for (int i = 0; i < MAX_RAISED; i++) if (s_raised[i] == t) return 1;
    return 0;
}
/* False if `up` is asked for and the table is full. */
static int prio_note(TaskHandle_t t, int up) {
    int at = -1;
    taskENTER_CRITICAL();
    for (int i = 0; i < MAX_RAISED; i++) {
        if (s_raised[i] == t) { at = i; break; }
        if (!s_raised[i] && at < 0) at = i;
    }
    if (at >= 0) s_raised[at] = up ? t : NULL;
    taskEXIT_CRITICAL();
    return at >= 0 || !up;
}

/* Back to the thread's own priority after a wait, keeping the CPU. Lowering the running
   task's priority yields, and puts the task behind the others of
   GOOSE_PRIO: the next of them then has the CPU until the next tick, and
   the wait ends a tick late. That happens when the task didn't block (the
   interrupt came after irq_arm, so ulTaskNotifyTake returned at once), and
   when it did but two or more other tasks are ready. The yield is a PendSV,
   held pending inside the critical section, so it's dropped there; unless
   a task above GOOSE_PRIO is ready, which can only be another waiter, woken
   while this one had the CPU. */
static void unboost(void) {
    TaskHandle_t me = xTaskGetCurrentTaskHandle();
    UBaseType_t mine = GOOSE_PRIO + prio_up(me);
    taskENTER_CRITICAL();
    vTaskPrioritySet(NULL, mine);
    int above = 0;
    for (int i = 0; i < MAX_WAITERS; i++) {
        TaskHandle_t t = s_waiters[i];
        if (t && t != me && uxTaskPriorityGet(t) > mine && eTaskGetState(t) == eReady)
            above = 1;
    }
    if (!above) SCB->ICSR = SCB_ICSR_PENDSVCLR_Msk;
    taskEXIT_CRITICAL();
}

static void irq_sleep(irq_wait_t *w) {
    if (!s_workers || !rtos_running()) {
        /* With interrupts masked, one that comes still ends the WFI, and
           its handler runs when they're unmasked. */
        uint32_t primask = __get_PRIMASK();
        __disable_irq();
        if (s_wakes == w->wakes) __WFI();
        __set_PRIMASK(primask);
    } else {
        /* One priority up while it waits, so the interrupt that ends the wait
           switches to it at once instead of at the next time slice. If a
           handler notified the task since irq_arm, this returns at once. */
        vTaskPrioritySet(NULL, GOOSE_PRIO + prio_up(xTaskGetCurrentTaskHandle()) + 1);
        ulTaskNotifyTake(pdTRUE, 1);
        unboost();
    }
    irq_disarm(w);
}

/* HAL calls from different tasks take turns: one recursive lock, taken
   only while a worker is alive and never held across a wait (uart_read,
   can_send's wait for room, can_receive, event_wait, delay_ms), so a task
   waiting never holds up another's calls. It also covers state shared
   between buses, such as the GPIO and clock-enable registers. */
static SemaphoreHandle_t s_hal;
static int hal_lock(void) {
    if (!s_workers || !s_hal || !rtos_running() || in_isr()) return 0;
    xSemaphoreTakeRecursive(s_hal, portMAX_DELAY);
    return 1;
}
static void hal_unlock_at_exit(int *held) { if (*held) xSemaphoreGiveRecursive(s_hal); }
#define HAL_GUARD() int hal_held_ __attribute__((cleanup(hal_unlock_at_exit), unused)) = hal_lock()

/* At the end of an interrupt handler that may end a wait. */
static void wake_waiters(void) {
    BaseType_t woken = pdFALSE;
    s_wakes++;
    for (int i = 0; i < MAX_WAITERS; i++) {
        TaskHandle_t t = s_waiters[i];
        if (t) vTaskNotifyGiveFromISR(t, &woken);
    }
    portYIELD_FROM_ISR(woken);
}

/* Goose's thread-locals. GCC on this target emulates TLS through these two
   calls; libgcc's own versions keep a single copy (no threads), so here each
   task has its own array of the variables, in its FreeRTOS TLS slot. */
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

/* An MPU guard at a worker's stack end, while a region is free. */

static void native_guard_add(void *t, uint32_t lo) {
    uint32_t k = crit_enter();
    for (int i = 0; i < MAX_NATIVE; i++) {
        if (s_native[i].task) continue;
        s_native[i] = (native_t){ t, lo, -1 };
        for (uint32_t r = MPU_FIRST_GUARD; r < MPU_REGIONS; r++)
            if (mpu_region_free((int)r)) { s_native[i].region = (int)r; mpu_set(r, lo, 1); break; }
        break;
    }
    crit_exit(k);
}

static void native_guard_drop(void *t) {
    uint32_t k = crit_enter();
    for (int i = 0; i < MAX_NATIVE; i++) {
        if (s_native[i].task != t) continue;
        if (s_native[i].region >= 0) mpu_set((uint32_t)s_native[i].region, 0, 0);
        s_native[i] = (native_t){ NULL, 0, -1 };
    }
    crit_exit(k);
}

static int native_guard_hit(uint32_t addr) {
    if (addr >= PSP_GUARD_ADDR && addr < PSP_GUARD_ADDR + GUARD_BYTES) return 1;
    for (int i = 0; i < MAX_NATIVE; i++)
        if (s_native[i].task && addr >= s_native[i].lo && addr < s_native[i].lo + GUARD_BYTES) return 1;
    return 0;
}

/* A worker's task, stack and TCB are ours (static allocation), so they're
   freed here rather than by the idle task, which never runs while some task
   computes. A worker that has finished suspends itself; the next wait that
   wakes (thread_wait's, a queue's), the next spawn or the idle task deletes
   it and frees its memory. */
typedef struct worker {
    struct worker *next;
    TaskHandle_t task;
    StaticTask_t tcb;
    StackType_t *stack;
    size_t bytes;               /* of native stack */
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
        free(w->stack);
        free(w);
    }
}

static void worker_main(void *p) {
    worker_t *w = p;
    w->fn(w->arg);
    if (mg_stack_report_on) {
        /* its lowest GUARD_BYTES may be an MPU guard: a read there faults */
        uint32_t used = native_used((const uint8_t *)w->stack + GUARD_BYTES, w->bytes - GUARD_BYTES);
        taskENTER_CRITICAL();
        if (used > s_wrk_native_max) s_wrk_native_max = used;
        if (w->bytes > s_wrk_native_size) s_wrk_native_size = (uint32_t)w->bytes;
        taskEXIT_CRITICAL();
    }
    prio_note(xTaskGetCurrentTaskHandle(), 0);      /* its handle may be another task's later */
    emutls_free();
    native_guard_drop(w);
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
    bytes = (bytes + 7) & ~(size_t)7;
    worker_t *w = calloc(1, sizeof *w);
    StackType_t *stack = memalign(GUARD_BYTES, bytes);
    if (!w || !stack) { free(w); free(stack); return EAGAIN; }
    s_wrk_started++;
    w->bytes = bytes;
    w->stack = stack;
    w->fn = fn;
    w->arg = arg;
    __atomic_add_fetch(&s_workers, 1, __ATOMIC_SEQ_CST);
    s_spawned = 1;
    vTaskSuspendAll();          /* its guard is in place before it runs */
    w->task = xTaskCreateStatic(worker_main, "goose", (uint32_t)(bytes / sizeof(StackType_t)), w,
                                GOOSE_PRIO, stack, &w->tcb);
    native_guard_add(w, (uint32_t)stack);
    taskENTER_CRITICAL();
    w->next = s_worker_list;
    s_worker_list = w;
    taskEXIT_CRITICAL();
    xTaskResumeAll();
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
/* thread_wait wakes from a wait once a worker has finished: free what has
   finished now, rather than at the next spawn or when the idle task gets
   to run, so a burst of workers isn't held after it's waited for. */
void mg_port_after_wait(void) { if (s_finished) reap_workers(); }
int pthread_condattr_init(pthread_condattr_t *a) { (void)a; return 0; }
int pthread_condattr_destroy(pthread_condattr_t *a) { (void)a; return 0; }
int pthread_condattr_setclock(pthread_condattr_t *a, int c) { (void)a; (void)c; return 0; }

/* The kernel's hooks. */
void vApplicationIdleHook(void) {
    if (s_worker_list) reap_workers();
    __WFI();
}
void vApplicationStackOverflowHook(TaskHandle_t t, char *name) {
    (void)t; (void)name;
    __disable_irq();
    rtt_puts("\ngoose runtime error: native call stack overflow\n");
    report_end("ended by a fault", -1);
    for (;;) {}
}
void mg_rtos_assert(const char *file, int line) {
    __disable_irq();
    rtt_printf("\nFreeRTOS assert at %s:%d\n", file, line);
    report_end("ended by a fault", -1);
    for (;;) {}
}
void vApplicationGetIdleTaskMemory(StaticTask_t **tcb, StackType_t **stack, uint32_t *words) {
    static StaticTask_t s_idle_tcb;
    static StackType_t s_idle_stack[configMINIMAL_STACK_SIZE];
    *tcb = &s_idle_tcb;
    *stack = s_idle_stack;
    *words = configMINIMAL_STACK_SIZE;
}

/* ARMv7-M has no 64-bit exclusive access: do it with interrupts masked. */
uint64_t __atomic_fetch_add_8(volatile void *p, uint64_t v, int order) {
    (void)order;
    uint32_t primask = __get_PRIMASK();
    __disable_irq();
    uint64_t old = *(volatile uint64_t *)p;
    *(volatile uint64_t *)p = old + v;
    __set_PRIMASK(primask);
    return old;
}

/* ======================================================================
   HAL exposed to Goose (same C names as the ESP32 port; see lib/mcu.goose)
   ====================================================================== */
void mg_delay_ms(int32_t ms) { if (ms > 0) sleep_cycles((uint64_t)ms * (SystemCoreClock / 1000u)); }
int64_t mg_millis(void) { return (int64_t)HAL_GetTick(); }
int64_t mg_micros(void) { return now_us(); }
void mg_yield(void) { if (rtos_running()) taskYIELD(); }

static GPIO_TypeDef *port_of(int32_t pin) {
    static GPIO_TypeDef *const ports[] = { GPIOA, GPIOB, GPIOC, GPIOD, GPIOE };
    if (pin < 0) return NULL;              /* -1 / 16 is 0 in C */
    int k = pin / 16;
    if (k >= 5) return NULL;
    RCC->AHB4ENR |= 1u << k;   /* GPIOxEN bits are 0..10 in port order */
    (void)RCC->AHB4ENR;
    return ports[k];
}
void mg_pin_output(int32_t pin) {
    HAL_GUARD();
    GPIO_TypeDef *g = port_of(pin);
    if (!g) return;
    GPIO_InitTypeDef c = { .Pin = 1u << (pin % 16), .Mode = GPIO_MODE_OUTPUT_PP,
                           .Pull = GPIO_NOPULL, .Speed = GPIO_SPEED_FREQ_LOW };
    HAL_GPIO_Init(g, &c);
}
void mg_pin_input(int32_t pin, int32_t pull) {
    HAL_GUARD();
    GPIO_TypeDef *g = port_of(pin);
    if (!g) return;
    GPIO_InitTypeDef c = { .Pin = 1u << (pin % 16), .Mode = GPIO_MODE_INPUT,
                           .Pull = pull == 1 ? GPIO_PULLUP : pull == 2 ? GPIO_PULLDOWN : GPIO_NOPULL };
    HAL_GPIO_Init(g, &c);
}
void mg_pin_write(int32_t pin, int32_t level) {
    GPIO_TypeDef *g = port_of(pin);
    if (g) HAL_GPIO_WritePin(g, (uint16_t)(1u << (pin % 16)), level ? GPIO_PIN_SET : GPIO_PIN_RESET);
}
int32_t mg_pin_read(int32_t pin) {
    GPIO_TypeDef *g = port_of(pin);
    return g ? (int32_t)HAL_GPIO_ReadPin(g, (uint16_t)(1u << (pin % 16))) : -1;
}
/* ---- ADC and DAC --------------------------------------------------------
   ADC1 reads the pins, 16 bits. ADC3 reads the chip's own VREFINT, which
   with its factory calibration gives VDDA (the reference every reading is
   relative to), and its temperature sensor.

   Clock: the bus clock (AHB, 200 MHz) / 4, synchronous: 50 MHz, which the
   rev V chips (REV_ID 0x2003, all current ones) take. Rev Y chips (before
   2019) are rated for 36 MHz and are untested. per_ck (the HSI) as an
   asynchronous clock left calibration hanging on a rev V chip.

   Every wait gives up after 10 ms, so a chip (or an emulator) whose ADC
   never answers reads -1 instead of hanging. Single-threaded: no locks. */
typedef struct { union { uint16_t *data; uint64_t data__mgpad; }; int64_t len; }
    __attribute__((packed)) mg_sl_u16;   /* Goose's sl_u16: see microgoose.h */
typedef struct { union { uint8_t *data; uint64_t data__mgpad; }; int64_t len; }
    __attribute__((packed)) mg_sl_u8;    /* Goose's sl_u8 */
typedef struct { union { int16_t *data; uint64_t data__mgpad; }; int64_t len; }
    __attribute__((packed)) mg_sl_i16;   /* Goose's sl_i16 */
typedef struct { union { int32_t *data; uint64_t data__mgpad; }; int64_t len; }
    __attribute__((packed)) mg_sl_i32;   /* Goose's sl_i32 */

#define ADC_SMP_PIN  5u   /* 64.5 cycles: sources up to a few kOhm */
#define ADC_SMP_INT  7u   /* 810.5 cycles: VREFINT and the sensor need > 9 us */
#define ADC_FULL     65535
static int8_t s_adc1, s_adc3;         /* 0 not tried, 1 running, -1 failed */
static int32_t s_vdda_mv = 3300;      /* until ADC3 has measured it */

static int adc_wait(volatile uint32_t *reg, uint32_t mask, uint32_t want) {
    uint32_t t0 = HAL_GetTick();
    while ((*reg & mask) != want)
        if (HAL_GetTick() - t0 > 10) return 0;
    return 1;
}

static int adc_power_up(ADC_TypeDef *a) {
    int rev_v = HAL_GetREVID() > 0x1003;
    a->CR &= ~ADC_CR_DEEPPWD;
    a->CR |= ADC_CR_ADVREGEN;
    HAL_Delay(1);                                         /* > 10 us start-up */
    if (rev_v && !adc_wait(&a->ISR, ADC_ISR_LDORDY, ADC_ISR_LDORDY)) return 0;
    a->CR = (a->CR & ~ADC_CR_BOOST) | (rev_v ? ADC_CR_BOOST : ADC_CR_BOOST_0);   /* 50 MHz in */
    a->CR = (a->CR & ~ADC_CR_ADCALDIF) | ADC_CR_ADCALLIN;  /* single-ended, with linearity */
    a->CR |= ADC_CR_ADCAL;
    if (!adc_wait(&a->CR, ADC_CR_ADCAL, 0)) return 0;
    a->ISR = ADC_ISR_ADRDY;
    a->CR |= ADC_CR_ADEN;
    if (!adc_wait(&a->ISR, ADC_ISR_ADRDY, ADC_ISR_ADRDY)) return 0;
    a->CFGR = ADC_CFGR_JQDIS | ADC_CFGR_OVRMOD;   /* 16 bits, software start, one at a time */
    return 1;
}

static int adc_convert(ADC_TypeDef *a, uint32_t ch, uint32_t smp) {
    volatile uint32_t *smpr = ch < 10 ? &a->SMPR1 : &a->SMPR2;
    uint32_t sh = 3 * (ch % 10);
    a->PCSEL |= 1u << ch;
    *smpr = (*smpr & ~(7u << sh)) | (smp << sh);
    a->SQR1 = ch << ADC_SQR1_SQ1_Pos;             /* one conversion */
    a->ISR = ADC_ISR_EOC;
    a->CR |= ADC_CR_ADSTART;
    if (!adc_wait(&a->ISR, ADC_ISR_EOC, ADC_ISR_EOC)) return -1;
    return (int)(a->DR & 0xFFFFu);
}

static int adc3_up(void) {
    if (!s_adc3) {
        RCC->AHB4ENR |= RCC_AHB4ENR_ADC3EN;
        (void)RCC->AHB4ENR;
        ADC3_COMMON->CCR = (ADC3_COMMON->CCR & ~(ADC_CCR_CKMODE | ADC_CCR_PRESC))
                         | (3u << ADC_CCR_CKMODE_Pos) | ADC_CCR_VREFEN | ADC_CCR_TSEN;
        s_adc3 = adc_power_up(ADC3) ? 1 : -1;
        int ref = s_adc3 > 0 ? adc_convert(ADC3, 19, ADC_SMP_INT) : -1;   /* VREFINT */
        if (ref > 0) {
            int32_t v = (int32_t)__LL_ADC_CALC_VREFANALOG_VOLTAGE(ref, LL_ADC_RESOLUTION_16B);
            if (v > 1600 && v < 3700) s_vdda_mv = v;
        }
    }
    return s_adc3 > 0;
}

/* The ADC1 channel of a pin (port x 16 + n), or -1. PC2 and PC3 are left
   out: on this package their analog pads sit behind a switch. */
static int adc_channel(int32_t pin) {
    switch (pin) {
    case 0: return 16;  case 1: return 17;  case 2: return 14;  case 3: return 15;   /* PA0-3 */
    case 4: return 18;  case 5: return 19;  case 6: return 3;   case 7: return 7;    /* PA4-7 */
    case 16: return 9;  case 17: return 5;                                            /* PB0-1 */
    case 32: return 10; case 33: return 11; case 36: return 4;  case 37: return 8;   /* PC0,1,4,5 */
    default: return -1;
    }
}

static void pin_analog(int32_t pin) {
    GPIO_TypeDef *g = port_of(pin);
    GPIO_InitTypeDef c = { .Pin = 1u << (pin % 16), .Mode = GPIO_MODE_ANALOG, .Pull = GPIO_NOPULL };
    if (g) HAL_GPIO_Init(g, &c);
}

/* The pin's channel with ADC1 running and the pin analog, or -1. */
static int adc_pin(int32_t pin) {
    int ch = adc_channel(pin);
    if (ch < 0) return -1;
    if (!s_adc1) {
        adc3_up();                                    /* for VDDA */
        RCC->AHB1ENR |= RCC_AHB1ENR_ADC12EN;
        (void)RCC->AHB1ENR;
        ADC12_COMMON->CCR = (ADC12_COMMON->CCR & ~(ADC_CCR_CKMODE | ADC_CCR_PRESC))
                          | (3u << ADC_CCR_CKMODE_Pos);         /* hclk / 4 */
        s_adc1 = adc_power_up(ADC1) ? 1 : -1;
    }
    if (s_adc1 < 0) return -1;
    pin_analog(pin);
    return ch;
}

int32_t mg_adc_read_raw(int32_t pin) {
    HAL_GUARD();
    int ch = adc_pin(pin);
    return ch < 0 ? -1 : adc_convert(ADC1, (uint32_t)ch, ADC_SMP_PIN);
}
int32_t mg_adc_to_mv(int32_t pin, int32_t raw) {
    if (adc_channel(pin) < 0 || raw < 0 || raw > ADC_FULL) return -1;
    return (int32_t)(((int64_t)raw * s_vdda_mv + ADC_FULL / 2) / ADC_FULL);
}
int32_t mg_adc_read_mv(int32_t pin) {
    HAL_GUARD();
    int32_t raw = mg_adc_read_raw(pin);
    return raw < 0 ? -1 : mg_adc_to_mv(pin, raw);
}
int32_t mg_adc_bits(void) { return 16; }
int32_t mg_adc_range(int32_t pin, int32_t max_mv) {
    (void)max_mv;                                 /* one range: 0 .. VDDA */
    return adc_pin(pin) < 0 ? -1 : s_vdda_mv;
}
int32_t mg_adc_capture(int32_t pin, int32_t rate_hz, mg_sl_u16 out) {
    HAL_GUARD();
    int ch = adc_pin(pin);
    if (ch < 0 || rate_hz <= 0 || out.len <= 0) return -1;
    int64_t t0 = mg_micros(), last = t0, k;
    for (k = 0; k < out.len; k++) {
        int64_t due = t0 + k * 1000000 / rate_hz, now;
        while ((now = mg_micros()) < due) {}
        int raw = adc_convert(ADC1, (uint32_t)ch, ADC_SMP_PIN);
        if (raw < 0) return -1;
        out.data[k] = (uint16_t)raw;
        last = now;
    }
    if (k < 2 || last == t0) return rate_hz;
    return (int32_t)(((k - 1) * 1000000 + (last - t0) / 2) / (last - t0));
}

float mg_chip_temp_c(void) {
    HAL_GUARD();
    int raw = adc3_up() ? adc_convert(ADC3, 18, ADC_SMP_INT) : -1;
    if (raw < 0) return NAN;
    /* ST's __LL_ADC_CALC_TEMPERATURE, in float: the two factory points were
       read at VDDA = TEMPSENSOR_CAL_VREFANALOG. */
    float at_cal = (float)raw * (float)s_vdda_mv / (float)TEMPSENSOR_CAL_VREFANALOG;
    float c1 = (float)*TEMPSENSOR_CAL1_ADDR, c2 = (float)*TEMPSENSOR_CAL2_ADDR;
    if (c2 <= c1) return NAN;
    return (float)TEMPSENSOR_CAL1_TEMP
         + (at_cal - c1) * (float)(TEMPSENSOR_CAL2_TEMP - TEMPSENSOR_CAL1_TEMP) / (c2 - c1);
}

/* DAC1: PA4 (channel 1) and PA5 (channel 2), 12 bits, output buffer on.
   Measured on a rev V chip: 0 mV gives about 20 mV, 600-3000 mV within
   2 mV; ST specifies the buffer's linearity from 0.2 V to VDDA - 0.2 V. */
static uint8_t s_dac_on;
static int dac_channel(int32_t pin) { return pin == 4 ? 0 : pin == 5 ? 1 : -1; }
int32_t mg_dac_bits(void) { return 12; }
uint8_t mg_dac_write(int32_t pin, int32_t value) {
    HAL_GUARD();
    int c = dac_channel(pin);
    if (c < 0) return 0;
    value = value < 0 ? 0 : value > 4095 ? 4095 : value;
    if (!(s_dac_on & (1u << c))) {
        RCC->APB1LENR |= RCC_APB1LENR_DAC12EN;
        (void)RCC->APB1LENR;
        pin_analog(pin);
        DAC1->MCR &= c ? ~DAC_MCR_MODE2 : ~DAC_MCR_MODE1;     /* normal, buffered, to the pin */
        DAC1->CR |= c ? DAC_CR_EN2 : DAC_CR_EN1;
        s_dac_on |= (uint8_t)(1u << c);
    }
    if (c) DAC1->DHR12R2 = (uint32_t)value;
    else DAC1->DHR12R1 = (uint32_t)value;
    return 1;
}
uint8_t mg_dac_write_mv(int32_t pin, int32_t mv) {
    HAL_GUARD();
    adc3_up();                                       /* VDDA, for the scale */
    return mg_dac_write(pin, (int32_t)(((int64_t)mv * 4095 + s_vdda_mv / 2) / s_vdda_mv));
}
void mg_dac_off(int32_t pin) {
    HAL_GUARD();
    int c = dac_channel(pin);
    if (c < 0 || !(s_dac_on & (1u << c))) return;
    DAC1->CR &= c ? ~DAC_CR_EN2 : ~DAC_CR_EN1;
    s_dac_on &= (uint8_t)~(1u << c);
}

/* ---- PWM: TIM1-TIM4 -----------------------------------------------------
   PWM mode 1 with preload, so a new duty starts at the next period. A timer
   has one frequency: its pins share it, and starting one at another
   frequency fails while the others run. Two pins on one timer channel
   (PA0 and PA5 are both TIM2 CH1) can't run at once. pin_read() reads the
   pin's level: IDR works in alternate-function mode. */
typedef struct { uint8_t pin, tim, ch, af; } pwm_pin_t;   /* tim: 0..3 = TIM1..4; ch 1..4 */
static const pwm_pin_t k_pwm_pins[] = {
    {8, 0, 1, 1}, {73, 0, 1, 1}, {75, 0, 2, 1}, {77, 0, 3, 1}, {78, 0, 4, 1},       /* TIM1: PA8, PE9-14 */
    {0, 1, 1, 1}, {5, 1, 1, 1}, {15, 1, 1, 1}, {1, 1, 2, 1}, {19, 1, 2, 1},         /* TIM2: PA0,5,15 PA1 PB3 */
    {2, 1, 3, 1}, {26, 1, 3, 1}, {3, 1, 4, 1}, {27, 1, 4, 1},                       /*       PA2 PB10 PA3 PB11 */
    {6, 2, 1, 2}, {20, 2, 1, 2}, {38, 2, 1, 2}, {7, 2, 2, 2}, {21, 2, 2, 2},        /* TIM3: PA6 PB4 PC6 PA7 PB5 */
    {39, 2, 2, 2}, {16, 2, 3, 2}, {40, 2, 3, 2}, {17, 2, 4, 2}, {41, 2, 4, 2},      /*       PC7 PB0 PC8 PB1 PC9 */
    {22, 3, 1, 2}, {60, 3, 1, 2}, {23, 3, 2, 2}, {61, 3, 2, 2},                     /* TIM4: PB6-9, PD12-15 */
    {24, 3, 3, 2}, {62, 3, 3, 2}, {25, 3, 4, 2}, {63, 3, 4, 2},
};
static TIM_TypeDef *const k_tim[4] = { TIM1, TIM2, TIM3, TIM4 };
static uint32_t s_tim_asked[4], s_tim_got[4], s_tim_tick_hz[4], s_tim_arr1[4];
static uint8_t s_ch_pin[4][4];                                /* pin + 1 on each channel */
static uint8_t s_tim_leds;                                    /* timers an LED strip has */

static const pwm_pin_t *pwm_pin(int32_t pin) {
    for (unsigned i = 0; i < sizeof k_pwm_pins / sizeof k_pwm_pins[0]; i++)
        if (k_pwm_pins[i].pin == pin) return &k_pwm_pins[i];
    return NULL;
}

static uint32_t tim_clock(int t) {
    /* TIMPRE = 0: timers run at twice their APB clock when it is divided */
    uint32_t pclk = t == 0 ? HAL_RCC_GetPCLK2Freq() : HAL_RCC_GetPCLK1Freq();
    uint32_t div = RCC->D2CFGR & (t == 0 ? RCC_D2CFGR_D2PPRE2 : RCC_D2CFGR_D2PPRE1);
    return div ? 2 * pclk : pclk;
}

static int tim_program(int t, uint32_t hz) {
    TIM_TypeDef *tm = k_tim[t];
    if (t == 0) { RCC->APB2ENR |= RCC_APB2ENR_TIM1EN; (void)RCC->APB2ENR; }
    else { RCC->APB1LENR |= RCC_APB1LENR_TIM2EN << (t - 1); (void)RCC->APB1LENR; }
    uint32_t clk = tim_clock(t);
    uint64_t total = ((uint64_t)clk + hz / 2) / hz;             /* timer ticks per period */
    uint64_t span = t == 1 ? 0x100000000ull : 0x10000ull;       /* TIM2 counts 32 bits */
    if (total < 2) return 0;
    uint64_t psc = total / span;     /* so ARR + 1 < span: a full duty (CCR = ARR + 1) fits */
    if (psc > 0xFFFF) return 0;
    uint32_t arr1 = (uint32_t)((total + psc / 2) / (psc + 1));
    tm->CR1 = 0;
    tm->PSC = (uint32_t)psc;
    tm->ARR = arr1 - 1;
    tm->CR1 = TIM_CR1_ARPE;
    if (t == 0) tm->BDTR |= TIM_BDTR_MOE;                      /* TIM1's outputs */
    tm->EGR = TIM_EGR_UG;
    tm->CR1 |= TIM_CR1_CEN;
    s_tim_asked[t] = hz;
    s_tim_tick_hz[t] = clk / (uint32_t)(psc + 1);
    s_tim_arr1[t] = arr1;
    s_tim_got[t] = (uint32_t)(((uint64_t)s_tim_tick_hz[t] + arr1 / 2) / arr1);
    return 1;
}

static void pwm_ccr(const pwm_pin_t *p, uint32_t ticks) {
    volatile uint32_t *ccr = &k_tim[p->tim]->CCR1 + (p->ch - 1);
    *ccr = ticks > s_tim_arr1[p->tim] ? s_tim_arr1[p->tim] : ticks;
}

int32_t mg_pwm_start(int32_t pin, int32_t freq_hz) {
    HAL_GUARD();
    const pwm_pin_t *p = pwm_pin(pin);
    if (!p || freq_hz <= 0) return -1;
    int t = p->tim, c = p->ch - 1, others = 0;
    if ((s_tim_leds >> t & 1) || (s_ch_pin[t][c] && s_ch_pin[t][c] != pin + 1)) return -1;
    for (int i = 0; i < 4; i++) others |= i != c && s_ch_pin[t][i];
    if (others ? s_tim_asked[t] != (uint32_t)freq_hz : !tim_program(t, (uint32_t)freq_hz))
        return -1;
    TIM_TypeDef *tm = k_tim[t];
    volatile uint32_t *ccmr = c < 2 ? &tm->CCMR1 : &tm->CCMR2;
    uint32_t sh = 8u * (uint32_t)(c % 2);
    *ccmr = (*ccmr & ~((0xFFu << sh) | (1u << (16 + sh))))
          | (6u << (4 + sh)) | (1u << (3 + sh));               /* PWM mode 1, preload */
    pwm_ccr(p, 0);                   /* preloaded: takes effect at the next period */
    tm->CCER = (tm->CCER & ~(3u << (4 * c))) | (1u << (4 * c));   /* on, active high */
    GPIO_TypeDef *g = port_of(pin);
    GPIO_InitTypeDef gi = { .Pin = 1u << (pin % 16), .Mode = GPIO_MODE_AF_PP, .Pull = GPIO_NOPULL,
                            .Speed = GPIO_SPEED_FREQ_HIGH, .Alternate = p->af };
    HAL_GPIO_Init(g, &gi);
    s_ch_pin[t][c] = (uint8_t)(pin + 1);
    return (int32_t)s_tim_got[t];
}

static const pwm_pin_t *pwm_running(int32_t pin) {
    const pwm_pin_t *p = pwm_pin(pin);
    return p && s_ch_pin[p->tim][p->ch - 1] == pin + 1 ? p : NULL;
}

uint8_t mg_pwm_duty(int32_t pin, float duty) {
    HAL_GUARD();
    const pwm_pin_t *p = pwm_running(pin);
    if (!p) return 0;
    if (!(duty >= 0.0f)) duty = 0.0f;                          /* NaN too */
    if (duty > 1.0f) duty = 1.0f;
    pwm_ccr(p, (uint32_t)((double)duty * s_tim_arr1[p->tim] + 0.5));
    return 1;
}

uint8_t mg_pwm_pulse_us(int32_t pin, int32_t us) {
    HAL_GUARD();
    const pwm_pin_t *p = pwm_running(pin);
    if (!p || us < 0) return 0;
    uint64_t ticks = ((uint64_t)us * s_tim_tick_hz[p->tim] + 500000) / 1000000;
    pwm_ccr(p, ticks > 0xFFFFFFFFull ? 0xFFFFFFFFu : (uint32_t)ticks);
    return 1;
}

void mg_pwm_stop(int32_t pin) {
    HAL_GUARD();
    const pwm_pin_t *p = pwm_running(pin);
    if (!p) return;
    int t = p->tim, c = p->ch - 1, others = 0;
    k_tim[t]->CCER &= ~(1u << (4 * c));
    pwm_ccr(p, 0);
    s_ch_pin[t][c] = 0;
    for (int i = 0; i < 4; i++) others |= s_ch_pin[t][i];
    if (!others) { k_tim[t]->CR1 &= ~TIM_CR1_CEN; s_tim_asked[t] = 0; }
    mg_pin_output(pin);                                        /* a plain output again, low */
    mg_pin_write(pin, 0);
}
/* ---- LED strips (WS2812 and the like): a timer's PWM, fed by DMA ---------
   The strip's pin is a PWM pin on TIM1-TIM4, and the timer is the strip's
   alone: a period per bit, with the bit's high time in CCR. A DMA stream
   (DMA1 streams 4-7, one per strip) writes the next CCR at each update
   event, from a ring of two halves, about 100 us of bits each (80 at the
   WS2812's 1.25 us, 8 to 96), which an interrupt refills half by half. CCR
   is preloaded, so a value counts from the period after its update. After
   the last bit comes a 0, which holds the pin low. The DMA can only stop
   at the end of a half, so the frame starts with as many 0s as put that
   last 0 at a half's end, and starts that much earlier: those lows count
   toward the reset time. The interrupt that stops the DMA comes as the
   last bit starts; leds_show returns at the update event that ends it. The ring
   is in AXI SRAM, where the heap is (DMA1 can't reach the DTCM), and is
   cleaned from the D-cache before the DMA reads it. */
#define LEDS_MAX 4
#define LEDS_HALF 96                 /* the most a half takes */
typedef struct {
    uint32_t *ring;                  /* 2 x LEDS_HALF CCR values */
    uint8_t *buf;
    const pwm_pin_t *p;
    const uint8_t *data;
    uint32_t half, pad, bits, next;  /* a half's words; lows first, then bits; next: the ring's next word */
    volatile uint32_t taken;         /* CCR values the DMA has moved */
    volatile uint8_t busy, late;
    int32_t count, pin, reset_us;
    uint32_t psc, arr1, t0, t1, bit_ns;    /* ticks; the bit in ns */
    int64_t ready_us;                /* the reset time is over */
} strip_t;
static strip_t s_strip[LEDS_MAX];
static int s_rgb = -1;
static DMA_Stream_TypeDef *const k_leds_dma[LEDS_MAX] = { DMA1_Stream4, DMA1_Stream5, DMA1_Stream6, DMA1_Stream7 };
static const IRQn_Type k_leds_irq[LEDS_MAX] = { DMA1_Stream4_IRQn, DMA1_Stream5_IRQn, DMA1_Stream6_IRQn, DMA1_Stream7_IRQn };
static const uint8_t k_leds_flags[LEDS_MAX] = { 0, 6, 16, 22 };    /* each stream's flags in HISR */
static const uint8_t k_tim_up_req[4] = { DMA_REQUEST_TIM1_UP, DMA_REQUEST_TIM2_UP,
                                         DMA_REQUEST_TIM3_UP, DMA_REQUEST_TIM4_UP };

static int leds_times_ok(int32_t t0h, int32_t t1h, int32_t bit, int32_t reset_us) {
    return t0h >= 100 && t1h - t0h >= 100 && bit - t1h >= 100 && bit <= 1000000
        && reset_us >= 0 && reset_us <= 1000000;
}
static int near10(uint64_t ticks, uint64_t tick_hz, int32_t ns) {
    int64_t d = (int64_t)(ticks * 1000000000u / tick_hz) - ns;
    return (d < 0 ? -d : d) * 10 <= ns;
}
/* The prescaler and ticks for these times on strip s's timer. */
static int leds_fit(strip_t *s, int32_t t0h, int32_t t1h, int32_t bit) {
    uint64_t clk = tim_clock(s->p->tim);
    uint64_t total = ((uint64_t)bit * clk + 500000000u) / 1000000000u;
    uint64_t psc = total / 0x10000;                  /* ARR + 1 fits 16 bits on each timer */
    if (psc > 0xFFFF) return 0;
    uint64_t hz = clk / (psc + 1);
    uint64_t arr1 = (total + psc / 2) / (psc + 1);
    uint64_t a = ((uint64_t)t0h * hz + 500000000u) / 1000000000u;
    uint64_t b = ((uint64_t)t1h * hz + 500000000u) / 1000000000u;
    if (a < 1 || b <= a || arr1 <= b || !near10(a, hz, t0h) || !near10(b, hz, t1h)
        || !near10(arr1, hz, bit)) return 0;
    s->psc = (uint32_t)psc; s->arr1 = (uint32_t)arr1; s->t0 = (uint32_t)a; s->t1 = (uint32_t)b;
    s->bit_ns = (uint32_t)bit;
    return 1;
}

/* The timer stopped, with CCR 0: the pin low. */
static void leds_tim_setup(strip_t *s) {
    int t = s->p->tim, c = s->p->ch - 1;
    TIM_TypeDef *tm = k_tim[t];
    if (t == 0) { RCC->APB2ENR |= RCC_APB2ENR_TIM1EN; (void)RCC->APB2ENR; }
    else { RCC->APB1LENR |= RCC_APB1LENR_TIM2EN << (t - 1); (void)RCC->APB1LENR; }
    tm->CR1 = 0;
    tm->DIER = 0;
    tm->PSC = s->psc;
    tm->ARR = s->arr1 - 1;
    volatile uint32_t *ccmr = c < 2 ? &tm->CCMR1 : &tm->CCMR2;
    uint32_t sh = 8u * (uint32_t)(c % 2);
    *ccmr = (*ccmr & ~((0xFFu << sh) | (1u << (16 + sh))))
          | (6u << (4 + sh)) | (1u << (3 + sh));               /* PWM mode 1, preload */
    (&tm->CCR1)[c] = 0;
    tm->CCER = 1u << (4 * c);                                 /* on, active high */
    if (t == 0) tm->BDTR |= TIM_BDTR_MOE;
    tm->CR1 = TIM_CR1_ARPE;
    tm->CNT = 0;
    tm->EGR = TIM_EGR_UG;                     /* PSC, ARR and CCR 0 take effect */
}

static void leds_fill(strip_t *s, int half) {
    uint32_t *w = s->ring + half * s->half;
    for (uint32_t k = 0; k < s->half; k++, s->next++) {
        uint32_t b = s->next - s->pad;               /* wraps for the lows first: no bit */
        w[k] = s->next >= s->pad && b < s->bits ? (s->data[b >> 3] >> (7 - (b & 7)) & 1 ? s->t1 : s->t0) : 0;
    }
    SCB_CleanDCache_by_Addr(w, (int32_t)s->half * 4);
}

static void leds_stop(int n) {
    strip_t *s = &s_strip[n];
    TIM_TypeDef *tm = k_tim[s->p->tim];
    tm->DIER &= ~TIM_DIER_UDE;
    k_leds_dma[n]->CR &= ~DMA_SxCR_EN;
    tm->SR = ~TIM_SR_UIF;                 /* set again at the end of the bit going out */
    s->busy = 0;
}

static void leds_irq(int n) {
    strip_t *s = &s_strip[n];
    uint32_t f = DMA1->HISR >> k_leds_flags[n] & 0x3Du;
    DMA1->HIFCR = 0x3Du << k_leds_flags[n];
    if (!s->busy) return;
    if (f & 0x08) { s->late = 1; leds_stop(n); wake_waiters(); return; }   /* a transfer error */
    if ((f & 0x30) == 0x30) s->late = 1;      /* both halves went by: a refill came too late */
    for (int half = 0; half < 2 && s->busy; half++) {
        if (!(f & (0x10u << half))) continue;             /* HTIF: the first half; TCIF: the second */
        s->taken += s->half;
        if (s->taken > s->pad + s->bits) { leds_stop(n); wake_waiters(); }
        else leds_fill(s, half);
    }
}
void DMA1_Stream4_IRQHandler(void) { leds_irq(0); }
void DMA1_Stream5_IRQHandler(void) { leds_irq(1); }
void DMA1_Stream6_IRQHandler(void) { leds_irq(2); }
void DMA1_Stream7_IRQHandler(void) { leds_irq(3); }

static strip_t *strip_at(int32_t n) {
    return n >= 0 && n < LEDS_MAX && s_strip[n].buf ? &s_strip[n] : NULL;
}

static void strip_free(int n) {
    strip_t *s = &s_strip[n];
    if (s->busy) leds_stop(n);
    NVIC_DisableIRQ(k_leds_irq[n]);
    TIM_TypeDef *tm = k_tim[s->p->tim];
    tm->CR1 = 0;
    tm->DIER = 0;
    tm->CCER = 0;
    s_tim_leds &= (uint8_t)~(1u << s->p->tim);
    free(s->ring);
    free(s->buf);
    int32_t pin = s->pin;
    *s = (strip_t){ 0 };
    mg_pin_write(pin, 0);
    mg_pin_output(pin);
    if (s_rgb == n) s_rgb = -1;
}

int32_t mg_leds_open(int32_t pin, int32_t count) {
    HAL_GUARD();
    const pwm_pin_t *p = pwm_pin(pin);
    if (!p || count < 1 || count > 65535) return -1;
    for (int n = 0; n < LEDS_MAX; n++)                  /* the same pin again: open it anew */
        if (s_strip[n].buf && s_strip[n].pin == pin) strip_free(n);
    int t = p->tim;
    if (s_tim_leds >> t & 1) return -1;                 /* another strip has the timer */
    for (int c = 0; c < 4; c++) if (s_ch_pin[t][c]) return -1;     /* PWM has it */
    for (int n = 0; n < LEDS_MAX; n++) {
        strip_t *s = &s_strip[n];
        if (s->buf) continue;
        s->p = p;
        if (!leds_fit(s, 350, 700, 1250)) return -1;
        s->ring = memalign(32, 2 * LEDS_HALF * 4);
        s->buf = calloc((size_t)count, 3);
        if (!s->ring || !s->buf) { free(s->ring); free(s->buf); *s = (strip_t){ 0 }; return -1; }
        s->count = count;
        s->pin = pin;
        s->reset_us = 300;
        s_tim_leds |= (uint8_t)(1u << t);
        RCC->AHB1ENR |= RCC_AHB1ENR_DMA1EN; (void)RCC->AHB1ENR;
        leds_tim_setup(s);
        GPIO_InitTypeDef gi = { .Pin = 1u << (pin % 16), .Mode = GPIO_MODE_AF_PP, .Pull = GPIO_NOPULL,
                                .Speed = GPIO_SPEED_FREQ_HIGH, .Alternate = p->af };
        HAL_GPIO_Init(port_of(pin), &gi);
        NVIC_SetPriority(k_leds_irq[n], 4);      /* above the UARTs: a refill can't wait long */
        NVIC_EnableIRQ(k_leds_irq[n]);
        return n;
    }
    s_tim_leds &= (uint8_t)~(1u << t);
    return -1;
}

static uint8_t byte_of(int32_t v) { return (uint8_t)(v < 0 ? 0 : v > 255 ? 255 : v); }

uint8_t mg_leds_set(int32_t strip, int32_t i, int32_t r, int32_t g, int32_t b) {
    HAL_GUARD();
    strip_t *s = strip_at(strip);
    if (!s || i < 0 || i >= s->count) return 0;
    uint8_t *q = s->buf + 3 * i;
    q[0] = byte_of(g); q[1] = byte_of(r); q[2] = byte_of(b);
    return 1;
}

static uint8_t leds_send(int32_t n, const uint8_t *data, uint32_t len) {
    strip_t *s;
    {
        HAL_GUARD();
        s = strip_at(n);
        if (!s || s->busy) return 0;
        s->busy = 2;                         /* ours: not yet the DMA's */
    }
    /* the lows first, and the two periods before the first DMA write */
    uint32_t half = (100000 + s->bit_ns - 1) / s->bit_ns;
    half = half < 8 ? 8 : half > LEDS_HALF ? LEDS_HALF : half;
    uint32_t pad = len ? (half - (len * 8 + 1) % half) % half : 0;
    int64_t early = len ? (int64_t)(pad + 2) * s->bit_ns / 1000 : 0;
    for (int64_t left; (left = s->ready_us - early - now_us()) > 0;) {
        if (left > 2000) mg_delay_ms((int32_t)(left / 1000 - 1));
    }
    uint8_t ok = 1;
    if (len) {
        HAL_GUARD();
        TIM_TypeDef *tm = k_tim[s->p->tim];
        DMA_Stream_TypeDef *st = k_leds_dma[n];
        volatile uint32_t *ccr = &tm->CCR1 + (s->p->ch - 1);
        s->data = data; s->half = half; s->pad = pad; s->bits = len * 8;
        s->next = 0; s->taken = 0; s->late = 0;
        leds_fill(s, 0);
        leds_fill(s, 1);
        tm->CR1 &= ~TIM_CR1_CEN;
        tm->DIER &= ~TIM_DIER_UDE;
        *ccr = 0;
        tm->CNT = 0;
        tm->EGR = TIM_EGR_UG;                /* CCR 0 now: low until the first bit */
        st->CR = 0;
        while (st->CR & DMA_SxCR_EN) {}
        DMA1->HIFCR = 0x3Du << k_leds_flags[n];
        (DMAMUX1_Channel4 + n)->CCR = k_tim_up_req[s->p->tim];
        st->PAR = (uint32_t)ccr;
        st->M0AR = (uint32_t)s->ring;
        st->NDTR = 2 * half;
        st->FCR = 0;                                         /* direct: a word at a time */
        st->CR = DMA_SxCR_DIR_0 | DMA_SxCR_CIRC | DMA_SxCR_MINC | DMA_SxCR_PSIZE_1 | DMA_SxCR_MSIZE_1
               | DMA_SxCR_PL_1 | DMA_SxCR_HTIE | DMA_SxCR_TCIE | DMA_SxCR_TEIE;
        s->busy = 1;
        st->CR |= DMA_SxCR_EN;
        tm->DIER |= TIM_DIER_UDE;
        tm->CR1 |= TIM_CR1_CEN;
    }
    uint64_t bits = len ? (uint64_t)len * 8 + 2 * half + 2 + pad : 0;
    uint32_t limit_ms = (uint32_t)(bits * s->bit_ns / 1000000u) + 20, t0 = HAL_GetTick();
    while (s->busy == 1) {
        IRQ_WAIT(w);
        if (s->busy != 1) break;
        if (HAL_GetTick() - t0 > limit_ms) {             /* no DMA (the emulator has none) */
            HAL_GUARD();
            leds_stop(n);
            ok = 0;
            break;
        }
        irq_sleep(&w);
    }
    if (ok && len) {                         /* the update event that ends the last bit */
        TIM_TypeDef *tm = k_tim[s->p->tim];
        uint32_t t1 = HAL_GetTick();
        while (!(tm->SR & TIM_SR_UIF) && HAL_GetTick() - t1 < 3) {}
    }
    {
        HAL_GUARD();
        if (s->late) ok = 0;
        s->ready_us = now_us() + s->reset_us + 1;
        s->busy = 0;
    }
    return ok;
}

uint8_t mg_leds_show(int32_t strip) {
    strip_t *s = strip_at(strip);
    return s ? leds_send(strip, s->buf, 3u * (uint32_t)s->count) : 0;
}

uint8_t mg_leds_write(int32_t strip, mg_sl_u8 data) {
    if (data.len < 0 || data.len > 0x0FFFFFFF) return 0;
    return leds_send(strip, data.data, (uint32_t)data.len);
}

uint8_t mg_leds_timing(int32_t strip, int32_t t0h_ns, int32_t t1h_ns, int32_t bit_ns, int32_t reset_us) {
    HAL_GUARD();
    strip_t *s = strip_at(strip);
    if (!s || s->busy || !leds_times_ok(t0h_ns, t1h_ns, bit_ns, reset_us)) return 0;
    strip_t try = *s;
    if (!leds_fit(&try, t0h_ns, t1h_ns, bit_ns)) return 0;
    s->psc = try.psc; s->arr1 = try.arr1; s->t0 = try.t0; s->t1 = try.t1; s->bit_ns = try.bit_ns;
    s->reset_us = reset_us;
    leds_tim_setup(s);
    return 1;
}

void mg_leds_close(int32_t strip) {
    HAL_GUARD();
    if (strip_at(strip) && !s_strip[strip].busy) strip_free(strip);
}

void mg_rgb_init(int32_t pin) {
    if (s_rgb >= 0) mg_leds_close(s_rgb);
    s_rgb = mg_leds_open(pin, 1);
}

void mg_rgb(int32_t r, int32_t g, int32_t b) {
    if (s_rgb < 0) return;
    mg_leds_set(s_rgb, 0, r, g, b);
    mg_leds_show(s_rgb);
}

/* ---- pins in alternate-function mode, for UART, I2C and SPI ------------- */
typedef struct { uint8_t pin, unit, af; } af_pin_t;     /* unit: index into the peripheral table */

static const af_pin_t *af_find(const af_pin_t *t, unsigned n, int32_t pin, int unit) {
    for (unsigned i = 0; i < n; i++)
        if (t[i].pin == pin && (unit < 0 || t[i].unit == unit)) return &t[i];
    return NULL;
}

static void af_set(int32_t pin, uint8_t af, uint32_t mode, uint32_t pull) {
    GPIO_TypeDef *g = port_of(pin);
    GPIO_InitTypeDef c = { .Pin = 1u << (pin % 16), .Mode = mode, .Pull = pull,
                           .Speed = GPIO_SPEED_FREQ_VERY_HIGH, .Alternate = af };
    HAL_GPIO_Init(g, &c);
}

static void pin_release(int32_t pin) {
    if (pin >= 0) mg_pin_input(pin, 0);
}

/* A chip select: a plain output, high (idle) from the moment it is one. */
static uint8_t s_cs_ready[80 / 8];
static void cs_level(int32_t cs, int level) {
    if (cs < 0) return;
    if (!(s_cs_ready[cs / 8] >> (cs % 8) & 1)) {
        mg_pin_write(cs, 1);                         /* ODR first: no low glitch */
        mg_pin_output(cs);
        s_cs_ready[cs / 8] |= (uint8_t)(1u << (cs % 8));
    }
    mg_pin_write(cs, level);
}

/* ---- UART: USART1-3, UART4-5, USART6, UART7-8 ---------------------------
   Kernel clock: PCLK2 (USART1, 6) or PCLK1 (the rest), 100 MHz, through a
   prescaler for slow rates. Receiving is interrupt-driven into a 256-byte
   ring per port, so bytes wait for uart_read(); sending waits on the FIFO.
   tx == rx is single-wire half-duplex (HDSEL) on the TX pin, open-drain
   with the pull-up: the port hears what it sends. The frame (M, PCE, PS,
   STOP) and the inversion (TXINV, RXINV) change only with UE off, so
   uart_format and uart_invert wait for the last byte out first. A break
   takes the TX pin from the USART for its length, as a GPIO at the level
   of a 0 bit. The RS-485 direction pin is a GPIO uart_write raises before
   the first byte and lowers at TC, after the last stop bit. */
#define UART_RING 256
static USART_TypeDef *const k_uart[8] = { USART1, USART2, USART3, UART4, UART5, USART6, UART7, UART8 };
static const IRQn_Type k_uart_irq[8] = { USART1_IRQn, USART2_IRQn, USART3_IRQn, UART4_IRQn,
                                         UART5_IRQn, USART6_IRQn, UART7_IRQn, UART8_IRQn };
static const af_pin_t k_uart_tx[] = {
    {9, 0, 7}, {22, 0, 7}, {30, 0, 4},                    /* USART1: PA9 PB6 PB14 */
    {2, 1, 7}, {53, 1, 7},                                /* USART2: PA2 PD5 */
    {26, 2, 7}, {42, 2, 7}, {56, 2, 7},                   /* USART3: PB10 PC10 PD8 */
    {0, 3, 8}, {42, 3, 8}, {25, 3, 8}, {49, 3, 8}, {12, 3, 6},   /* UART4: PA0 PC10 PB9 PD1 PA12 */
    {44, 4, 8}, {29, 4, 14}, {22, 4, 14},                 /* UART5: PC12 PB13 PB6 */
    {38, 5, 7},                                           /* USART6: PC6 */
    {72, 6, 7}, {15, 6, 11}, {20, 6, 11},                 /* UART7: PE8 PA15 PB4 */
    {65, 7, 8},                                           /* UART8: PE1 */
};
static const af_pin_t k_uart_rx[] = {
    {10, 0, 7}, {23, 0, 7}, {31, 0, 4},                   /* USART1: PA10 PB7 PB15 */
    {3, 1, 7}, {54, 1, 7},                                /* USART2: PA3 PD6 */
    {27, 2, 7}, {43, 2, 7}, {57, 2, 7},                   /* USART3: PB11 PC11 PD9 */
    {1, 3, 8}, {43, 3, 8}, {24, 3, 8}, {48, 3, 8}, {11, 3, 6},   /* UART4: PA1 PC11 PB8 PD0 PA11 */
    {50, 4, 8}, {28, 4, 14}, {21, 4, 14},                 /* UART5: PD2 PB12 PB5 */
    {39, 5, 7},                                           /* USART6: PC7 */
    {71, 6, 7}, {8, 6, 11}, {19, 6, 11},                  /* UART7: PE7 PA8 PB3 */
    {64, 7, 8},                                           /* UART8: PE0 */
};
#define NELEM(a) (sizeof (a) / sizeof (a)[0])
typedef struct {
    volatile uint16_t head, tail; uint8_t buf[UART_RING];
    int8_t tx, rx, de; uint8_t open, inv, mask;    /* inv: 1 TX, 2 RX; mask: the data bits */
    int32_t baud;
} uart_t;
static uart_t s_uart[8];

static void uart_irq(int u) {
    USART_TypeDef *x = k_uart[u];
    uart_t *s = &s_uart[u];
    while (x->ISR & USART_ISR_RXNE_RXFNE) {
        uint8_t b = (uint8_t)x->RDR & s->mask;     /* 7 bits + parity: the parity is bit 7 */
        uint16_t next = (uint16_t)((s->head + 1) % UART_RING);
        if (next != s->tail) { s->buf[s->head] = b; s->head = next; }    /* full: dropped */
    }
    x->ICR = USART_ICR_ORECF | USART_ICR_FECF | USART_ICR_NECF | USART_ICR_PECF;
    wake_waiters();
}
void USART1_IRQHandler(void) { uart_irq(0); }
void USART2_IRQHandler(void) { uart_irq(1); }
void USART3_IRQHandler(void) { uart_irq(2); }
void UART4_IRQHandler(void) { uart_irq(3); }
void UART5_IRQHandler(void) { uart_irq(4); }
void USART6_IRQHandler(void) { uart_irq(5); }
void UART7_IRQHandler(void) { uart_irq(6); }
void UART8_IRQHandler(void) { uart_irq(7); }

static void uart_clock(int u, int on) {
    volatile uint32_t *en = u == 0 || u == 5 ? &RCC->APB2ENR : &RCC->APB1LENR;
    static const uint8_t bit[8] = { RCC_APB2ENR_USART1EN_Pos, RCC_APB1LENR_USART2EN_Pos,
        RCC_APB1LENR_USART3EN_Pos, RCC_APB1LENR_UART4EN_Pos, RCC_APB1LENR_UART5EN_Pos,
        RCC_APB2ENR_USART6EN_Pos, RCC_APB1LENR_UART7EN_Pos, RCC_APB1LENR_UART8EN_Pos };
    if (on) *en |= 1u << bit[u]; else *en &= ~(1u << bit[u]);
    (void)*en;
}

static void uart_free(int u) {
    k_uart[u]->CR1 = 0;
    NVIC_DisableIRQ(k_uart_irq[u]);
    uart_clock(u, 0);
    pin_release(s_uart[u].tx);
    if (s_uart[u].rx != s_uart[u].tx) pin_release(s_uart[u].rx);
    s_uart[u].open = 0;
}

int32_t mg_uart_open(int32_t tx, int32_t rx, int32_t baud) {
    HAL_GUARD();
    if (baud <= 0 || (tx < 0 && rx < 0)) return -1;
    int one = tx >= 0 && tx == rx;
    for (int u = 0; u < 8; u++)                                /* the same pins again: reopen */
        if (s_uart[u].open && s_uart[u].tx == tx && s_uart[u].rx == rx) uart_free(u);
    for (int u = 0; u < 8; u++) {
        if (s_uart[u].open) continue;
        const af_pin_t *pt = tx >= 0 ? af_find(k_uart_tx, NELEM(k_uart_tx), tx, u) : NULL;
        const af_pin_t *pr = rx >= 0 && !one ? af_find(k_uart_rx, NELEM(k_uart_rx), rx, u) : NULL;
        if ((tx >= 0 && !pt) || (rx >= 0 && !one && !pr)) continue;
        uint32_t clk = u == 0 || u == 5 ? HAL_RCC_GetPCLK2Freq() : HAL_RCC_GetPCLK1Freq();
        static const uint16_t k_presc[12] = { 1, 2, 4, 6, 8, 10, 12, 16, 32, 64, 128, 256 };
        int p = 0;
        while (p < 11 && (clk / k_presc[p] + (uint32_t)baud / 2) / (uint32_t)baud > 0xFFFF) p++;
        uint32_t brr = (clk / k_presc[p] + (uint32_t)baud / 2) / (uint32_t)baud;
        if (brr < 16 || brr > 0xFFFF) return -1;               /* too fast or too slow */
        uart_clock(u, 1);
        USART_TypeDef *x = k_uart[u];
        x->CR1 = 0;
        x->PRESC = (uint32_t)p;
        x->BRR = brr;
        x->CR2 = 0;
        x->CR3 = one ? USART_CR3_HDSEL : 0;
        s_uart[u].head = s_uart[u].tail = 0;
        s_uart[u].tx = (int8_t)tx; s_uart[u].rx = (int8_t)rx; s_uart[u].open = 1;
        s_uart[u].de = -1; s_uart[u].inv = 0; s_uart[u].mask = 0xFF; s_uart[u].baud = baud;
        if (pt) af_set(tx, pt->af, one ? GPIO_MODE_AF_OD : GPIO_MODE_AF_PP, one ? GPIO_PULLUP : GPIO_NOPULL);
        if (pr) af_set(rx, pr->af, GPIO_MODE_AF_PP, GPIO_PULLUP);
        x->ICR = 0xFFFFFFFFu;
        NVIC_SetPriority(k_uart_irq[u], 5);
        NVIC_EnableIRQ(k_uart_irq[u]);
        x->CR1 = USART_CR1_FIFOEN | (pt ? USART_CR1_TE : 0) | (pr || one ? USART_CR1_RE | USART_CR1_RXNEIE_RXFNEIE : 0)
               | USART_CR1_UE;
        return u;
    }
    return -1;
}

static int uart_port(int32_t port) { return port >= 0 && port < 8 && s_uart[port].open; }

int32_t mg_uart_write(int32_t port, mg_sl_u8 data) {
    HAL_GUARD();
    if (!uart_port(port) || s_uart[port].tx < 0 || data.len < 0) return -1;
    USART_TypeDef *x = k_uart[port];
    int de = data.len > 0 ? s_uart[port].de : -1;
    if (de >= 0) mg_pin_write(de, 1);
    for (int64_t i = 0; i < data.len; i++) {
        while (!(x->ISR & USART_ISR_TXE_TXFNF)) {}
        x->TDR = data.data[i];
    }
    if (de >= 0) {
        while (!(x->ISR & USART_ISR_TC)) {}                   /* the last stop bit is out */
        mg_pin_write(de, 0);
    }
    return (int32_t)data.len;
}

int32_t mg_uart_available(int32_t port) {
    if (!uart_port(port)) return -1;
    return (int32_t)((s_uart[port].head + UART_RING - s_uart[port].tail) % UART_RING);
}

int32_t mg_uart_read(int32_t port, mg_sl_u8 out, int32_t timeout_ms) {
    if (!uart_port(port) || out.len < 0) return -1;
    uart_t *s = &s_uart[port];
    uint32_t t0 = HAL_GetTick();
    int64_t n = 0;
    while (n < out.len) {
        IRQ_WAIT(w);
        int got = 0;
        {
            HAL_GUARD();
            if (s->tail != s->head) {
                out.data[n++] = s->buf[s->tail];
                s->tail = (uint16_t)((s->tail + 1) % UART_RING);
                got = 1;
            }
        }
        if (got) continue;
        if (timeout_ms >= 0 && HAL_GetTick() - t0 >= (uint32_t)timeout_ms) break;
        irq_sleep(&w);                                         /* a byte or the 1 ms tick */
    }
    return (int32_t)n;
}

void mg_uart_close(int32_t port) {
    HAL_GUARD();
    if (uart_port(port)) uart_free(port);
}

/* With the last byte out (TC), UE off for a change only it allows. */
static void uart_quiet(USART_TypeDef *x) {
    if (x->CR1 & USART_CR1_TE) while (!(x->ISR & USART_ISR_TC)) {}
    x->CR1 &= ~USART_CR1_UE;
}

/* UE on again. A transmitter first sends an idle frame, with TC already
   set (UE off reset the flags), so a break or a direction pin would take
   it for done: wait the frame out, 12 bits at most. */
static void uart_resume(int u) {
    USART_TypeDef *x = k_uart[u];
    x->CR1 |= USART_CR1_UE;
    if (x->CR1 & USART_CR1_TE)
        sleep_cycles((uint64_t)(12000000u / (uint32_t)s_uart[u].baud + 1) * (SystemCoreClock / 1000000u));
}

uint8_t mg_uart_format(int32_t port, int32_t bits, int32_t parity, int32_t stop_bits) {
    HAL_GUARD();
    if (!uart_port(port) || (bits != 7 && bits != 8) || parity < 0 || parity > 2
        || (stop_bits != 1 && stop_bits != 2)) return 0;
    USART_TypeDef *x = k_uart[port];
    int word = bits + (parity ? 1 : 0);                        /* the parity bit counts: 7 to 9 */
    uart_quiet(x);
    x->CR1 = (x->CR1 & ~(USART_CR1_M0 | USART_CR1_M1 | USART_CR1_PCE | USART_CR1_PS))
           | (word == 9 ? USART_CR1_M0 : word == 7 ? USART_CR1_M1 : 0)
           | (parity ? USART_CR1_PCE : 0) | (parity == 2 ? USART_CR1_PS : 0);
    x->CR2 = (x->CR2 & ~USART_CR2_STOP) | (stop_bits == 2 ? USART_CR2_STOP_1 : 0);
    s_uart[port].mask = (uint8_t)((1u << bits) - 1);
    uart_resume(port);
    return 1;
}

uint8_t mg_uart_invert(int32_t port, uint8_t tx, uint8_t rx) {
    HAL_GUARD();
    if (!uart_port(port)) return 0;
    uart_t *s = &s_uart[port];
    /* A one-wire port (HDSEL) lets go of the line between bytes, and the
       pull-up holds it high: it can't idle low. */
    if (s->tx == s->rx && (tx || rx)) return 0;
    USART_TypeDef *x = k_uart[port];
    uart_quiet(x);
    x->CR2 = (x->CR2 & ~(USART_CR2_TXINV | USART_CR2_RXINV))
           | (tx ? USART_CR2_TXINV : 0) | (rx ? USART_CR2_RXINV : 0);
    uart_resume(port);
    s->inv = (uint8_t)((tx ? 1 : 0) | (rx ? 2 : 0));
    if (s->rx >= 0 && s->rx != s->tx) {                        /* the pull holds an idle line */
        GPIO_TypeDef *g = port_of(s->rx);
        int n = s->rx % 16;
        g->PUPDR = (g->PUPDR & ~(3u << 2 * n)) | ((rx ? 2u : 1u) << 2 * n);
    }
    return 1;
}

/* The idle after a break before the next byte: a bit time, and at least
   DMX512's 12 us mark. */
static int32_t break_mark_us(int32_t baud) {
    int32_t bit = (1000000 + baud - 1) / baud;
    return bit > 12 ? bit : 12;
}

uint8_t mg_uart_break(int32_t port, int32_t us) {
    int32_t tx, de;
    {
        HAL_GUARD();
        if (us < 0 || !uart_port(port) || s_uart[port].tx < 0) return 0;
        USART_TypeDef *x = k_uart[port];
        while (!(x->ISR & USART_ISR_TC)) {}
        tx = s_uart[port].tx;
        de = s_uart[port].de;
        if (de >= 0) mg_pin_write(de, 1);
        GPIO_TypeDef *g = port_of(tx);
        int n = tx % 16;
        g->BSRR = (s_uart[port].inv & 1) ? 1u << n : 1u << (n + 16);   /* a 0 bit's level */
        g->MODER = (g->MODER & ~(3u << 2 * n)) | (1u << 2 * n);           /* a GPIO output */
    }
    sleep_cycles((uint64_t)us * (SystemCoreClock / 1000000u));
    HAL_GUARD();
    if (uart_port(port) && s_uart[port].tx == tx) {
        GPIO_TypeDef *g = port_of(tx);
        int n = tx % 16;
        g->MODER = (g->MODER & ~(3u << 2 * n)) | (2u << 2 * n);           /* the USART's again */
        sleep_cycles((uint64_t)break_mark_us(s_uart[port].baud) * (SystemCoreClock / 1000000u));
        if (s_uart[port].de == de && de >= 0) mg_pin_write(de, 0);
    }
    return 1;
}

uint8_t mg_uart_rs485(int32_t port, int32_t pin) {
    HAL_GUARD();
    if (!uart_port(port)) return 0;
    uart_t *s = &s_uart[port];
    if (pin == s->de) return 1;
    if (pin >= 0 && (!port_of(pin) || pin == s->tx || pin == s->rx)) return 0;
    if (s->de >= 0) mg_pin_write(s->de, 0);
    if (pin >= 0) {                                            /* low before it drives: no glitch */
        mg_pin_write(pin, 0);
        mg_pin_output(pin);
    }
    s->de = (int8_t)pin;
    return 1;
}

/* ---- I2C: I2C1-I2C4, masters --------------------------------------------
   Kernel clock: PCLK1 (I2C1-3) or PCLK4 (I2C4), 100 MHz. Pins are open-drain
   with the internal pull-ups. TIMINGR comes from the bus rate: SCL low 55 %
   of the period, high 45 %, less the synchronisation delay, with the data
   setup and hold times of the speed class. 15 kHz to 1 MHz. A transfer
   gives up I2C_TIMEOUT_MS past the time its bytes take, and resets the
   peripheral (PE off and on), which also frees a bus a NACK or a glitch
   left mid-transfer. */
#define I2C_TIMEOUT_MS 100
static I2C_TypeDef *const k_i2c[4] = { I2C1, I2C2, I2C3, I2C4 };
static const af_pin_t k_i2c_scl[] = {
    {22, 0, 4}, {24, 0, 4},                                /* I2C1: PB6 PB8 */
    {26, 1, 4},                                            /* I2C2: PB10 */
    {8, 2, 4},                                             /* I2C3: PA8 */
    {60, 3, 4}, {22, 3, 6}, {24, 3, 6},                    /* I2C4: PD12 PB6 PB8 */
};
static const af_pin_t k_i2c_sda[] = {
    {23, 0, 4}, {25, 0, 4},                                /* I2C1: PB7 PB9 */
    {27, 1, 4},                                            /* I2C2: PB11 */
    {41, 2, 4},                                            /* I2C3: PC9 */
    {61, 3, 4}, {23, 3, 6}, {25, 3, 6},                    /* I2C4: PD13 PB7 PB9 */
};
static int8_t s_i2c_pins[4][2];                            /* sda + 1, scl + 1; 0: closed */
static uint32_t s_i2c_hz[4];
static uint32_t s_i2c_limit;                               /* ms, for the transfer under way */

static void i2c_clock(int b, int on) {
    volatile uint32_t *en = b == 3 ? &RCC->APB4ENR : &RCC->APB1LENR;
    uint32_t bit = b == 3 ? RCC_APB4ENR_I2C4EN : RCC_APB1LENR_I2C1EN << b;
    if (on) *en |= bit; else *en &= ~bit;
    (void)*en;
}

static int i2c_timing(uint32_t clk, uint32_t hz, uint32_t *timingr) {
    uint32_t setup_ns = hz <= 100000 ? 500 : hz <= 400000 ? 125 : 50;   /* SCLDEL */
    uint32_t hold_ns = hz <= 100000 ? 250 : hz <= 400000 ? 100 : 0;     /* SDADEL */
    uint64_t total = clk / hz;
    uint64_t sync = clk / 4000000 + 1;                     /* ~250 ns of filters and sync */
    if (total <= sync + 4) return 0;
    total -= sync;
    for (uint32_t p = 0; p < 16; p++) {
        uint64_t ticks = total / (p + 1);
        uint64_t low = ticks * 55 / 100, high = ticks - low;
        uint64_t per_ns = 1000000000ull * (p + 1) / clk;           /* ns per prescaled tick */
        uint64_t scldel = (setup_ns + per_ns - 1) / per_ns, sdadel = (hold_ns + per_ns - 1) / per_ns;
        if (low > 256 || high > 256 || scldel > 16 || sdadel > 15) continue;
        if (low < 2 || high < 2) return 0;
        *timingr = (p << I2C_TIMINGR_PRESC_Pos) | ((scldel ? scldel - 1 : 0) << I2C_TIMINGR_SCLDEL_Pos)
                 | (sdadel << I2C_TIMINGR_SDADEL_Pos) | ((high - 1) << I2C_TIMINGR_SCLH_Pos)
                 | ((low - 1) << I2C_TIMINGR_SCLL_Pos);
        return 1;
    }
    return 0;
}

static void i2c_reset(I2C_TypeDef *i) {
    i->CR1 &= ~I2C_CR1_PE;
    while (i->CR1 & I2C_CR1_PE) {}
    for (volatile int k = 0; k < 8; k++) {}                /* PE low for 3 APB cycles */
    i->CR1 |= I2C_CR1_PE;
}

static void i2c_free(int b) {
    k_i2c[b]->CR1 = 0;
    i2c_clock(b, 0);
    pin_release(s_i2c_pins[b][0] - 1);
    pin_release(s_i2c_pins[b][1] - 1);
    s_i2c_pins[b][0] = s_i2c_pins[b][1] = 0;
}

int32_t mg_i2c_open(int32_t sda, int32_t scl, int32_t hz) {
    HAL_GUARD();
    if (hz <= 0 || sda < 0 || scl < 0 || sda == scl) return -1;
    for (int b = 0; b < 4; b++)
        if (s_i2c_pins[b][0] == sda + 1 && s_i2c_pins[b][1] == scl + 1) i2c_free(b);
    for (int b = 0; b < 4; b++) {
        if (s_i2c_pins[b][0]) continue;
        const af_pin_t *pd = af_find(k_i2c_sda, NELEM(k_i2c_sda), sda, b);
        const af_pin_t *pc = af_find(k_i2c_scl, NELEM(k_i2c_scl), scl, b);
        if (!pd || !pc) continue;
        uint32_t clk = b == 3 ? HAL_RCCEx_GetD3PCLK1Freq() : HAL_RCC_GetPCLK1Freq();
        uint32_t timingr;
        if (!i2c_timing(clk, (uint32_t)hz, &timingr)) return -1;
        i2c_clock(b, 1);
        I2C_TypeDef *i = k_i2c[b];
        i->CR1 = 0;
        i->TIMINGR = timingr;
        i->CR2 = 0;
        af_set(sda, pd->af, GPIO_MODE_AF_OD, GPIO_PULLUP);
        af_set(scl, pc->af, GPIO_MODE_AF_OD, GPIO_PULLUP);
        i->CR1 = I2C_CR1_PE;
        s_i2c_pins[b][0] = (int8_t)(sda + 1);
        s_i2c_pins[b][1] = (int8_t)(scl + 1);
        s_i2c_hz[b] = (uint32_t)hz;
        return b;
    }
    return -1;
}

/* Waits for `flag`. False on a NACK (after the STOP it brings), a bus error,
   lost arbitration or the timeout; the last three reset the peripheral. */
static int i2c_wait(I2C_TypeDef *i, uint32_t flag, uint32_t t0) {
    for (;;) {
        uint32_t isr = i->ISR;
        if (isr & I2C_ISR_NACKF) {
            if (!(i->CR2 & I2C_CR2_AUTOEND)) i->CR2 |= I2C_CR2_STOP;
            while (!(i->ISR & I2C_ISR_STOPF) && HAL_GetTick() - t0 < s_i2c_limit) {}
            i->ICR = I2C_ICR_NACKCF | I2C_ICR_STOPCF;
            if (i->ISR & I2C_ISR_BUSY) i2c_reset(i);
            return 0;
        }
        if ((isr & (I2C_ISR_BERR | I2C_ISR_ARLO)) || HAL_GetTick() - t0 >= s_i2c_limit) {
            i->ICR = I2C_ICR_BERRCF | I2C_ICR_ARLOCF;
            i2c_reset(i);
            return 0;
        }
        if (isr & flag) return 1;
    }
}

/* One direction of a transfer, from its (repeated) START: n bytes, 255 per
   NBYTES with RELOAD in between. `last` ends it with a STOP. */
static int i2c_phase(I2C_TypeDef *i, int32_t addr, int rd, uint8_t *buf, int64_t n, int last, uint32_t t0) {
    int64_t left = n;
    uint32_t chunk = left > 255 ? 255 : (uint32_t)left;
    uint32_t end = left > 255 ? I2C_CR2_RELOAD : last ? I2C_CR2_AUTOEND : 0;
    i->CR2 = ((uint32_t)addr << 1) | (rd ? I2C_CR2_RD_WRN : 0) | (chunk << I2C_CR2_NBYTES_Pos) | end
           | I2C_CR2_START;
    for (;;) {
        for (uint32_t k = 0; k < chunk; k++) {
            if (!i2c_wait(i, rd ? I2C_ISR_RXNE : I2C_ISR_TXIS, t0)) return 0;
            if (rd) *buf++ = (uint8_t)i->RXDR; else i->TXDR = *buf++;
        }
        left -= chunk;
        if (left == 0) break;
        if (!i2c_wait(i, I2C_ISR_TCR, t0)) return 0;
        chunk = left > 255 ? 255 : (uint32_t)left;
        end = left > 255 ? I2C_CR2_RELOAD : last ? I2C_CR2_AUTOEND : 0;
        i->CR2 = (i->CR2 & ~(I2C_CR2_NBYTES | I2C_CR2_RELOAD | I2C_CR2_AUTOEND | I2C_CR2_START))
               | (chunk << I2C_CR2_NBYTES_Pos) | end;
    }
    if (!last) return i2c_wait(i, I2C_ISR_TC, t0);
    if (!i2c_wait(i, I2C_ISR_STOPF, t0)) return 0;
    i->ICR = I2C_ICR_STOPCF;
    return 1;
}

static uint8_t i2c_xfer(int32_t bus, int32_t addr, const uint8_t *wr, int64_t nw, uint8_t *rd, int64_t nr) {
    HAL_GUARD();
    if (bus < 0 || bus > 3 || !s_i2c_pins[bus][0] || addr < 0 || addr > 0x7F || nw < 0 || nr < 0) return 0;
    I2C_TypeDef *i = k_i2c[bus];
    uint32_t t0 = HAL_GetTick();
    s_i2c_limit = I2C_TIMEOUT_MS + (uint32_t)((uint64_t)(nw + nr + 3) * 9 * 2000 / s_i2c_hz[bus]);
    while (i->ISR & I2C_ISR_BUSY)
        if (HAL_GetTick() - t0 >= I2C_TIMEOUT_MS / 4) { i2c_reset(i); return 0; }
    i->ICR = 0xFFFFFFFFu;
    int ok = 1;
    if (nw > 0 || nr == 0) ok = i2c_phase(i, addr, 0, (uint8_t *)wr, nw, nr == 0, t0);
    if (ok && nr > 0) ok = i2c_phase(i, addr, 1, rd, nr, 1, t0);
    return (uint8_t)ok;
}

uint8_t mg_i2c_write(int32_t bus, int32_t addr, mg_sl_u8 data) {
    return i2c_xfer(bus, addr, data.data, data.len, NULL, 0);
}
uint8_t mg_i2c_read(int32_t bus, int32_t addr, mg_sl_u8 out) {
    return i2c_xfer(bus, addr, NULL, 0, out.data, out.len);
}
uint8_t mg_i2c_write_read(int32_t bus, int32_t addr, mg_sl_u8 data, mg_sl_u8 out) {
    return i2c_xfer(bus, addr, data.data, data.len, out.data, out.len);
}
uint8_t mg_i2c_probe(int32_t bus, int32_t addr) { return i2c_xfer(bus, addr, NULL, 0, NULL, 0); }
void mg_i2c_close(int32_t bus) {
    HAL_GUARD();
    if (bus >= 0 && bus < 4 && s_i2c_pins[bus][0]) i2c_free(bus);
}

/* ---- SPI: SPI1-SPI4, masters --------------------------------------------
   Kernel clock: PLL1 Q (SPI1-3) or PCLK2 (SPI4), 100 MHz, divided by a power
   of two from 2 to 256: 50 MHz down to 391 kHz. (SPI1-3 run from PLL3 instead
   while an I2S port has it tuned: see I2S.) 8-bit frames, MSB first,
   software NSS. AFCNTR keeps SCK at its idle level between transfers. Each
   transfer runs TSIZE bytes at a time, feeding and draining the FIFOs. */
static SPI_TypeDef *const k_spi[4] = { SPI1, SPI2, SPI3, SPI4 };
static const af_pin_t k_spi_sck[] = {
    {5, 0, 5}, {19, 0, 5},                                 /* SPI1: PA5 PB3 */
    {29, 1, 5}, {26, 1, 5}, {51, 1, 5}, {9, 1, 5}, {12, 1, 5},   /* SPI2: PB13 PB10 PD3 PA9 PA12 */
    {42, 2, 6}, {19, 2, 6},                                /* SPI3: PC10 PB3 */
    {66, 3, 5}, {76, 3, 5},                                /* SPI4: PE2 PE12 */
};
static const af_pin_t k_spi_miso[] = {
    {6, 0, 5}, {20, 0, 5},                                 /* SPI1: PA6 PB4 */
    {30, 1, 5}, {34, 1, 5},                                /* SPI2: PB14 PC2 */
    {43, 2, 6}, {20, 2, 6},                                /* SPI3: PC11 PB4 */
    {69, 3, 5}, {77, 3, 5},                                /* SPI4: PE5 PE13 */
};
static const af_pin_t k_spi_mosi[] = {
    {7, 0, 5}, {21, 0, 5}, {55, 0, 5},                     /* SPI1: PA7 PB5 PD7 */
    {31, 1, 5}, {33, 1, 5}, {35, 1, 5},                    /* SPI2: PB15 PC1 PC3 */
    {44, 2, 6}, {21, 2, 7}, {54, 2, 5},                    /* SPI3: PC12 PB5 PD6 */
    {70, 3, 5}, {78, 3, 5},                                /* SPI4: PE6 PE14 */
};
static int8_t s_spi_pins[4][3];                            /* sck, mosi, miso, each + 1; 0: none */
static uint8_t s_spi_open[4];
static uint32_t s_spi_hz[4];
static int i2s_holds(int b);          /* an I2S port has SPI b (see I2S) */
static void spi123_home(void);

static void spi_clock(int b, int on) {
    volatile uint32_t *en = b == 0 || b == 3 ? &RCC->APB2ENR : &RCC->APB1LENR;
    uint32_t bit = b == 0 ? RCC_APB2ENR_SPI1EN : b == 3 ? RCC_APB2ENR_SPI4EN
                 : RCC_APB1LENR_SPI2EN << (b - 1);
    if (on) *en |= bit; else *en &= ~bit;
    (void)*en;
}

static void spi_free(int b) {
    k_spi[b]->CR1 = 0;
    k_spi[b]->CFG2 = 0;
    spi_clock(b, 0);
    for (int k = 0; k < 3; k++) pin_release(s_spi_pins[b][k] - 1);
    s_spi_pins[b][0] = s_spi_pins[b][1] = s_spi_pins[b][2] = 0;
    s_spi_open[b] = 0;
}

int32_t mg_spi_open(int32_t sck, int32_t mosi, int32_t miso, int32_t hz, int32_t mode) {
    HAL_GUARD();
    if (hz <= 0 || mode < 0 || mode > 3 || sck < 0 || (mosi >= 0 && mosi == miso)) return -1;
    for (int b = 0; b < 4; b++)
        if (s_spi_open[b] && s_spi_pins[b][0] == sck + 1 && s_spi_pins[b][1] == mosi + 1
            && s_spi_pins[b][2] == miso + 1) spi_free(b);
    for (int b = 0; b < 4; b++) {
        if (s_spi_open[b] || i2s_holds(b)) continue;
        const af_pin_t *pc = af_find(k_spi_sck, NELEM(k_spi_sck), sck, b);
        const af_pin_t *po = mosi >= 0 ? af_find(k_spi_mosi, NELEM(k_spi_mosi), mosi, b) : NULL;
        const af_pin_t *pi = miso >= 0 ? af_find(k_spi_miso, NELEM(k_spi_miso), miso, b) : NULL;
        if (!pc || (mosi >= 0 && !po) || (miso >= 0 && !pi)) continue;
        uint32_t clk = b == 3 ? HAL_RCCEx_GetPeriphCLKFreq(RCC_PERIPHCLK_SPI45)
                              : HAL_RCCEx_GetPeriphCLKFreq(RCC_PERIPHCLK_SPI123);
        uint32_t mbr = 0;
        while (mbr < 7 && (clk >> (mbr + 1)) > (uint32_t)hz) mbr++;
        if ((clk >> (mbr + 1)) > (uint32_t)hz) return -1;       /* below the slowest rate */
        spi_clock(b, 1);
        SPI_TypeDef *s = k_spi[b];
        /* SSI (the internal NSS, high) before MASTER: a low NSS in master
           mode is a mode fault, and the SPI drops back to slave */
        s->CR1 = SPI_CR1_SSI;
        s->IFCR = SPI_IFCR_MODFC;
        s->CFG1 = (mbr << SPI_CFG1_MBR_Pos) | (7u << SPI_CFG1_DSIZE_Pos);      /* 8 bits, FIFO 1 frame */
        s->CFG2 = SPI_CFG2_MASTER | SPI_CFG2_SSM | SPI_CFG2_AFCNTR
                | (mode & 2 ? SPI_CFG2_CPOL : 0) | (mode & 1 ? SPI_CFG2_CPHA : 0);
        af_set(sck, pc->af, GPIO_MODE_AF_PP, GPIO_NOPULL);
        if (po) af_set(mosi, po->af, GPIO_MODE_AF_PP, GPIO_NOPULL);
        if (pi) af_set(miso, pi->af, GPIO_MODE_AF_PP, GPIO_PULLUP);
        s_spi_pins[b][0] = (int8_t)(sck + 1);
        s_spi_pins[b][1] = (int8_t)(mosi + 1);
        s_spi_pins[b][2] = (int8_t)(miso + 1);
        s_spi_open[b] = 1;
        s_spi_hz[b] = clk >> (mbr + 1);
        return b;
    }
    return -1;
}

static uint8_t spi_run(int32_t bus, int32_t cs, const uint8_t *tx, int64_t ntx,
                       uint8_t *rx, int64_t nrx, int64_t rx_at, int64_t n) {
    HAL_GUARD();
    if (bus < 0 || bus > 3 || !s_spi_open[bus] || ntx < 0 || nrx < 0 || cs >= 80) return 0;
    SPI_TypeDef *s = k_spi[bus];
    volatile uint8_t *txdr = (volatile uint8_t *)&s->TXDR;
    volatile uint8_t *rxdr = (volatile uint8_t *)&s->RXDR;
    int ok = 1;
    cs_level(cs, 0);
    for (int64_t at = 0; ok && at < n; ) {
        uint32_t m = n - at > 0xFFFF ? 0xFFFF : (uint32_t)(n - at);
        /* generous: 4x the bits' time, plus 10 ms */
        uint32_t limit = (uint32_t)((uint64_t)m * 8 * 4000 / s_spi_hz[bus]) + 10, t0 = HAL_GetTick();
        s->CR2 = m;
        s->CR1 |= SPI_CR1_SPE;
        s->CR1 |= SPI_CR1_CSTART;
        uint32_t sent = 0, got = 0;
        while (got < m) {
            uint32_t sr = s->SR;
            if (sent < m && (sr & SPI_SR_TXP) && sent - got < 8) {   /* stay inside the FIFOs */
                int64_t k = at + sent;
                *txdr = k < ntx ? tx[k] : 0xFF;
                sent++;
            }
            if (sr & SPI_SR_RXP) {
                uint8_t b = *rxdr;
                int64_t r = at + got - rx_at;
                if (r >= 0 && r < nrx) rx[r] = b;
                got++;
            }
            if (HAL_GetTick() - t0 > limit) { ok = 0; break; }
        }
        while (ok && !(s->SR & SPI_SR_EOT)) if (HAL_GetTick() - t0 > limit) ok = 0;
        s->IFCR = SPI_IFCR_EOTC | SPI_IFCR_TXTFC | SPI_IFCR_OVRC | SPI_IFCR_UDRC;
        s->CR1 &= ~SPI_CR1_SPE;
        at += m;
    }
    cs_level(cs, 1);
    return (uint8_t)ok;
}

uint8_t mg_spi_transfer(int32_t bus, int32_t cs, mg_sl_u8 tx, mg_sl_u8 rx) {
    return spi_run(bus, cs, tx.data, tx.len, rx.data, rx.len, 0, tx.len > rx.len ? tx.len : rx.len);
}
uint8_t mg_spi_write(int32_t bus, int32_t cs, mg_sl_u8 data) {
    return spi_run(bus, cs, data.data, data.len, NULL, 0, 0, data.len);
}
uint8_t mg_spi_write_read(int32_t bus, int32_t cs, mg_sl_u8 data, mg_sl_u8 out) {
    return spi_run(bus, cs, data.data, data.len, out.data, out.len, data.len, data.len + out.len);
}
void mg_spi_close(int32_t bus) {
    HAL_GUARD();
    if (bus >= 0 && bus < 4 && s_spi_open[bus]) {
        spi_free(bus);
        spi123_home();
    }
}

/* ---- I2S: SPI1-SPI3 in I2S mode, masters ---------------------------------
   Standard (Philips) I2S, MSB first, MCK off, each channel as long as its
   data: a frame is 32 or 64 bit clocks. CK, SDO (dout) and SDI (din) are on
   the SPI's SCK, MOSI and MISO pins, WS on its NSS pins. The bit clock is the
   SPI1-3 kernel clock over D = 2 x I2SDIV + ODD (1, 2, 4 .. 511).

   For an exact rate, PLL3 (otherwise unused) is tuned with its fractional N
   to bclk x D, the largest D that keeps it at or under 100 MHz, and SPI1-3
   are moved to its P output. Only while no SPI bus on SPI1-3 and no other
   I2S port is open: each counts on the clock it was opened with. Otherwise
   D comes from the clock as it is (PLL1 Q's 100 MHz, or PLL3 as the port
   open tuned it), and the rate is as near as that gets. When the last of
   them closes, SPI1-3 go back to PLL1 Q. The time base (the cycle counter)
   and PLL3 both run from the HSI, so its error doesn't show between them.

   Each direction has a DMA2 stream (SPI n: streams 2n TX and 2n+1 RX; DMA1
   streams 4-7 are the LED strips') going round a buffer of two halves of
   about 10 ms (whole cache lines, 8 frames at least), in AXI SRAM (DMA
   can't reach the DTCM). The interrupt
   at the end of each half refills it from the TX ring, with zeros if the
   ring is short, and cleans it from the D-cache; or invalidates the half
   that came in and copies it to the RX ring, which drops the oldest frames
   when it is full. The rings hold at least 64 ms. A frame, in the rings and
   the buffers alike, is the left slot then the right: two halfwords or two
   words, as the data register takes them one at a time. */
#define I2S_PORTS 3
#define PLL3_REF_HZ 12800000u            /* HSI 64 MHz / DIVM3 5: PLL3RGE 8-16 MHz */
#define I2S_KER_MAX 100000000u           /* tuned no faster than PLL1 Q */
typedef struct {
    uint8_t open, closing, bits, channels;
    int8_t pin[4];                       /* ck, ws, sdo, sdi; -1: none */
    int32_t rate;                        /* frames a second, as the clocks make it */
    uint32_t half, fsz, mask;            /* frames a DMA half; bytes a frame; ring frames - 1 */
    uint8_t *txbuf, *rxbuf;              /* the DMA's, two halves each */
    uint8_t *txring, *rxring;
    volatile uint32_t txhead, txtail, rxhead, rxtail;   /* frames, counting up */
    volatile uint32_t quiet;             /* halves of zeros only, filled in a row */
} i2s_t;
static i2s_t s_i2s[I2S_PORTS];
static const af_pin_t k_i2s_ws[] = {
    {4, 0, 5}, {15, 0, 5},                                 /* SPI1: PA4 PA15 */
    {28, 1, 5}, {25, 1, 5}, {11, 1, 5},                    /* SPI2: PB12 PB9 PA11 */
    {4, 2, 6}, {15, 2, 6},                                 /* SPI3: PA4 PA15 */
};
static DMA_Stream_TypeDef *const k_i2s_dma[2 * I2S_PORTS] = {
    DMA2_Stream0, DMA2_Stream1, DMA2_Stream2, DMA2_Stream3, DMA2_Stream4, DMA2_Stream5 };
static const IRQn_Type k_i2s_irq[2 * I2S_PORTS] = {
    DMA2_Stream0_IRQn, DMA2_Stream1_IRQn, DMA2_Stream2_IRQn,
    DMA2_Stream3_IRQn, DMA2_Stream4_IRQn, DMA2_Stream5_IRQn };
static const uint8_t k_i2s_req[2 * I2S_PORTS] = {
    DMA_REQUEST_SPI1_TX, DMA_REQUEST_SPI1_RX, DMA_REQUEST_SPI2_TX,
    DMA_REQUEST_SPI2_RX, DMA_REQUEST_SPI3_TX, DMA_REQUEST_SPI3_RX };
static const uint8_t k_dma_flags[4] = { 0, 6, 16, 22 };   /* a stream's flags in LISR / HISR */

static uint8_t s_pll3;                   /* SPI1-3 are on PLL3 P, as tuned below */
static uint32_t s_pll3_t, s_pll3_p;      /* its VCO in steps of PLL3_REF_HZ / 8192; P */

static int i2s_holds(int b) { return b < I2S_PORTS && s_i2s[b].open; }

/* The SPI1-3 kernel clock: num / den Hz. */
static void spi123_clock(uint64_t *num, uint64_t *den) {
    if (s_pll3) {
        *num = (uint64_t)PLL3_REF_HZ * s_pll3_t;
        *den = 8192u * (uint64_t)s_pll3_p;
    } else {
        *num = HAL_RCCEx_GetPeriphCLKFreq(RCC_PERIPHCLK_SPI123);
        *den = 1;
    }
}

/* Back to PLL1 Q, once no SPI bus or I2S port on SPI1-3 is left. */
static void spi123_home(void) {
    if (!s_pll3) return;
    for (int b = 0; b < I2S_PORTS; b++) if (s_spi_open[b] || s_i2s[b].open) return;
    RCC->D2CCIP1R &= ~RCC_D2CCIP1R_SPI123SEL;
    RCC->CR &= ~RCC_CR_PLL3ON;
    s_pll3 = 0;
}

/* PLL3 P at `hz` (or at its slowest, 1.5 MHz) and SPI1-3 on it; false if it
   didn't lock, leaving them on PLL1 Q. The VCO runs at 192-400 MHz. */
static int pll3_tune(uint64_t hz) {
    RCC->D2CCIP1R &= ~RCC_D2CCIP1R_SPI123SEL;            /* PLL1 Q while PLL3 changes */
    s_pll3 = 0;
    if ((RCC->PLLCKSELR & RCC_PLLCKSELR_PLLSRC) || (RCC->CR & RCC_CR_HSIDIV)) return 0;  /* not HSI's 64 MHz */
    uint64_t p = (300000000u + hz - 1) / hz;
    if (p > 128) p = 128;
    uint64_t vco = hz * p;
    if (vco < 192000000u) vco = 192000000u;
    uint64_t t = (vco * 8192u + PLL3_REF_HZ / 2) / PLL3_REF_HZ;
    RCC->CR &= ~RCC_CR_PLL3ON;
    uint32_t t0 = HAL_GetTick();
    while (RCC->CR & RCC_CR_PLL3RDY) if (HAL_GetTick() - t0 > 2) return 0;
    RCC->PLLCKSELR = (RCC->PLLCKSELR & ~RCC_PLLCKSELR_DIVM3) | 5u << RCC_PLLCKSELR_DIVM3_Pos;
    RCC->PLLCFGR = (RCC->PLLCFGR & ~(RCC_PLLCFGR_PLL3FRACEN | RCC_PLLCFGR_PLL3VCOSEL | RCC_PLLCFGR_PLL3RGE
                                     | RCC_PLLCFGR_DIVQ3EN | RCC_PLLCFGR_DIVR3EN))
                 | 3u << RCC_PLLCFGR_PLL3RGE_Pos | RCC_PLLCFGR_DIVP3EN;      /* wide VCO */
    RCC->PLL3DIVR = (uint32_t)((t >> 13) - 1) | (uint32_t)(p - 1) << RCC_PLL3DIVR_P3_Pos
                  | 1u << RCC_PLL3DIVR_Q3_Pos | 1u << RCC_PLL3DIVR_R3_Pos;
    RCC->PLL3FRACR = (uint32_t)(t & 0x1FFF) << RCC_PLL3FRACR_FRACN3_Pos;
    RCC->PLLCFGR |= RCC_PLLCFGR_PLL3FRACEN;
    RCC->CR |= RCC_CR_PLL3ON;
    t0 = HAL_GetTick();
    while (!(RCC->CR & RCC_CR_PLL3RDY))
        if (HAL_GetTick() - t0 > 2) { RCC->CR &= ~RCC_CR_PLL3ON; return 0; }
    RCC->D2CCIP1R = (RCC->D2CCIP1R & ~RCC_D2CCIP1R_SPI123SEL) | 2u << RCC_D2CCIP1R_SPI123SEL_Pos;
    s_pll3 = 1;
    s_pll3_t = (uint32_t)t;
    s_pll3_p = (uint32_t)p;
    return 1;
}

/* The D that makes a bit clock nearest `bclk` from num / den Hz. */
static uint32_t i2s_div(uint64_t num, uint64_t den, uint64_t bclk) {
    uint64_t d = (num + den * bclk / 2) / (den * bclk);
    if (d < 1) d = 1;
    if (d > 511) d = 511;
    if (d == 3) d = num * 3 > 8 * den * bclk ? 4 : 2;     /* 3 can't be: the nearer of 2 and 4 */
    return (uint32_t)d;
}

/* Reads and clears DMA2 stream n's flags. */
static uint32_t dma2_flags(int n) {
    volatile uint32_t *isr = n < 4 ? &DMA2->LISR : &DMA2->HISR;
    volatile uint32_t *ifcr = n < 4 ? &DMA2->LIFCR : &DMA2->HIFCR;
    uint32_t f = *isr >> k_dma_flags[n % 4] & 0x3Du;
    *ifcr = 0x3Du << k_dma_flags[n % 4];
    return f;
}

/* The TX half `h` went to the FIFO: the next frames in its place. */
static void i2s_fill(i2s_t *p, int h) {
    uint8_t *w = p->txbuf + (size_t)h * p->half * p->fsz;
    uint32_t tail = p->txtail, n = p->txhead - tail;
    if (n > p->half) n = p->half;
    for (uint32_t k = 0; k < n;) {
        uint32_t at = (tail + k) & p->mask, run = p->mask + 1 - at;
        if (run > n - k) run = n - k;
        memcpy(w + k * p->fsz, p->txring + at * p->fsz, run * p->fsz);
        k += run;
    }
    memset(w + n * p->fsz, 0, (p->half - n) * p->fsz);
    p->txtail = tail + n;
    p->quiet = n ? 0 : p->quiet < 255 ? p->quiet + 1 : 255;
    SCB_CleanDCache_by_Addr((uint32_t *)w, (int32_t)(p->half * p->fsz));
}

/* The RX half `h` came in: to the ring, past the oldest if it's full. */
static void i2s_took(i2s_t *p, int h) {
    uint8_t *r = p->rxbuf + (size_t)h * p->half * p->fsz;
    SCB_InvalidateDCache_by_Addr((uint32_t *)r, (int32_t)(p->half * p->fsz));
    uint32_t head = p->rxhead;
    for (uint32_t k = 0; k < p->half;) {
        uint32_t at = (head + k) & p->mask, run = p->mask + 1 - at;
        if (run > p->half - k) run = p->half - k;
        memcpy(p->rxring + at * p->fsz, r + k * p->fsz, run * p->fsz);
        k += run;
    }
    head += p->half;
    p->rxhead = head;
    if (head - p->rxtail > p->mask + 1) p->rxtail = head - (p->mask + 1);
}

static void i2s_irq(int n) {
    i2s_t *p = &s_i2s[n / 2];
    uint32_t f = dma2_flags(n);
    if (!p->open) return;
    for (int h = 0; h < 2; h++) {
        if (!(f & (0x10u << h))) continue;                 /* HTIF: the first half; TCIF: the second */
        if (n & 1) i2s_took(p, h);
        else i2s_fill(p, h);
    }
    wake_waiters();
}
void DMA2_Stream0_IRQHandler(void) { i2s_irq(0); }
void DMA2_Stream1_IRQHandler(void) { i2s_irq(1); }
void DMA2_Stream2_IRQHandler(void) { i2s_irq(2); }
void DMA2_Stream3_IRQHandler(void) { i2s_irq(3); }
void DMA2_Stream4_IRQHandler(void) { i2s_irq(4); }
void DMA2_Stream5_IRQHandler(void) { i2s_irq(5); }

/* DMA2 stream n round `items` of mem, to or from the data register at par. */
static void i2s_dma(int n, volatile uint32_t *par, void *mem, uint32_t items, uint32_t cr) {
    DMA_Stream_TypeDef *st = k_i2s_dma[n];
    st->CR = 0;
    while (st->CR & DMA_SxCR_EN) {}
    dma2_flags(n);
    (DMAMUX1_Channel8 + n)->CCR = k_i2s_req[n];
    st->PAR = (uint32_t)par;
    st->M0AR = (uint32_t)mem;
    st->NDTR = items;
    st->FCR = 0;                                         /* direct: an item at a time */
    st->CR = cr | DMA_SxCR_CIRC | DMA_SxCR_MINC | DMA_SxCR_PL_1 | DMA_SxCR_HTIE | DMA_SxCR_TCIE
           | DMA_SxCR_TEIE;
    NVIC_SetPriority(k_i2s_irq[n], 4);                   /* as the LED strips': a refill can't wait */
    NVIC_EnableIRQ(k_i2s_irq[n]);
    st->CR |= DMA_SxCR_EN;
}

static void i2s_free(int b) {
    i2s_t *p = &s_i2s[b];
    SPI_TypeDef *s = k_spi[b];
    s->CFG1 &= ~(SPI_CFG1_TXDMAEN | SPI_CFG1_RXDMAEN);
    for (int n = 2 * b; n < 2 * b + 2; n++) {
        NVIC_DisableIRQ(k_i2s_irq[n]);
        k_i2s_dma[n]->CR = 0;
        while (k_i2s_dma[n]->CR & DMA_SxCR_EN) {}
        dma2_flags(n);
        NVIC_ClearPendingIRQ(k_i2s_irq[n]);
    }
    s->CR1 &= ~SPI_CR1_SPE;
    for (int k = 0; k < 4; k++) pin_release(p->pin[k]);
    s->I2SCFGR = 0;
    s->CFG2 = 0;
    spi_clock(b, 0);
    free(p->txbuf);
    free(p->rxbuf);
    free(p->txring);
    free(p->rxring);
    *p = (i2s_t){ 0 };
}

static i2s_t *i2s_at(int32_t port) {
    return port >= 0 && port < I2S_PORTS && s_i2s[port].open && !s_i2s[port].closing ? &s_i2s[port] : NULL;
}

void mg_i2s_close(int32_t port);

int32_t mg_i2s_open(int32_t bclk, int32_t ws, int32_t dout, int32_t din, int32_t rate_hz,
                    int32_t bits, int32_t channels) {
    if (bclk < 0 || ws < 0 || (dout < 0 && din < 0) || (dout >= 0 && dout == din) || rate_hz <= 0
        || (bits != 16 && bits != 32) || (channels != 1 && channels != 2)) return -1;
    for (int b = 0; b < I2S_PORTS; b++)                  /* a port on the same bclk closes first */
        if (s_i2s[b].open && s_i2s[b].pin[0] == bclk) mg_i2s_close(b);
    HAL_GUARD();
    int b = 0;
    const af_pin_t *pc = NULL, *pw = NULL, *po = NULL, *pi = NULL;
    for (; b < I2S_PORTS; b++) {
        if (s_i2s[b].open || s_spi_open[b]) continue;
        pc = af_find(k_spi_sck, NELEM(k_spi_sck), bclk, b);
        pw = af_find(k_i2s_ws, NELEM(k_i2s_ws), ws, b);
        po = dout >= 0 ? af_find(k_spi_mosi, NELEM(k_spi_mosi), dout, b) : NULL;
        pi = din >= 0 ? af_find(k_spi_miso, NELEM(k_spi_miso), din, b) : NULL;
        if (pc && pw && (dout < 0 || po) && (din < 0 || pi)) break;
    }
    if (b == I2S_PORTS) return -1;

    uint64_t fb = 2u * (uint32_t)bits, bck = (uint64_t)rate_hz * fb;
    int alone = 1;
    for (int k = 0; k < I2S_PORTS; k++) if (s_spi_open[k] || s_i2s[k].open) alone = 0;
    if (alone && bck <= I2S_KER_MAX) {
        uint64_t d = I2S_KER_MAX / bck;
        if (d > 511) d = 511;
        if (d == 3) d = 2;
        pll3_tune(bck * d);
    }
    uint64_t num, den;
    spi123_clock(&num, &den);
    uint32_t d = i2s_div(num, den, bck);
    int64_t made = (int64_t)((num + den * d * fb / 2) / (den * d * fb));
    uint32_t half = (uint32_t)((made + 99) / 100);               /* 10 ms */
    half = half < 8 ? 8 : (half + 7) & ~7u;                      /* whole cache lines */
    if (made <= 0 || made > 1000000 || 4 * half > 0xFFFF) { spi123_home(); return -1; }
    uint32_t need = (uint32_t)(made * 64 / 1000), cap = 16;
    if (need < 2 * half) need = 2 * half;
    while (cap < need) cap <<= 1;

    i2s_t *p = &s_i2s[b];
    uint32_t fsz = (uint32_t)bits / 4;                           /* two slots */
    size_t dma = (size_t)2 * half * fsz, ring = (size_t)cap * fsz;
    *p = (i2s_t){ .bits = (uint8_t)bits, .channels = (uint8_t)channels, .rate = (int32_t)made,
                  .half = half, .fsz = fsz, .mask = cap - 1,
                  .pin = { (int8_t)bclk, (int8_t)ws, (int8_t)dout, (int8_t)din } };
    if (dout >= 0) { p->txbuf = memalign(32, dma); p->txring = malloc(ring); }
    if (din >= 0) { p->rxbuf = memalign(32, dma); p->rxring = malloc(ring); }
    if ((dout >= 0 && (!p->txbuf || !p->txring)) || (din >= 0 && (!p->rxbuf || !p->rxring))) {
        free(p->txbuf); free(p->txring); free(p->rxbuf); free(p->rxring);
        *p = (i2s_t){ 0 };
        spi123_home();
        return -1;
    }

    spi_clock(b, 1);
    volatile uint32_t *rst = b == 0 ? &RCC->APB2RSTR : &RCC->APB1LRSTR;
    uint32_t rbit = b == 0 ? RCC_APB2RSTR_SPI1RST : b == 1 ? RCC_APB1LRSTR_SPI2RST : RCC_APB1LRSTR_SPI3RST;
    *rst |= rbit;                                                /* from its reset state, as the HAL's */
    *rst &= ~rbit;
    SPI_TypeDef *s = k_spi[b];
    uint32_t mode = dout >= 0 && din >= 0 ? 5u : dout >= 0 ? 2u : 3u;   /* master full duplex, TX, RX */
    s->I2SCFGR = d >= 2 ? (d / 2) << SPI_I2SCFGR_I2SDIV_Pos | (d & 1 ? SPI_I2SCFGR_ODD : 0)
                        : SPI_I2SCFGR_ODD;                       /* D 1: I2SDIV 0, ODD 1 */
    s->I2SCFGR |= SPI_I2SCFGR_I2SMOD | mode << SPI_I2SCFGR_I2SCFG_Pos
                | (bits == 32 ? SPI_I2SCFGR_DATLEN_1 | SPI_I2SCFGR_CHLEN : 0);
    s->IFCR = 0x0FF8u;
    s->CFG2 = SPI_CFG2_AFCNTR;                       /* its pins stay driven, idle, while it's off */
    af_set(bclk, pc->af, GPIO_MODE_AF_PP, GPIO_NOPULL);
    af_set(ws, pw->af, GPIO_MODE_AF_PP, GPIO_NOPULL);
    if (po) af_set(dout, po->af, GPIO_MODE_AF_PP, GPIO_NOPULL);
    if (pi) af_set(din, pi->af, GPIO_MODE_AF_PP, GPIO_PULLDOWN);

    RCC->AHB1ENR |= RCC_AHB1ENR_DMA2EN;
    (void)RCC->AHB1ENR;
    uint32_t size = bits == 16 ? DMA_SxCR_PSIZE_0 | DMA_SxCR_MSIZE_0 : DMA_SxCR_PSIZE_1 | DMA_SxCR_MSIZE_1;
    p->open = 1;
    if (p->txbuf) {
        memset(p->txbuf, 0, dma);
        SCB_CleanDCache_by_Addr((uint32_t *)p->txbuf, (int32_t)dma);
        i2s_dma(2 * b, &s->TXDR, p->txbuf, 4 * half, DMA_SxCR_DIR_0 | size);
        s->CFG1 |= SPI_CFG1_TXDMAEN;
    }
    if (p->rxbuf) {
        SCB_InvalidateDCache_by_Addr((uint32_t *)p->rxbuf, (int32_t)dma);
        i2s_dma(2 * b + 1, &s->RXDR, p->rxbuf, 4 * half, size);
        s->CFG1 |= SPI_CFG1_RXDMAEN;
    }
    s->CR1 |= SPI_CR1_SPE;
    s->CR1 |= SPI_CR1_CSTART;
    return b;
}

int32_t mg_i2s_rate(int32_t port) {
    HAL_GUARD();
    i2s_t *p = i2s_at(port);
    return p ? p->rate : -1;
}

/* len samples of `bits` from src into the TX ring, waiting up to timeout_ms
   for room: the samples taken, or -1. */
static int32_t i2s_put(int32_t port, const void *src, int64_t len, int bits, int32_t timeout_ms) {
    uint32_t ch;
    {
        HAL_GUARD();
        i2s_t *p = i2s_at(port);
        if (!p || p->bits != bits || !p->txring || len < 0) return -1;
        ch = p->channels;
    }
    int64_t frames = len / ch;
    uint32_t want = frames > 0x3FFFFFFF ? 0x3FFFFFFF : (uint32_t)frames, done = 0, t0 = HAL_GetTick();
    for (;;) {
        IRQ_WAIT(w);
        {
            HAL_GUARD();
            i2s_t *p = i2s_at(port);
            if (!p) break;                                   /* closed meanwhile */
            uint32_t head = p->txhead, room = p->mask + 1 - (head - p->txtail);
            uint32_t k = want - done < room ? want - done : room;
            for (uint32_t i = 0; i < k; i++) {
                uint32_t at = (head + i) & p->mask, j = (done + i) * ch;
                if (bits == 16) {
                    const int16_t *v = src;
                    uint32_t l = (uint16_t)v[j], r = ch == 2 ? (uint16_t)v[j + 1] : l;
                    ((uint32_t *)p->txring)[at] = l | r << 16;
                } else {
                    const int32_t *v = src;
                    uint32_t *q = (uint32_t *)p->txring + 2 * at;
                    q[0] = (uint32_t)v[j];
                    q[1] = (uint32_t)v[ch == 2 ? j + 1 : j];
                }
            }
            __DMB();                                         /* the frames before the head */
            p->txhead = head + k;
            done += k;
        }
        if (done == want || timeout_ms == 0
            || (timeout_ms > 0 && HAL_GetTick() - t0 >= (uint32_t)timeout_ms)) break;
        irq_sleep(&w);
    }
    return (int32_t)(done * ch);
}

/* Up to len samples of `bits` from the RX ring into out, waiting up to
   timeout_ms for them: the samples read, or -1. */
static int32_t i2s_get(int32_t port, void *out, int64_t len, int bits, int32_t timeout_ms) {
    uint32_t ch;
    {
        HAL_GUARD();
        i2s_t *p = i2s_at(port);
        if (!p || p->bits != bits || !p->rxring || len < 0) return -1;
        ch = p->channels;
    }
    int64_t frames = len / ch;
    uint32_t want = frames > 0x3FFFFFFF ? 0x3FFFFFFF : (uint32_t)frames, done = 0, t0 = HAL_GetTick();
    for (;;) {
        IRQ_WAIT(w);
        {
            HAL_GUARD();
            i2s_t *p = i2s_at(port);
            if (!p) break;
            for (;;) {           /* a few frames at a time, the interrupt held off: it moves the tail too */
                uint32_t primask = __get_PRIMASK();
                __disable_irq();
                uint32_t tail = p->rxtail, k = p->rxhead - tail;
                if (k > want - done) k = want - done;
                if (k > 64) k = 64;
                for (uint32_t i = 0; i < k; i++) {
                    uint32_t at = (tail + i) & p->mask, j = (done + i) * ch;
                    if (bits == 16) {
                        uint32_t v = ((const uint32_t *)p->rxring)[at];
                        int16_t *o = out;
                        o[j] = (int16_t)v;
                        if (ch == 2) o[j + 1] = (int16_t)(v >> 16);
                    } else {
                        const uint32_t *q = (const uint32_t *)p->rxring + 2 * at;
                        int32_t *o = out;
                        o[j] = (int32_t)q[0];
                        if (ch == 2) o[j + 1] = (int32_t)q[1];
                    }
                }
                p->rxtail = tail + k;
                __set_PRIMASK(primask);
                done += k;
                if (!k) break;
            }
        }
        if (done == want || timeout_ms == 0
            || (timeout_ms > 0 && HAL_GetTick() - t0 >= (uint32_t)timeout_ms)) break;
        irq_sleep(&w);
    }
    return (int32_t)(done * ch);
}

int32_t mg_i2s_write(int32_t port, mg_sl_i16 samples, int32_t timeout_ms) {
    return i2s_put(port, samples.data, samples.len, 16, timeout_ms);
}
int32_t mg_i2s_write32(int32_t port, mg_sl_i32 samples, int32_t timeout_ms) {
    return i2s_put(port, samples.data, samples.len, 32, timeout_ms);
}
int32_t mg_i2s_read(int32_t port, mg_sl_i16 out, int32_t timeout_ms) {
    return i2s_get(port, out.data, out.len, 16, timeout_ms);
}
int32_t mg_i2s_read32(int32_t port, mg_sl_i32 out, int32_t timeout_ms) {
    return i2s_get(port, out.data, out.len, 32, timeout_ms);
}

/* What is queued goes out, then zeros. Once the ring is empty and three
   halves of zeros were filled after the last frames, the DMA has moved the
   first of them all to the FIFO, which holds 16 bytes (a half is 32 or
   more): the last frames are out, and a frame of zeros or more after them. */
void mg_i2s_close(int32_t port) {
    i2s_t *p;
    {
        HAL_GUARD();
        p = i2s_at(port);
        if (!p) return;
        p->closing = 1;
    }
    if (p->txring) {
        uint32_t limit = (uint32_t)((uint64_t)(p->mask + 1 + 4 * p->half) * 1000 / (uint32_t)p->rate) + 50;
        uint32_t t0 = HAL_GetTick();
        for (;;) {
            IRQ_WAIT(w);
            if (p->txhead == p->txtail && p->quiet >= 3) break;
            if (HAL_GetTick() - t0 > limit) break;           /* no DMA (the emulator has none) */
            irq_sleep(&w);
        }
    }
    HAL_GUARD();
    i2s_free(port);
    spi123_home();
}

/* ---- interrupts: pin edges and timers, as events ------------------------
   EXTI lines 0-15 take pin edges: line n serves pin n of one port, chosen
   in SYSCFG, so PA3 and PB3 can't both be watched. EXTI sees the pin's
   input in every mode, so an output or PWM pin watches itself. Timers are
   TIM5 (32 bits), TIM6, TIM7 and TIM12, which PWM leaves alone. Each
   interrupt stamps the event with the cycle counter's microseconds and
   queues it; event_wait() hands them out, sleeping (WFI) while there are
   none. One core, one consumer: the ISRs write the head, the program the
   tail. A pin edging at 3 MHz kept the ISR running without a break, so a
   pin that edges more than EV_STORM_EDGES times in EV_STORM_US (1 MHz)
   stops its own watch and queues an event of level -1. */
#define EV_KEEP 255             /* events the queue holds */
#define EV_QUEUE (EV_KEEP + 17) /* the ring: 16 more for watches the guard stops */
#define EV_TIMERS 4
#define EV_TIMER_BASE 1000
#define EV_STORM_US 10000
#define EV_STORM_EDGES 10000
typedef struct { int64_t us; int16_t src; int8_t level; } ev_t;
typedef struct { int64_t count, last_us, win_us; uint32_t win_n, debounce_us; uint8_t edges; } watch_t;
static ev_t s_ev[EV_QUEUE];
static volatile uint32_t s_ev_head, s_ev_tail;
static volatile int64_t s_ev_dropped;
static watch_t s_watch[80];
static int8_t s_exti_pin[16];                     /* pin + 1 on each line; 0: free */
static ev_t s_ev_last;

static void ev_push(int src, int level, int64_t us) {        /* from an ISR */
    uint32_t used = (s_ev_head + EV_QUEUE - s_ev_tail) % EV_QUEUE;
    if (used >= (level < 0 ? EV_QUEUE - 1 : EV_KEEP)) { s_ev_dropped++; return; }
    uint32_t next = (s_ev_head + 1) % EV_QUEUE;
    s_ev[s_ev_head] = (ev_t){ us, (int16_t)src, (int8_t)level };
    s_ev_head = next;
}

/* Drops a source's queued events, keeping the rest in order. Interrupts off. */
static void ev_purge(int src) {
    uint32_t w = s_ev_tail;
    for (uint32_t r = s_ev_tail; r != s_ev_head; r = (r + 1) % EV_QUEUE)
        if (s_ev[r].src != src) { s_ev[w] = s_ev[r]; w = (w + 1) % EV_QUEUE; }
    s_ev_head = w;
}

static void exti_lines(uint32_t lo, uint32_t hi) {
    uint32_t mask = ((2u << hi) - 1) & ~((1u << lo) - 1);
    uint32_t pend = EXTI_D1->PR1 & mask;
    EXTI_D1->PR1 = pend;
    int64_t us = now_us();
    for (uint32_t line = lo; line <= hi; line++) {
        if (!(pend >> line & 1) || !s_exti_pin[line]) continue;
        int pin = s_exti_pin[line] - 1;
        watch_t *w = &s_watch[pin];
        if (!w->edges) continue;
        if (us - w->win_us >= EV_STORM_US) { w->win_us = us; w->win_n = 0; }
        if (++w->win_n > EV_STORM_EDGES) {                   /* too fast: stop */
            EXTI_D1->IMR1 &= ~(1u << line);
            w->edges = 0;
            ev_push(pin, -1, us);
            continue;
        }
        if (w->debounce_us && us - w->last_us < w->debounce_us) continue;
        w->last_us = us;
        w->count++;
        if (!(w->edges & 4)) ev_push(pin, mg_pin_read(pin), us);
    }
    wake_waiters();
}
void EXTI0_IRQHandler(void) { exti_lines(0, 0); }
void EXTI1_IRQHandler(void) { exti_lines(1, 1); }
void EXTI2_IRQHandler(void) { exti_lines(2, 2); }
void EXTI3_IRQHandler(void) { exti_lines(3, 3); }
void EXTI4_IRQHandler(void) { exti_lines(4, 4); }
void EXTI9_5_IRQHandler(void) { exti_lines(5, 9); }
void EXTI15_10_IRQHandler(void) { exti_lines(10, 15); }

static IRQn_Type exti_irq(int line) {
    static const IRQn_Type k[5] = { EXTI0_IRQn, EXTI1_IRQn, EXTI2_IRQn, EXTI3_IRQn, EXTI4_IRQn };
    return line < 5 ? k[line] : line < 10 ? EXTI9_5_IRQn : EXTI15_10_IRQn;
}

uint8_t mg_pin_watch(int32_t pin, int32_t edges, int32_t debounce_us) {
    HAL_GUARD();
    if (!port_of(pin) || edges < 0 || edges > 7 || debounce_us < 0) return 0;
    int line = pin % 16;
    uint32_t bit = 1u << line;
    if (s_exti_pin[line] && s_exti_pin[line] != pin + 1) return 0;    /* the line serves another port */
    EXTI_D1->IMR1 &= ~bit;
    EXTI->RTSR1 &= ~bit;
    EXTI->FTSR1 &= ~bit;
    EXTI_D1->PR1 = bit;
    __disable_irq();
    if (edges & 3) s_watch[pin] = (watch_t){ .last_us = INT64_MIN / 2, .win_us = INT64_MIN / 2,
                                             .debounce_us = (uint32_t)debounce_us, .edges = (uint8_t)edges };
    else s_watch[pin].edges = 0;                                      /* 0: stop; the count stays */
    ev_purge(pin);
    __enable_irq();
    if (!(edges & 3)) {
        s_exti_pin[line] = 0;
        return 1;
    }
    RCC->APB4ENR |= RCC_APB4ENR_SYSCFGEN;
    (void)RCC->APB4ENR;
    uint32_t sh = 4u * (uint32_t)(line % 4);
    SYSCFG->EXTICR[line / 4] = (SYSCFG->EXTICR[line / 4] & ~(0xFu << sh)) | ((uint32_t)(pin / 16) << sh);
    s_exti_pin[line] = (int8_t)(pin + 1);
    if (edges & 1) EXTI->RTSR1 |= bit;
    if (edges & 2) EXTI->FTSR1 |= bit;
    NVIC_SetPriority(exti_irq(line), 3);
    NVIC_EnableIRQ(exti_irq(line));
    EXTI_D1->IMR1 |= bit;
    return 1;
}

int64_t mg_pin_count(int32_t pin) {
    if (!port_of(pin)) return -1;
    __disable_irq();
    int64_t n = s_watch[pin].count;
    __enable_irq();
    return n;
}

static TIM_TypeDef *const k_ev_tim[EV_TIMERS] = { TIM5, TIM6, TIM7, TIM12 };
static const IRQn_Type k_ev_tim_irq[EV_TIMERS] = { TIM5_IRQn, TIM6_DAC_IRQn, TIM7_IRQn, TIM8_BRK_TIM12_IRQn };
static const uint32_t k_ev_tim_en[EV_TIMERS] = { RCC_APB1LENR_TIM5EN, RCC_APB1LENR_TIM6EN,
                                                 RCC_APB1LENR_TIM7EN, RCC_APB1LENR_TIM12EN };
static uint8_t s_ev_tim_on[EV_TIMERS];

static void ev_tim_irq(int k) {
    TIM_TypeDef *t = k_ev_tim[k];
    if (!(t->SR & TIM_SR_UIF)) return;
    t->SR = ~TIM_SR_UIF;
    ev_push(EV_TIMER_BASE + k, 1, now_us());
    wake_waiters();
}
void TIM5_IRQHandler(void) { ev_tim_irq(0); }
void TIM6_DAC_IRQHandler(void) { ev_tim_irq(1); }
void TIM7_IRQHandler(void) { ev_tim_irq(2); }
void TIM8_BRK_TIM12_IRQHandler(void) { ev_tim_irq(3); }

int32_t mg_timer_every(int32_t period_us) {
    HAL_GUARD();
    if (period_us < 100) return -1;                        /* the same floor as the ESP32s */
    uint32_t clk = tim_clock(1);                           /* APB1 timers: 200 MHz */
    uint64_t ticks = (uint64_t)period_us * (clk / 1000000u);
    for (int i = 1; i <= EV_TIMERS; i++) {                /* TIM5 last: it alone goes past 21 s */
        int k = i % EV_TIMERS;
        if (s_ev_tim_on[k]) continue;
        uint64_t span = k == 0 ? 0x100000000ull : 0x10000ull;
        uint64_t psc = (ticks - 1) / span;
        if (psc > 0xFFFF) continue;                        /* too long for a 16-bit timer */
        uint64_t arr1 = (ticks + psc / 2) / (psc + 1);
        RCC->APB1LENR |= k_ev_tim_en[k];
        (void)RCC->APB1LENR;
        TIM_TypeDef *t = k_ev_tim[k];
        t->CR1 = TIM_CR1_URS;                              /* UG below doesn't interrupt */
        t->PSC = (uint32_t)psc;
        t->ARR = (uint32_t)(arr1 - 1);
        t->EGR = TIM_EGR_UG;
        t->SR = 0;
        t->DIER = TIM_DIER_UIE;
        NVIC_SetPriority(k_ev_tim_irq[k], 3);
        NVIC_EnableIRQ(k_ev_tim_irq[k]);
        t->CR1 |= TIM_CR1_ARPE | TIM_CR1_CEN;
        s_ev_tim_on[k] = 1;
        return EV_TIMER_BASE + k;
    }
    return -1;
}

void mg_timer_stop(int32_t id) {
    HAL_GUARD();
    int k = id - EV_TIMER_BASE;
    if (k < 0 || k >= EV_TIMERS || !s_ev_tim_on[k]) return;
    TIM_TypeDef *t = k_ev_tim[k];
    t->CR1 = 0;
    t->DIER = 0;
    t->SR = 0;
    NVIC_DisableIRQ(k_ev_tim_irq[k]);
    RCC->APB1LENR &= ~k_ev_tim_en[k];
    s_ev_tim_on[k] = 0;
    __disable_irq();
    ev_purge(EV_TIMER_BASE + k);
    __enable_irq();
}

int32_t mg_event_wait(int32_t timeout_ms) {
    uint32_t t0 = HAL_GetTick();
    for (;;) {
        IRQ_WAIT(w);
        {
            HAL_GUARD();
            if (s_ev_tail != s_ev_head) {
                s_ev_last = s_ev[s_ev_tail];
                s_ev_tail = (s_ev_tail + 1) % EV_QUEUE;
                return s_ev_last.src;
            }
        }
        if (timeout_ms >= 0 && HAL_GetTick() - t0 >= (uint32_t)timeout_ms) return -1;
        irq_sleep(&w);                                     /* an event, or the 1 ms tick */
    }
}

int64_t mg_event_us(void) { return s_ev_last.us; }
int32_t mg_event_level(void) { return s_ev_last.level; }
int32_t mg_event_pending(void) { return (int32_t)((s_ev_head + EV_QUEUE - s_ev_tail) % EV_QUEUE); }
int64_t mg_event_dropped(void) {
    __disable_irq();
    int64_t n = s_ev_dropped;
    __enable_irq();
    return n;
}

/* ---- CAN: FDCAN1 and FDCAN2, classic frames --------------------------------
   Through ST's HAL, which lays out the message RAM (each bus gets half).
   The kernel clock is the HSE crystal (25 MHz) when it starts, for a bit
   rate a real bus can trust; otherwise PLL1Q (100 MHz from the HSI, about
   1% off). Bit timing follows ESP-IDF's rule, so both ports sample alike:
   75% from 800 kbit/s, 80% from 500, else 87.5%. A bit rate the clock
   can't divide to within 0.1% is refused. Received frames go from the RX
   FIFO into a 64-frame ring in the interrupt; sending goes into the
   hardware TX queue (16). Loopback is external loopback: the frames go out
   on TX too, and the bus needs no ACK. */
#define CAN_RXQ 64
#define CAN_FLAG_EXT 1
#define CAN_FLAG_RTR 2
typedef struct { uint32_t id; uint8_t flags, len, data[8]; } can_frame_t;
typedef struct {
    FDCAN_HandleTypeDef h;
    can_frame_t rx[CAN_RXQ + 1];
    volatile uint32_t rx_head, rx_tail;
    volatile int64_t dropped;
    can_frame_t last;
    int8_t tx, rx_pin, mode, open;
} can_bus_t;
static can_bus_t s_can[2];
void mg_can_close(int32_t bus);
static uint32_t s_can_clk;                         /* the kernel clock in use, 0: none yet */

static const af_pin_t k_can_tx[] = { {12, 0, 9}, {25, 0, 9}, {49, 0, 9},   /* FDCAN1: PA12 PB9 PD1 */
                                     {22, 1, 9}, {29, 1, 9} };             /* FDCAN2: PB6 PB13 */
static const af_pin_t k_can_rx[] = { {11, 0, 9}, {24, 0, 9}, {48, 0, 9},   /* FDCAN1: PA11 PB8 PD0 */
                                     {21, 1, 9}, {28, 1, 9} };             /* FDCAN2: PB5 PB12 */

static void can_irq(int b) {
    can_bus_t *c = &s_can[b];
    FDCAN_GlobalTypeDef *x = c->h.Instance;
    x->IR = FDCAN_IR_RF0N | FDCAN_IR_RF0L;
    FDCAN_RxHeaderTypeDef hd;
    uint8_t d[8];
    while ((x->RXF0S & FDCAN_RXF0S_F0FL) && HAL_FDCAN_GetRxMessage(&c->h, FDCAN_RX_FIFO0, &hd, d) == HAL_OK) {
        uint32_t next = (c->rx_head + 1) % (CAN_RXQ + 1);
        if (next == c->rx_tail) { c->dropped++; continue; }
        can_frame_t *f = &c->rx[c->rx_head];
        int rtr = hd.RxFrameType == FDCAN_REMOTE_FRAME;
        f->id = hd.Identifier;
        f->flags = (uint8_t)((hd.IdType == FDCAN_EXTENDED_ID ? CAN_FLAG_EXT : 0) | (rtr ? CAN_FLAG_RTR : 0));
        f->len = (uint8_t)(hd.DataLength > 8 ? 8 : hd.DataLength);
        if (!rtr) for (int i = 0; i < f->len; i++) f->data[i] = d[i];
        c->rx_head = next;
    }
    wake_waiters();
}
void FDCAN1_IT0_IRQHandler(void) { can_irq(0); }
void FDCAN2_IT0_IRQHandler(void) { can_irq(1); }

/* HSE if it runs or starts within 20 ms, else PLL1Q; set while no bus is open. */
static uint32_t can_kernel_clock(void) {
    if (s_can[0].open || s_can[1].open) return s_can_clk;
    if (!(RCC->CR & RCC_CR_HSERDY)) {
        RCC->CR |= RCC_CR_HSEON;
        uint32_t t0 = HAL_GetTick();
        while (!(RCC->CR & RCC_CR_HSERDY) && HAL_GetTick() - t0 < 20) {}
        if (!(RCC->CR & RCC_CR_HSERDY)) RCC->CR &= ~RCC_CR_HSEON;     /* no crystal */
    }
    int hse = (RCC->CR & RCC_CR_HSERDY) != 0;
    MODIFY_REG(RCC->D2CCIP1R, RCC_D2CCIP1R_FDCANSEL, hse ? 0 : RCC_D2CCIP1R_FDCANSEL_0);
    PLL1_ClocksTypeDef pll;
    HAL_RCCEx_GetPLL1ClockFreq(&pll);
    s_can_clk = hse ? HSE_VALUE : pll.PLL1_Q_Frequency;
    return s_can_clk;
}

/* ESP-IDF's rule: the smallest prescaler that leaves a whole number of time
   quanta, then the sample point by bit rate. Returns 0 if the clock can't
   make the rate. */
static int can_timing(uint32_t clk, uint32_t bitrate, FDCAN_InitTypeDef *in) {
    uint32_t total = (clk + bitrate / 2) / bitrate;
    if (!total) return 0;
    uint32_t got = clk / total;
    if ((got > bitrate ? got - bitrate : bitrate - got) * 1000u > bitrate) return 0;
    for (uint32_t pre = 1; pre <= 512; pre++) {
        if (total % pre) continue;
        uint32_t tq = total / pre;
        if (tq < 8 || tq > 1 + 256 + 128) continue;
        uint32_t sp = bitrate >= 800000 ? 750 : bitrate >= 500000 ? 800 : 875;
        uint32_t seg1 = tq * sp / 1000 - 1, seg2 = tq - 1 - seg1;
        if (seg1 > 256) { seg1 = 256; seg2 = tq - 1 - seg1; }
        if (seg2 > 128 || seg2 < 1) continue;
        in->NominalPrescaler = pre;
        in->NominalTimeSeg1 = seg1;
        in->NominalTimeSeg2 = seg2;
        in->NominalSyncJumpWidth = seg2 / 2 ? seg2 / 2 : 1;
        return 1;
    }
    return 0;
}

static void can_accept_all(FDCAN_HandleTypeDef *h) {
    FDCAN_FilterTypeDef f = { .IdType = FDCAN_STANDARD_ID, .FilterIndex = 0, .FilterType = FDCAN_FILTER_MASK,
                              .FilterConfig = FDCAN_FILTER_DISABLE };
    HAL_FDCAN_ConfigFilter(h, &f);
    f.IdType = FDCAN_EXTENDED_ID;
    HAL_FDCAN_ConfigFilter(h, &f);
    HAL_FDCAN_ConfigGlobalFilter(h, FDCAN_ACCEPT_IN_RX_FIFO0, FDCAN_ACCEPT_IN_RX_FIFO0,
                                 FDCAN_FILTER_REMOTE, FDCAN_FILTER_REMOTE);
}

int32_t mg_can_open(int32_t tx, int32_t rx, int32_t bitrate, int32_t mode) {
    HAL_GUARD();
    if (bitrate <= 0 || mode < 0 || mode > 2) return -1;
    const af_pin_t *pr = af_find(k_can_rx, NELEM(k_can_rx), rx, -1);
    if (!pr) return -1;
    int b = pr->unit;
    const af_pin_t *pt = af_find(k_can_tx, NELEM(k_can_tx), tx, b);
    if (!pt && !(mode == 2 && tx < 0)) return -1;
    if (s_can[b].open) mg_can_close(b);                     /* opening it again: start over */
    __HAL_RCC_FDCAN_CLK_ENABLE();
    uint32_t clk = can_kernel_clock();
    can_bus_t *c = &s_can[b];
    memset(&c->h, 0, sizeof c->h);
    c->h.Instance = b ? FDCAN2 : FDCAN1;
    FDCAN_InitTypeDef *in = &c->h.Init;
    if (!can_timing(clk, (uint32_t)bitrate, in)) return -1;
    in->FrameFormat = FDCAN_FRAME_CLASSIC;
    in->Mode = mode == 1 ? FDCAN_MODE_EXTERNAL_LOOPBACK : mode == 2 ? FDCAN_MODE_BUS_MONITORING : FDCAN_MODE_NORMAL;
    in->AutoRetransmission = ENABLE;                        /* resend until acknowledged */
    in->TransmitPause = DISABLE;
    in->ProtocolException = ENABLE;
    in->DataPrescaler = 1; in->DataSyncJumpWidth = 1; in->DataTimeSeg1 = 1; in->DataTimeSeg2 = 1;
    in->MessageRAMOffset = b ? 1280 : 0;                    /* 2560 words, shared */
    in->StdFiltersNbr = 1;
    in->ExtFiltersNbr = 1;
    in->RxFifo0ElmtsNbr = CAN_RXQ;
    in->RxFifo0ElmtSize = FDCAN_DATA_BYTES_8;
    in->RxFifo1ElmtsNbr = 0; in->RxFifo1ElmtSize = FDCAN_DATA_BYTES_8;
    in->RxBuffersNbr = 0; in->RxBufferSize = FDCAN_DATA_BYTES_8;
    in->TxEventsNbr = 0;
    in->TxBuffersNbr = 0;
    in->TxFifoQueueElmtsNbr = 16;
    in->TxFifoQueueMode = FDCAN_TX_FIFO_OPERATION;          /* in order */
    in->TxElmtSize = FDCAN_DATA_BYTES_8;
    if (HAL_FDCAN_Init(&c->h) != HAL_OK) return -1;
    can_accept_all(&c->h);
    c->rx_head = c->rx_tail = 0;
    c->dropped = 0;
    c->tx = (int8_t)(pt ? tx : -1);
    c->rx_pin = (int8_t)rx;
    c->mode = (int8_t)mode;
    if (pt) af_set(tx, pt->af, GPIO_MODE_AF_PP, GPIO_NOPULL);
    af_set(rx, pr->af, GPIO_MODE_AF_PP, GPIO_PULLUP);
    IRQn_Type irq = b ? FDCAN2_IT0_IRQn : FDCAN1_IT0_IRQn;
    NVIC_SetPriority(irq, 5);
    NVIC_EnableIRQ(irq);
    HAL_FDCAN_ActivateNotification(&c->h, FDCAN_IT_RX_FIFO0_NEW_MESSAGE, 0);
    if (HAL_FDCAN_Start(&c->h) != HAL_OK) {
        NVIC_DisableIRQ(irq);
        HAL_FDCAN_DeInit(&c->h);
        return -1;
    }
    c->open = 1;
    return b;
}

static can_bus_t *can_bus(int32_t bus) { return bus >= 0 && bus < 2 && s_can[bus].open ? &s_can[bus] : NULL; }

uint8_t mg_can_send(int32_t bus, int32_t id, mg_sl_u8 data, int32_t flags, int32_t timeout_ms) {
    can_bus_t *c = can_bus(bus);
    if (!c || c->mode == 2 || data.len < 0 || data.len > 8 || id < 0 || flags < 0 || flags > 3) return 0;
    if ((uint32_t)id > ((flags & CAN_FLAG_EXT) ? 0x1FFFFFFFu : 0x7FFu)) return 0;
    FDCAN_TxHeaderTypeDef hd = {
        .Identifier = (uint32_t)id,
        .IdType = (flags & CAN_FLAG_EXT) ? FDCAN_EXTENDED_ID : FDCAN_STANDARD_ID,
        .TxFrameType = (flags & CAN_FLAG_RTR) ? FDCAN_REMOTE_FRAME : FDCAN_DATA_FRAME,
        .DataLength = (uint32_t)data.len,
        .ErrorStateIndicator = FDCAN_ESI_ACTIVE, .BitRateSwitch = FDCAN_BRS_OFF,
        .FDFormat = FDCAN_CLASSIC_CAN, .TxEventFifoControl = FDCAN_NO_TX_EVENTS, .MessageMarker = 0 };
    uint8_t d[8] = {0};
    if (!(flags & CAN_FLAG_RTR)) memcpy(d, data.data, (size_t)data.len);
    uint32_t t0 = HAL_GetTick();
    for (;;) {
        IRQ_WAIT(w);
        {
            HAL_GUARD();
            if (c->h.Instance->PSR & FDCAN_PSR_BO) return 0;   /* bus off: can_recover first */
            if (HAL_FDCAN_GetTxFifoFreeLevel(&c->h) > 0)
                return HAL_FDCAN_AddMessageToTxFifoQ(&c->h, &hd, d) == HAL_OK;
        }
        if (timeout_ms >= 0 && HAL_GetTick() - t0 >= (uint32_t)timeout_ms) return 0;
        irq_sleep(&w);
    }
}

int32_t mg_can_receive(int32_t bus, mg_sl_u8 out, int32_t timeout_ms) {
    can_bus_t *c = can_bus(bus);
    if (!c) return -1;
    uint32_t t0 = HAL_GetTick();
    for (;;) {
        IRQ_WAIT(w);
        {
            HAL_GUARD();
            if (c->rx_tail != c->rx_head) {
                c->last = c->rx[c->rx_tail];
                c->rx_tail = (c->rx_tail + 1) % (CAN_RXQ + 1);
                if (!(c->last.flags & CAN_FLAG_RTR))
                    for (int i = 0; i < c->last.len && i < out.len; i++) out.data[i] = c->last.data[i];
                return c->last.len;
            }
        }
        if (timeout_ms >= 0 && HAL_GetTick() - t0 >= (uint32_t)timeout_ms) return -1;
        irq_sleep(&w);
    }
}

int32_t mg_can_last_id(int32_t bus) { return bus >= 0 && bus < 2 ? (int32_t)s_can[bus].last.id : -1; }
int32_t mg_can_last_flags(int32_t bus) { return bus >= 0 && bus < 2 ? s_can[bus].last.flags : -1; }
int32_t mg_can_available(int32_t bus) {
    can_bus_t *c = can_bus(bus);
    return c ? (int32_t)((c->rx_head + CAN_RXQ + 1 - c->rx_tail) % (CAN_RXQ + 1)) : 0;
}
int64_t mg_can_dropped(int32_t bus) {
    if (bus < 0 || bus > 1) return -1;
    __disable_irq();
    int64_t n = s_can[bus].dropped;
    __enable_irq();
    return n;
}

uint8_t mg_can_filter(int32_t bus, int32_t id, int32_t mask, int32_t flags) {
    HAL_GUARD();
    can_bus_t *c = can_bus(bus);
    if (!c) return 0;
    int ext = (flags & CAN_FLAG_EXT) != 0;
    uint32_t lim = ext ? 0x1FFFFFFFu : 0x7FFu;
    if ((uint32_t)id & ~lim || (uint32_t)mask & ~lim) return 0;
    if (HAL_FDCAN_Stop(&c->h) != HAL_OK) return 0;
    if (!id && !mask && !flags) {
        can_accept_all(&c->h);
    } else {
        FDCAN_FilterTypeDef f = { .IdType = FDCAN_STANDARD_ID, .FilterIndex = 0, .FilterType = FDCAN_FILTER_MASK,
                                  .FilterConfig = FDCAN_FILTER_DISABLE };
        HAL_FDCAN_ConfigFilter(&c->h, &f);                 /* the other kind's filter off */
        f.IdType = FDCAN_EXTENDED_ID;
        HAL_FDCAN_ConfigFilter(&c->h, &f);
        f.IdType = ext ? FDCAN_EXTENDED_ID : FDCAN_STANDARD_ID;
        f.FilterConfig = FDCAN_FILTER_TO_RXFIFO0;
        f.FilterID1 = (uint32_t)id;
        f.FilterID2 = (uint32_t)mask;
        HAL_FDCAN_ConfigFilter(&c->h, &f);
        HAL_FDCAN_ConfigGlobalFilter(&c->h, FDCAN_REJECT, FDCAN_REJECT, FDCAN_FILTER_REMOTE, FDCAN_FILTER_REMOTE);
    }
    HAL_FDCAN_ActivateNotification(&c->h, FDCAN_IT_RX_FIFO0_NEW_MESSAGE, 0);
    return HAL_FDCAN_Start(&c->h) == HAL_OK;
}

int32_t mg_can_state(int32_t bus) {
    can_bus_t *c = can_bus(bus);
    if (!c) return -1;
    uint32_t psr = c->h.Instance->PSR;
    return psr & FDCAN_PSR_BO ? 3 : psr & FDCAN_PSR_EP ? 2 : psr & FDCAN_PSR_EW ? 1 : 0;
}
int32_t mg_can_tx_errors(int32_t bus) {
    can_bus_t *c = can_bus(bus);
    return c ? (int32_t)(c->h.Instance->ECR & FDCAN_ECR_TEC) : -1;
}
int32_t mg_can_rx_errors(int32_t bus) {
    can_bus_t *c = can_bus(bus);
    return c ? (int32_t)((c->h.Instance->ECR & FDCAN_ECR_REC) >> FDCAN_ECR_REC_Pos) : -1;
}

/* Bus off sets INIT; clearing it rejoins after 129 x 11 recessive bits. */
uint8_t mg_can_recover(int32_t bus) {
    HAL_GUARD();
    can_bus_t *c = can_bus(bus);
    if (!c || !(c->h.Instance->PSR & FDCAN_PSR_BO)) return 0;
    c->h.Instance->CCCR &= ~FDCAN_CCCR_INIT;
    return 1;
}

void mg_can_close(int32_t bus) {
    HAL_GUARD();
    can_bus_t *c = can_bus(bus);
    if (!c) return;
    NVIC_DisableIRQ(bus ? FDCAN2_IT0_IRQn : FDCAN1_IT0_IRQn);
    HAL_FDCAN_Stop(&c->h);
    HAL_FDCAN_DeInit(&c->h);
    pin_release(c->tx);
    pin_release(c->rx_pin);
    c->open = 0;
    if (!s_can[0].open && !s_can[1].open) __HAL_RCC_FDCAN_CLK_DISABLE();
}

uint32_t mg_random(void) {
    static uint32_t x;
    if (!x) x = cycles() | 1;
    x ^= x << 13; x ^= x >> 17; x ^= x << 5;
    return x;
}
int32_t mg_free_heap(void) {
    struct mallinfo mi = mallinfo();
    return (int32_t)((&_estack - MSP_RESERVE) - s_brk) + (int32_t)mi.fordblks;
}
int32_t mg_cpu_mhz(void) { return (int32_t)(SystemCoreClock / 1000000u); }
int32_t mg_core_id(void) { return 0; }
int32_t mg_task_priority(int32_t up) {
    if (up < 0) up = 0;
    if (up > PRIO_UP_MAX) up = PRIO_UP_MAX;
    if (!rtos_running()) return 0;
    if (!prio_note(xTaskGetCurrentTaskHandle(), up)) up = 0;
    vTaskPrioritySet(NULL, (UBaseType_t)(GOOSE_PRIO + up));
    return up;
}

void mg_stack_report(void) {
    uint32_t k = crit_enter();
    uint32_t started = s_wrk_started, native = s_wrk_native_max, nsize = s_wrk_native_size;
    uint32_t data = s_wrk_data_max, dsize = s_wrk_data_size;
    crit_exit(k);
    printf("[microgoose] stack report: bytes used, of bytes reserved\n");
    printf("[microgoose]   main: native stack %u of %u",
           (unsigned)native_used((const uint8_t *)PSP_STACK_LO, PSP_STACK_HI - PSP_STACK_LO),
           (unsigned)(PSP_STACK_HI - PSP_STACK_LO));
    if (mg_stack_report_on) {
        /* The main program's data stacks last as long as it does, so each is
           read outside the critical section: the n-th of its entries is
           found again each time, with no copy of the table to keep. A
           worker's are counted as it ends. */
        uint32_t size = 0;
        printf("; data stacks");
        for (int n = 0;; n++) {
            const uint8_t *base = NULL;
            size_t usable = 0;
            k = crit_enter();
            for (int i = 0, seen = 0; i < s_nguards; i++) {
                if (s_guards[i].owner != s_main_task || seen++ != n) continue;
                base = s_guards[i].base;
                usable = s_guards[i].usable;
                break;
            }
            crit_exit(k);
            if (!base) break;
            printf(" %u", (unsigned)data_written(base, usable));
            if (usable > size) size = (uint32_t)usable;
        }
        printf(" of %u each", (unsigned)size);
    }
    printf("\n");
    if (started) {
        printf("[microgoose]   workers: %u started", (unsigned)started);
        if (nsize) {
            printf("; in those that ended, native stack at most %u of %u", (unsigned)native,
                   (unsigned)nsize);
            /* a frame doesn't touch every byte it takes: this close, it may have run past */
            if (native + 256 > nsize) printf(" (too close to tell: it may have run past the end)");
            if (mg_stack_report_on && dsize)
                printf(", a data stack at most %u of %u", (unsigned)data, (unsigned)dsize);
        }
        printf("\n");
    }
    if (!mg_stack_report_on)
        printf("[microgoose]   workers and data stacks aren't measured: build with --stack-report\n");
    fflush(stdout);
}

/* ======================================================================
   Boot
   ====================================================================== */
static int clock_400mhz(void) {
    HAL_PWREx_ConfigSupply(PWR_LDO_SUPPLY);
    __HAL_PWR_VOLTAGESCALING_CONFIG(PWR_REGULATOR_VOLTAGE_SCALE1);
    while (!__HAL_PWR_GET_FLAG(PWR_FLAG_VOSRDY)) {}
    RCC_OscInitTypeDef o = {0};
    o.OscillatorType = RCC_OSCILLATORTYPE_HSI;
    o.HSIState = RCC_HSI_DIV1;
    o.HSICalibrationValue = RCC_HSICALIBRATION_DEFAULT;
    o.PLL.PLLState = RCC_PLL_ON;
    o.PLL.PLLSource = RCC_PLLSOURCE_HSI;         /* 64 MHz, no crystal assumptions */
    o.PLL.PLLM = 4;                              /* 16 MHz */
    o.PLL.PLLN = 50;                             /* 800 MHz VCO */
    o.PLL.PLLP = 2;                              /* 400 MHz */
    o.PLL.PLLQ = 8;
    o.PLL.PLLR = 2;
    o.PLL.PLLRGE = RCC_PLL1VCIRANGE_3;
    o.PLL.PLLVCOSEL = RCC_PLL1VCOWIDE;
    o.PLL.PLLFRACN = 0;
    if (HAL_RCC_OscConfig(&o) != HAL_OK) return 0;
    RCC_ClkInitTypeDef c = {0};
    c.ClockType = RCC_CLOCKTYPE_HCLK | RCC_CLOCKTYPE_SYSCLK | RCC_CLOCKTYPE_PCLK1 |
                  RCC_CLOCKTYPE_PCLK2 | RCC_CLOCKTYPE_D3PCLK1 | RCC_CLOCKTYPE_D1PCLK1;
    c.SYSCLKSource = RCC_SYSCLKSOURCE_PLLCLK;
    c.SYSCLKDivider = RCC_SYSCLK_DIV1;
    c.AHBCLKDivider = RCC_HCLK_DIV2;             /* 200 MHz AXI/AHB */
    c.APB3CLKDivider = RCC_APB3_DIV2;
    c.APB1CLKDivider = RCC_APB1_DIV2;
    c.APB2CLKDivider = RCC_APB2_DIV2;
    c.APB4CLKDivider = RCC_APB4_DIV2;
    return HAL_RCC_ClockConfig(&c, FLASH_LATENCY_2) == HAL_OK;
}

static void goose_task(void *arg) {
    (void)arg;
    static char *argv[] = { "goose", NULL };
    s_main_task = xTaskGetCurrentTaskHandle();
    int code = goose_main(1, argv);
    if (mg_stack_report_on) mg_stack_report();      /* a main() that returns; _exit has its own */
    report_end("exited", code);
    for (;;) __WFI();
}

int main(void) {
    rtt_init();
    HAL_Init();
    /* Keep the debugger able to reach the core while it sleeps. A finished
       program parks in WFI (see _exit); without these bits the H7 gates the
       D1 debug clocks there, and the ST-Link can't examine or reflash the
       chip until it's reset by hand. Costs nothing but sleep-mode power. */
    DBGMCU->CR |= DBGMCU_CR_DBG_SLEEPD1 | DBGMCU_CR_DBG_STOPD1 | DBGMCU_CR_DBG_STANDBYD1 |
                  DBGMCU_CR_DBG_CKD1EN | DBGMCU_CR_DBG_CKD3EN;
    int fast = clock_400mhz();
    SCB_EnableICache();
    SCB_EnableDCache();
    CoreDebug->DEMCR |= CoreDebug_DEMCR_TRCENA_Msk;
    time_start();
    mpu_init();
    setvbuf(stdout, NULL, _IONBF, 0);
    setvbuf(stderr, NULL, _IONBF, 0);
    mgfs_init();            /* the --data files */
    mgfs_attach_stdin();    /* --stdin */
    rtt_printf("\n[microgoose] starting Goose program on STM32H743 at %lu MHz%s (heap %u KB free)\n",
               SystemCoreClock / 1000000u, fast ? "" : " (PLL failed, HSI)",
               (unsigned)(((&_estack - MSP_RESERVE) - s_brk) / 1024));
    /* The program is a task on the DTCM stack, above its guard. */
    static StaticSemaphore_t console;
    s_console = xSemaphoreCreateRecursiveMutexStatic(&console);
    static StaticSemaphore_t hal;
    s_hal = xSemaphoreCreateRecursiveMutexStatic(&hal);
    static StaticTask_t tcb;
    xTaskCreateStatic(goose_task, "main", (PSP_STACK_HI - PSP_STACK_LO) / sizeof(StackType_t), NULL,
                      GOOSE_PRIO, (StackType_t *)PSP_STACK_LO, &tcb);
    vTaskStartScheduler();
    return 0;
}

/* ---- sysconf: the MPU's 32-byte granule stands in for a page; one core ---- */
#include <unistd.h>
long sysconf(int name) {
    switch (name) {
    case _SC_PAGESIZE: return 32;
    case _SC_NPROCESSORS_ONLN: case _SC_NPROCESSORS_CONF: return 1;
    default: errno = EINVAL; return -1;
    }
}
