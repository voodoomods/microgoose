// SPDX-License-Identifier: Apache-2.0
// Copyright 2026 VoodooMods
/* MicroGoose: boots a Goose program on ESP-IDF.

   The generated C defines `int main(int, char **)`; MicroGoose compiles it
   with -Dmain=goose_main and runs it here in a FreeRTOS task of its own,
   with a native stack large enough for the runtime (it keeps 4 KB path
   buffers on the stack for os calls). */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "esp_timer.h"
#include "esp_rom_sys.h"
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "esp_private/panic_internal.h"
#include "xtensa/config/core-isa.h"
#include "sdkconfig.h"

#include "microgoose.h"

int goose_main(int argc, char **argv);

static TaskHandle_t s_task;
static volatile int s_exit_code = -1;

static void mg_report_exit(int code) {
    fflush(stdout);
    fflush(stderr);
    mg_check_guards();
    if (mg_stack_report_on) mg_stack_report_print();
    printf("\n[microgoose] program exited with code %d (free heap %u", code,
           (unsigned)heap_caps_get_free_size(MALLOC_CAP_8BIT));
    if (mg_stack_waits())
        printf("; %u stacks waited for finished workers to be freed", mg_stack_waits());
    printf(")\n");
    fflush(stdout);
}

/* The runtime ends a program with _Exit/_exit (gs_end): an abort() and a
   reboot loop under ESP-IDF. Instead report and park the calling task. */
void __real__exit(int code);
void __wrap__exit(int code) {
    s_exit_code = code;
    mg_report_exit(code);
    for (;;) vTaskSuspend(NULL);
}
void __wrap__Exit(int code) { __wrap__exit(code); }

/* The runtime ends every program, and every runtime error, with
   fflush(NULL): flush all streams. ESP-IDF 6's picolibc (tinystdio)
   dereferences the NULL instead, so a Goose runtime error crashed with
   LoadProhibited before its message was out. */
int __real_fflush(FILE *f);
int __wrap_fflush(FILE *f) {
    if (f) return __real_fflush(f);
    int a = __real_fflush(stdout), b = __real_fflush(stderr);
    return a ? a : b;
}
void __wrap_exit(int code) { __wrap__exit(code); }

/* A hardware watchpoint on a data stack's guard zone: say so in Goose's own
   words before ESP-IDF's register dump. */
void __real_esp_panic_handler(panic_info_t *info);
extern void (*mg_crash_hook)(const char *msg);             /* mg_fs_vfs.c */

/* A task that ran past the end of its native stack. FreeRTOS fills a new
   stack with 0xA5 and checks its last bytes when the task is switched out,
   but a task that overflows usually crashes first, on what it overwrote or
   on what overwrote it, and the crash names neither: a worker with a 2 KB
   stack that wrote a file ended as an IllegalInstruction with a corrupted
   backtrace. So when the board crashes, the task running on each core is
   looked at: how many bytes at the low end of its stack still hold the
   fill. That worker had 176: a call's frame doesn't write every byte it
   takes, so a stack can be passed with its last bytes untouched. Fewer
   than MG_NATIVE_CHECK left is reported as the likely cause. */
#define MG_NATIVE_FILL 0xA5u        /* tasks.c's tskSTACK_FILL_BYTE */
#define MG_NATIVE_CHECK 256
static const char *mg_native_overflow(int *left) {
    for (int core = 0; core < portNUM_PROCESSORS; core++) {
        TaskHandle_t t = xTaskGetCurrentTaskHandleForCore(core);
        const uint8_t *lo = t ? (const uint8_t *)xTaskGetStackStart(t) : NULL;
        int n = 0;
        while (lo && n < MG_NATIVE_CHECK && lo[n] == MG_NATIVE_FILL) n++;
        if (lo && n < MG_NATIVE_CHECK) {
            *left = n;
            return pcTaskGetName(t);
        }
    }
    return NULL;
}

void __wrap_esp_panic_handler(panic_info_t *info) {
    int overflow = 0;
    if (info->exception == PANIC_EXCEPTION_DEBUG) {
        int cause;
        __asm__ volatile("rsr.debugcause %0" : "=r"(cause));
        if (cause & XCHAL_DEBUGCAUSE_DBREAK_MASK) {
            int wp = (cause & (1 << 8)) ? 1 : 0;
            void *base;
            size_t usable;
            if (mg_guard_for_watchpoint(info->core, wp, &base, &usable)) {
                esp_rom_printf("\ngoose runtime error: data stack overflow "
                               "(the %u-byte data stack at %p is full; raise "
                               "--reserve)\n", (unsigned)usable, base);
                overflow = 1;
            }
        }
    }
    int left = 0;
    const char *native = overflow ? NULL : mg_native_overflow(&left);
    int worker = native && !strcmp(native, "pthread");      /* ESP-IDF's name for a pthread's task */
    if (native)
        esp_rom_printf("\ngoose runtime error: native call stack overflow, most likely (%s had "
                       "%d bytes of its native stack untouched when the board crashed%s)\n",
                       worker ? "a worker" : !strcmp(native, "goose") ? "the main program" : native,
                       left, worker ? "; raise --worker-stack" : "");
    if (mg_crash_hook) {      /* the network console shows it after the restart */
        char note[240];
        snprintf(note, sizeof note,
                 "\n%s[microgoose] the board crashed: %s (core %d). Rebooting...\n",
                 overflow ? "goose runtime error: data stack overflow (raise --reserve)\n"
                 : worker ? "goose runtime error: native call stack overflow, most likely (raise "
                            "--worker-stack)\n"
                 : native ? "goose runtime error: native call stack overflow, most likely\n" : "",
                 info->reason ? info->reason : "unknown cause", info->core);
        mg_crash_hook(note);
    }
    __real_esp_panic_handler(info);
}

static void mg_guard_timer(void *arg) {
    (void)arg;
    if (mg_check_guards()) abort();
}

static void goose_task(void *arg) {
    (void)arg;
    static char *argv[] = { "goose", NULL };
    mg_stack_report_main(xTaskGetCurrentTaskHandle());
    int code = goose_main(1, argv);
    mg_report_exit(code);
    vTaskDelete(NULL);
}

void app_main(void) {
    mg_fs_mount();          /* the --data files at /mg, --stdin, stderr in red */
    /* The runtime sets a clock on its condition variables, which ESP-IDF's
       pthreads ignore (and warn about each time): monotonic is all it has. */
    esp_log_level_set("esp_pthread", ESP_LOG_ERROR);
    mg_cfg_boot();          /* networked programs: WiFi, network console, updates */
    printf("\n[microgoose] starting Goose program (free heap %u, internal %u, psram %u)\n",
           (unsigned)heap_caps_get_free_size(MALLOC_CAP_8BIT),
           (unsigned)heap_caps_get_free_size(MALLOC_CAP_INTERNAL),
           (unsigned)heap_caps_get_free_size(MALLOC_CAP_SPIRAM));

    const esp_timer_create_args_t ta = { .callback = mg_guard_timer, .name = "mg_guard" };
    esp_timer_handle_t t;
    if (esp_timer_create(&ta, &t) == ESP_OK)
        esp_timer_start_periodic(t, 100 * 1000);   /* re-check canaries every 100 ms */

    xTaskCreatePinnedToCore(goose_task, "goose", CONFIG_MICROGOOSE_TASK_STACK, NULL,
                            5, &s_task, 1);
}
