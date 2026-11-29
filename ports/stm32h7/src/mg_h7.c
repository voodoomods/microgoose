// SPDX-License-Identifier: Apache-2.0
// Copyright 2026 VoodooMods
/* MicroGoose port: STM32H743 (DevEBox H743VITX), bare metal, no RTOS.

   - 400 MHz from HSI via PLL1, I/D caches on.
   - Console: SEGGER-RTT-compatible up buffer in DTCM, read by OpenOCD over
     the ST-Link (no UART wiring). DTCM is never cached, so the debugger
     always sees what the CPU wrote.
   - Goose data stacks: heap (AXI SRAM), each followed by a 32-byte guard
     made no-access with the Cortex-M7 MPU -- a real hardware guard, so a
     runaway push faults exactly like hitting the guard page on a desktop.
   - The Goose program runs on PSP, on a stack in DTCM with its own MPU
     guard, so native stack overflow faults too.
   - Single-threaded: pthread_create fails, so thread_spawn reports it. */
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
static void rtt_write(const char *p, size_t n) {          /* stdout, and ours */
    if (s_red) { rtt_raw("[0m", 4); s_red = 0; }
    rtt_raw(p, n);
}
static void rtt_write_err(const char *p, size_t n) {
    if (!s_red) { rtt_raw("[31m", 5); s_red = 1; }
    rtt_raw(p, n);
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
int _open(const char *path, int flags, int mode) {
    (void)mode;
    int fd = mgfs_open(path, flags);
    return fd < 0 ? -1 : fd + 3;
}
int fsync(int fd) { (void)fd; return 0; }
/* One thread: stdio's per-stream locks have nothing to exclude. */
void flockfile(FILE *f) { (void)f; }
void funlockfile(FILE *f) { (void)f; }

static volatile int s_ended;
static int check_canaries(void);
static int s_unguarded_max;
static void report_end(const char *how, int code) {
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

void _exit(int code) {
    report_end("exited", code);
    for (;;) __WFI();
}

/* ======================================================================
   Time
   ====================================================================== */
/* 64-bit cycle count from the 32-bit DWT counter, which wraps every ~10.7 s
   at 400 MHz; SysTick samples it every 1 ms, so no wrap is ever missed. */
static uint32_t s_cyc_last, s_cyc_hi;
static uint64_t cycles64(void) {
    uint32_t primask = __get_PRIMASK();
    __disable_irq();
    uint32_t c = DWT->CYCCNT;
    if (c < s_cyc_last) s_cyc_hi++;
    s_cyc_last = c;
    uint64_t v = ((uint64_t)s_cyc_hi << 32) | c;
    __set_PRIMASK(primask);
    return v;
}

int clock_gettime(clockid_t id, struct timespec *ts) {
    (void)id;
    uint64_t ns = cycles64() * 1000u / (SystemCoreClock / 1000000u);
    ts->tv_sec = (time_t)(ns / 1000000000u);
    ts->tv_nsec = (long)(ns % 1000000000u);
    return 0;
}

int nanosleep(const struct timespec *req, struct timespec *rem) {
    uint64_t us = (uint64_t)req->tv_sec * 1000000u + (uint64_t)req->tv_nsec / 1000u;
    if (us >= 1000) HAL_Delay((uint32_t)(us / 1000u));
    else {
        uint32_t t0 = cycles(), n = (uint32_t)us * (SystemCoreClock / 1000000u);
        while (cycles() - t0 < n) {}
    }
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
typedef struct { uint8_t *base; uint8_t *guard; size_t usable; int region; } guard_t;
static guard_t s_guards[MAX_GUARDS];
static int s_nguards;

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

void *mmap(void *addr, size_t len, int prot, int flags, int fd, off_t off) {
    (void)addr; (void)prot; (void)fd; (void)off;
    if (!(flags & MAP_ANONYMOUS) || (flags & MAP_FIXED)) { errno = ENOTSUP; return MAP_FAILED; }
    uint8_t *p = memalign(GUARD_BYTES, len);   /* len = usable + GS_STACK_GAP (32) */
    if (!p) { errno = ENOMEM; return MAP_FAILED; }
    if (s_nguards < MAX_GUARDS)
        s_guards[s_nguards++] = (guard_t){ p, NULL, len, -1 };
    return p;
}

int mprotect(void *addr, size_t len, int prot) {
    (void)len;
    if (prot != PROT_NONE) return 0;
    for (int i = 0; i < s_nguards; i++) {
        guard_t *g = &s_guards[i];
        if ((uint8_t *)addr >= g->base && (uint8_t *)addr < g->base + g->usable) {
            g->guard = (uint8_t *)(((uintptr_t)addr + GUARD_BYTES - 1) & ~(uintptr_t)(GUARD_BYTES - 1));
            g->usable = (size_t)((uint8_t *)addr - g->base);
            /* find a free MPU region */
            for (uint32_t r = MPU_FIRST_GUARD; r < MPU_REGIONS; r++) {
                int used = 0;
                for (int j = 0; j < s_nguards; j++) used |= s_guards[j].region == (int)r;
                if (!used) { g->region = (int)r; mpu_set(r, (uint32_t)g->guard, 1); break; }
            }
            if (g->region < 0) {
                memset(g->guard, CANARY, GUARD_BYTES);
                int n = 0;
                for (int j = 0; j < s_nguards; j++) n += s_guards[j].guard && s_guards[j].region < 0;
                if (n > s_unguarded_max) s_unguarded_max = n;
            }
            return 0;
        }
    }
    return 0;
}

int munmap(void *addr, size_t len) {
    (void)len;
    for (int i = 0; i < s_nguards; i++) {
        if (s_guards[i].base == addr) {
            if (s_guards[i].region >= 0) mpu_set((uint32_t)s_guards[i].region, 0, 0);
            s_guards[i] = s_guards[--s_nguards];
            break;
        }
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
               "ran past its end; raise --reserve)\n", (unsigned)g->usable, g->base);
    return 1;
}

static void fault_report(const char *kind) {
    uint32_t cfsr = SCB->CFSR, mmfar = SCB->MMFAR;
    int mmarvalid = (cfsr & SCB_CFSR_MMARVALID_Msk) != 0;
    if (mmarvalid && mmfar >= PSP_GUARD_ADDR && mmfar < PSP_GUARD_ADDR + GUARD_BYTES) {
        rtt_puts("\ngoose runtime error: native call stack overflow\n");
    } else if (mmarvalid) {
        for (int i = 0; i < s_nguards; i++) {
            guard_t *g = &s_guards[i];
            if (g->guard && mmfar >= (uint32_t)g->guard && mmfar < (uint32_t)g->guard + GUARD_BYTES) {
                rtt_printf("\ngoose runtime error: data stack overflow (the %u-byte data stack at %p "
                           "is full; raise --reserve)\n", (unsigned)g->usable, g->base);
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
void SysTick_Handler(void) {
    HAL_IncTick();
    (void)cycles64();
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


int pthread_create(pthread_t *t, const pthread_attr_t *a, void *(*fn)(void *), void *arg) {
    (void)t; (void)a; (void)fn; (void)arg;
    return EAGAIN;   /* no RTOS on this port */
}
pthread_t pthread_self(void) { return 1; }
int pthread_attr_init(pthread_attr_t *a) { (void)a; return 0; }
int pthread_attr_destroy(pthread_attr_t *a) { (void)a; return 0; }
int pthread_attr_setdetachstate(pthread_attr_t *a, int s) { (void)a; (void)s; return 0; }
int pthread_attr_setstacksize(pthread_attr_t *a, size_t s) { (void)a; (void)s; return 0; }
int pthread_mutex_init(pthread_mutex_t *m, const pthread_mutexattr_t *a) { (void)m; (void)a; return 0; }
int pthread_mutex_destroy(pthread_mutex_t *m) { (void)m; return 0; }
int pthread_mutex_lock(pthread_mutex_t *m) { (void)m; return 0; }
int pthread_mutex_unlock(pthread_mutex_t *m) { (void)m; return 0; }
int pthread_cond_init(pthread_cond_t *c, const pthread_condattr_t *a) { (void)c; (void)a; return 0; }
int pthread_cond_destroy(pthread_cond_t *c) { (void)c; return 0; }
int pthread_cond_wait(pthread_cond_t *c, pthread_mutex_t *m) { (void)c; (void)m; return 0; }
int pthread_cond_timedwait(pthread_cond_t *c, pthread_mutex_t *m, const struct timespec *t) { (void)c; (void)m; (void)t; return ETIMEDOUT; }
int pthread_cond_signal(pthread_cond_t *c) { (void)c; return 0; }
int pthread_cond_broadcast(pthread_cond_t *c) { (void)c; return 0; }
int pthread_condattr_init(pthread_condattr_t *a) { (void)a; return 0; }
int pthread_condattr_destroy(pthread_condattr_t *a) { (void)a; return 0; }
int pthread_condattr_setclock(pthread_condattr_t *a, int c) { (void)a; (void)c; return 0; }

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
void mg_delay_ms(int32_t ms) { if (ms > 0) HAL_Delay((uint32_t)ms); }
int64_t mg_millis(void) { return (int64_t)HAL_GetTick(); }
int64_t mg_micros(void) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (int64_t)ts.tv_sec * 1000000 + ts.tv_nsec / 1000;
}
void mg_yield(void) {}

static GPIO_TypeDef *port_of(int32_t pin) {
    static GPIO_TypeDef *const ports[] = { GPIOA, GPIOB, GPIOC, GPIOD, GPIOE };
    int k = pin / 16;
    if (k < 0 || k >= 5) return NULL;
    RCC->AHB4ENR |= 1u << k;   /* GPIOxEN bits are 0..10 in port order */
    (void)RCC->AHB4ENR;
    return ports[k];
}
void mg_pin_output(int32_t pin) {
    GPIO_TypeDef *g = port_of(pin);
    if (!g) return;
    GPIO_InitTypeDef c = { .Pin = 1u << (pin % 16), .Mode = GPIO_MODE_OUTPUT_PP,
                           .Pull = GPIO_NOPULL, .Speed = GPIO_SPEED_FREQ_LOW };
    HAL_GPIO_Init(g, &c);
}
void mg_pin_input(int32_t pin, int32_t pull) {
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
void mg_rgb_init(int32_t pin) { (void)pin; }        /* no WS2812 on this board */
void mg_rgb(int32_t r, int32_t g, int32_t b) { (void)r; (void)g; (void)b; }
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
    int ch = adc_pin(pin);
    return ch < 0 ? -1 : adc_convert(ADC1, (uint32_t)ch, ADC_SMP_PIN);
}
int32_t mg_adc_to_mv(int32_t pin, int32_t raw) {
    if (adc_channel(pin) < 0 || raw < 0 || raw > ADC_FULL) return -1;
    return (int32_t)(((int64_t)raw * s_vdda_mv + ADC_FULL / 2) / ADC_FULL);
}
int32_t mg_adc_read_mv(int32_t pin) {
    int32_t raw = mg_adc_read_raw(pin);
    return raw < 0 ? -1 : mg_adc_to_mv(pin, raw);
}
int32_t mg_adc_bits(void) { return 16; }
int32_t mg_adc_range(int32_t pin, int32_t max_mv) {
    (void)max_mv;                                 /* one range: 0 .. VDDA */
    return adc_pin(pin) < 0 ? -1 : s_vdda_mv;
}
int32_t mg_adc_capture(int32_t pin, int32_t rate_hz, mg_sl_u16 out) {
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
    adc3_up();                                       /* VDDA, for the scale */
    return mg_dac_write(pin, (int32_t)(((int64_t)mv * 4095 + s_vdda_mv / 2) / s_vdda_mv));
}
void mg_dac_off(int32_t pin) {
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
    const pwm_pin_t *p = pwm_pin(pin);
    if (!p || freq_hz <= 0) return -1;
    int t = p->tim, c = p->ch - 1, others = 0;
    if (s_ch_pin[t][c] && s_ch_pin[t][c] != pin + 1) return -1;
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
    const pwm_pin_t *p = pwm_running(pin);
    if (!p) return 0;
    if (!(duty >= 0.0f)) duty = 0.0f;                          /* NaN too */
    if (duty > 1.0f) duty = 1.0f;
    pwm_ccr(p, (uint32_t)((double)duty * s_tim_arr1[p->tim] + 0.5));
    return 1;
}

uint8_t mg_pwm_pulse_us(int32_t pin, int32_t us) {
    const pwm_pin_t *p = pwm_running(pin);
    if (!p || us < 0) return 0;
    uint64_t ticks = ((uint64_t)us * s_tim_tick_hz[p->tim] + 500000) / 1000000;
    pwm_ccr(p, ticks > 0xFFFFFFFFull ? 0xFFFFFFFFu : (uint32_t)ticks);
    return 1;
}

void mg_pwm_stop(int32_t pin) {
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

static void run_goose(void) {
    static char *argv[] = { "goose", NULL };
    int code = goose_main(1, argv);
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
    DWT->CYCCNT = 0;
    DWT->CTRL |= DWT_CTRL_CYCCNTENA_Msk;
    mpu_init();
    setvbuf(stdout, NULL, _IONBF, 0);
    setvbuf(stderr, NULL, _IONBF, 0);
    mgfs_init();            /* the --data files */
    mgfs_attach_stdin();    /* --stdin */
    rtt_printf("\n[microgoose] starting Goose program on STM32H743 at %lu MHz%s (heap %u KB free)\n",
               SystemCoreClock / 1000000u, fast ? "" : " (PLL failed, HSI)",
               (unsigned)(((&_estack - MSP_RESERVE) - s_brk) / 1024));
    /* Run the program in thread mode on PSP, on the DTCM stack. */
    __set_PSP(PSP_STACK_HI);
    __set_CONTROL(__get_CONTROL() | CONTROL_SPSEL_Msk);
    __ISB();
    run_goose();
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
