// SPDX-License-Identifier: Apache-2.0
// Copyright 2026 VoodooMods
/* The C side of timer_wake.goose, for the ESP32s: when each tick of a 1 ms
   timer was due, and other ways to bring a tick to a waiting task, each
   timed the same way.

   A tick has three times, all on esp_timer's clock:
     due    when the timer was set to go off
     stamp  when the tick's callback or interrupt handler read the clock
     have   when the waiting task has the tick
   esp_timer's periodic timers go off a whole number of periods after
   their first alarm, which tw_arm() reads back right after the timer
   starts (esp_timer_get_next_alarm()). It refuses a value that isn't
   within the period after the start, as when another timer is due first,
   or when the timer isn't esp_timer's (tw_arm_hw() is for a port on a
   hardware timer).
   The hardware timer (variant 4) counts from 0 again at each alarm, so
   its count in the handler is how late the handler is.

   The ways (tw_run's `v`), all with a queue of 64 stamps the waiting task
   blocks on, as bench/c's timer does:
     2 c_task   esp_timer, the callback run by esp_timer's task: the
                  port's own way (variant 1 is the port itself, driven
                  from Goose)
     3 c_isr    esp_timer, the callback run in its interrupt handler.
                  Needs CONFIG_ESP_TIMER_SUPPORTS_ISR_DISPATCH_METHOD.
     4 c_gpt    a hardware timer (GPTimer) whose interrupt is taken on
                  the waiting task's core: bench/c's way. Needs the
                  build to reach esp_driver_gptimer.
   tw_run's `how` is how the task waits:
     0  at its own priority
     1  one priority up while it waits, and back down once it has the tick
     2  as 1, but before it goes back down, a worker that last ran on this
          core and isn't running is offered to the other core, if that
          core is idle: the other core is told to pick its next task, and
          the wait goes on (for at most TW_HAND_US) until it has
   Each tick's record also holds `back`: when the task was at its own
   priority again and running. */
#include <stdint.h>
#include "sdkconfig.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "freertos/queue.h"
#include "freertos/idf_additions.h"
#include "esp_timer.h"
#include "esp_cpu.h"
#include "esp_attr.h"
#include "esp_private/crosscore_int.h"
#include "hal/timer_ll.h"
#if __has_include("driver/gptimer.h")
#include "driver/gptimer.h"
#define TW_GPT 1
#else
#define TW_GPT 0
#endif
#ifdef CONFIG_ESP_TIMER_SUPPORTS_ISR_DISPATCH_METHOD
#define TW_ISR 1
#else
#define TW_ISR 0
#endif

#define TW_MAX 2000
#define TW_HAND_US 50
typedef struct { int32_t disp, wake, back; int8_t wcore; } tw_rec_t;
static tw_rec_t tw_r[TW_MAX];
static int tw_n, tw_missed, tw_handed;
static int64_t tw_base, tw_period;
static volatile int8_t tw_wcore = -1;        /* the core the worker last ran on */
static TaskHandle_t volatile tw_worker;
static QueueHandle_t tw_q;

static int32_t tw_has(int32_t v) { return v == 1 || v == 2 || (v == 3 && TW_ISR) || (v == 4 && TW_GPT); }
static int32_t tw_cores(void) { return portNUM_PROCESSORS; }
static int32_t tw_core(void) { return esp_cpu_get_core_id(); }

/* The worker calls these: once at its start, then as it spins. */
static void tw_worker_start(void) { tw_wcore = (int8_t)esp_cpu_get_core_id(); tw_worker = xTaskGetCurrentTaskHandle(); }
static void tw_worker_mark(void) { tw_wcore = (int8_t)esp_cpu_get_core_id(); }
static void tw_worker_end(void) { tw_worker = NULL; tw_wcore = -1; }

/* Puts the worker on the calling task's core, with the other core idle:
   a task one priority up spins on the other core for 5 ms while the
   caller waits, so a worker there has nowhere to run but here. Up to 20
   times. 1 if the worker last ran on this core. */
static void tw_hog(void *arg) {
    int64_t until = esp_timer_get_time() + 5000;
    while (esp_timer_get_time() < until) {}
    xTaskNotifyGive((TaskHandle_t)arg);
    vTaskDelete(NULL);
}
static int32_t tw_worker_here(void) {
    int me = esp_cpu_get_core_id();
    for (int i = 0; i < 20 && tw_wcore != me; i++) {
        if (xTaskCreatePinnedToCore(tw_hog, "tw_hog", 2048, xTaskGetCurrentTaskHandle(),
                                    uxTaskPriorityGet(NULL) + 1, NULL, !me) != pdPASS) break;
        ulTaskNotifyTake(pdTRUE, pdMS_TO_TICKS(50));
    }
    return tw_wcore == me;
}
static void tw_reset(void) { tw_n = 0; tw_missed = 0; tw_handed = 0; }

/* Call right after a periodic esp_timer starts: 1 if its first alarm was
   read back. */
static int32_t tw_arm(int64_t period) {
    int64_t now = esp_timer_get_time(), next = esp_timer_get_next_alarm();
    tw_n = 0; tw_missed = 0; tw_handed = 0;
    tw_period = period;
    tw_base = next;
    return next > now && next <= now + period && next > now + period - 300;
}

/* For a port whose timer is the first hardware timer (timer 0 of group 0,
   the first a GPTimer gets), counting microseconds from 0 again at each
   alarm: its count is the time since the last tick was due.
   tw_hw_running(): 1 if that timer is counting. tw_arm_hw(): start the
   records. tw_rec_hw(): a tick the task has, with the timer's count read
   just before `have`; the count less (have - stamp) is how late the stamp
   was. A tick the task has more than a period late has a count that has
   started again, so periods are added until the stamp isn't early. */
#if CONFIG_IDF_TARGET_ESP32
#define TW_HW_UPDATE update.tx_update
#else
#define TW_HW_UPDATE update.tn_update
#endif
/* As timer_ll_trigger_soft_capture() and timer_ll_get_counter_value(), but
   it gives up (-1) if the count isn't latched: a timer with no clock. */
static int64_t tw_hw_count(void) {
    timg_dev_t *hw = TIMER_LL_GET_HW(0);
    hw->hw_timer[0].TW_HW_UPDATE = 1;
    for (int i = 0; hw->hw_timer[0].TW_HW_UPDATE; i++) if (i > 10000) return -1;
    return (int64_t)timer_ll_get_counter_value(hw, 0);
}
static int32_t tw_hw_running(void) {
    int64_t a = tw_hw_count(), until = esp_timer_get_time() + 30;
    while (esp_timer_get_time() < until) {}
    return tw_hw_count() > a;
}
static void tw_arm_hw(int64_t period) {
    tw_n = 0; tw_missed = 0; tw_handed = 0;
    tw_period = period;
    tw_base = 0;
}
static void tw_rec_hw(int64_t stamp, int64_t have, int64_t count) {
    if (tw_n >= TW_MAX) return;
    int64_t disp = count - (have - stamp);
    while (disp < 0) disp += tw_period;
    tw_r[tw_n++] = (tw_rec_t){ (int32_t)disp, (int32_t)(have - stamp), (int32_t)(have - stamp), tw_wcore };
}

/* A fixed piece of work, for timing what ticks cost the task doing it. */
static int64_t tw_work(int64_t n) {
    uint32_t x = 1;
    for (int64_t i = 0; i < n; i++) x = x * 1664525u + 1013904223u;
    return x;
}

/* A tick the task has: `stamp` from its callback, `have` and `back` read
   by the task. A tick stamped more than a period late counts as on time
   for a later one; a wait that long shows in `wake`. */
static void tw_rec(int64_t stamp, int64_t have, int64_t back) {
    if (tw_n >= TW_MAX) return;
    int64_t d = stamp - tw_base;
    tw_r[tw_n++] = (tw_rec_t){ (int32_t)(d < 0 ? d : d % tw_period), (int32_t)(have - stamp),
                               (int32_t)(back - stamp), tw_wcore };
}
static void tw_miss(void) { tw_missed++; }

/* For the port's ticks, from Goose: tw_have() right after event_wait()
   returns reads the clock (and first, for a port on the hardware timer,
   that timer's count); tw_rec_have() then records the tick. */
static int64_t tw_have_us, tw_have_count;
static void tw_have(int32_t hw) {
    if (hw) tw_have_count = tw_hw_count();
    tw_have_us = esp_timer_get_time();
}
static void tw_rec_have(int64_t stamp, int32_t hw) {
    if (hw) tw_rec_hw(stamp, tw_have_us, tw_have_count);
    else tw_rec(stamp, tw_have_us, tw_have_us);
}
static void tw_drop(int32_t first) {                 /* forget the first ticks: the warm-up */
    if (first > tw_n) first = tw_n;
    for (int i = first; i < tw_n; i++) tw_r[i - first] = tw_r[i];
    tw_n -= first;
}

/* field: 0 due to stamp, 1 stamp to have, 2 due to have, 3 due to back.
   wcore: -2 every tick, else only ticks with the worker last on that core. */
static int32_t tw_val(int field, const tw_rec_t *r) {
    return field == 0 ? r->disp : field == 1 ? r->wake : field == 2 ? r->disp + r->wake : r->disp + r->back;
}
static int32_t tw_sorted[TW_MAX];
static int64_t tw_count(int32_t field, int32_t wcore) {
    int n = 0;
    for (int i = 0; i < tw_n; i++) {
        if (wcore != -2 && tw_r[i].wcore != wcore) continue;
        int32_t v = tw_val(field, &tw_r[i]);
        int j = n++;
        while (j > 0 && tw_sorted[j - 1] > v) { tw_sorted[j] = tw_sorted[j - 1]; j--; }
        tw_sorted[j] = v;
    }
    return n;
}
/* After tw_count(): the value `permille` of the way up (0 lowest, 1000 highest). */
static int64_t tw_at(int32_t permille, int64_t n) {
    if (n <= 0) return -1;
    int64_t i = (n - 1) * permille / 1000;
    return tw_sorted[i];
}
static int64_t tw_over(int32_t us, int64_t n) {       /* how many are `us` or more */
    int64_t k = 0;
    for (int i = 0; i < n; i++) if (tw_sorted[i] >= us) k++;
    return k;
}
static int64_t tw_missed_n(void) { return tw_missed; }
static int64_t tw_handed_n(void) { return tw_handed; }

/* ---- the C ways ---- */
static void tw_cb_task(void *arg) {
    (void)arg;
    int64_t now = esp_timer_get_time();
    xQueueSend(tw_q, &now, 0);
}
#if TW_ISR
static void IRAM_ATTR tw_cb_isr(void *arg) {
    (void)arg;
    int64_t now = esp_timer_get_time();
    BaseType_t woke = pdFALSE;
    xQueueSendFromISR(tw_q, &now, &woke);
    if (woke) esp_timer_isr_dispatch_need_yield();
}
#endif
#if TW_GPT
static bool IRAM_ATTR tw_cb_gpt(gptimer_handle_t t, const gptimer_alarm_event_data_t *e, void *arg) {
    (void)t; (void)arg;
    /* the stamp, less how late the handler is: the queue carries `due` */
    int64_t now = esp_timer_get_time();
    int64_t late = (int64_t)(e->count_value >= e->alarm_value ? e->count_value - e->alarm_value : e->count_value);
    int64_t both[2] = { now, late };
    BaseType_t woke = pdFALSE;
    xQueueSendFromISR(tw_q, both, &woke);
    return woke == pdTRUE;
}
#endif

/* Offers a worker this task has just pushed off this core to the other
   core, if that one is idle. 1 if the other core took it. */
static int tw_hand_over(void) {
#if portNUM_PROCESSORS > 1
    TaskHandle_t w = tw_worker;
    int other = !esp_cpu_get_core_id();
    if (!w || eTaskGetState(w) != eReady) return 0;
    if (xTaskGetCurrentTaskHandleForCore(other) != xTaskGetIdleTaskHandleForCore(other)) return 0;
    esp_crosscore_int_send_yield(other);
    int64_t until = esp_timer_get_time() + TW_HAND_US;
    while (esp_timer_get_time() < until)
        if (xTaskGetCurrentTaskHandleForCore(other) == w) return 1;
#endif
    return 0;
}

/* `ticks` ticks of way `v` after `warm` not counted. -1: no such way here,
   -2: the timer didn't start, -3: its first alarm couldn't be read. */
static int32_t tw_run(int32_t v, int32_t how, int32_t period, int32_t warm, int32_t ticks) {
    if (v < 2 || !tw_has(v)) return -1;
    if (!tw_q) tw_q = xQueueCreate(64, 2 * sizeof(int64_t));
    xQueueReset(tw_q);
    esp_timer_handle_t et = NULL;
    UBaseType_t prio = uxTaskPriorityGet(NULL);
#if TW_GPT
    gptimer_handle_t gt = NULL;
#endif
    if (v == 2 || v == 3) {
        esp_timer_create_args_t a = { .callback = tw_cb_task, .dispatch_method = ESP_TIMER_TASK,
                                      .name = "tw", .skip_unhandled_events = true };
#if TW_ISR
        if (v == 3) { a.callback = tw_cb_isr; a.dispatch_method = ESP_TIMER_ISR; }
#endif
        if (esp_timer_create(&a, &et) != ESP_OK) return -2;
        if (esp_timer_start_periodic(et, (uint64_t)period) != ESP_OK) { esp_timer_delete(et); return -2; }
        if (!tw_arm(period)) { esp_timer_stop(et); esp_timer_delete(et); return -3; }
    } else {
#if TW_GPT
        gptimer_config_t c = { .clk_src = GPTIMER_CLK_SRC_DEFAULT, .direction = GPTIMER_COUNT_UP,
                               .resolution_hz = 1000000 };
        if (gptimer_new_timer(&c, &gt) != ESP_OK) return -2;
        gptimer_event_callbacks_t cb = { .on_alarm = tw_cb_gpt };
        gptimer_register_event_callbacks(gt, &cb, NULL);
        gptimer_alarm_config_t al = { .alarm_count = (uint64_t)period, .reload_count = 0,
                                      .flags.auto_reload_on_alarm = true };
        gptimer_set_alarm_action(gt, &al);
        gptimer_enable(gt);
        tw_n = 0; tw_missed = 0; tw_handed = 0; tw_period = period; tw_base = 0;
        gptimer_start(gt);
#endif
    }
    for (int i = 0; i < warm + ticks; i++) {
        int64_t both[2] = { 0, 0 };
        if (how) vTaskPrioritySet(NULL, prio + 1);
        int got = xQueueReceive(tw_q, both, pdMS_TO_TICKS(100)) == pdTRUE;
        int64_t have = esp_timer_get_time();
        if (how == 2 && tw_hand_over()) tw_handed++;
        if (how) vTaskPrioritySet(NULL, prio);
        int64_t back = esp_timer_get_time();
        if (!got) { tw_missed++; continue; }
        if (v == 4) {                                /* due = stamp - late, so disp = late */
            if (tw_n < TW_MAX)
                tw_r[tw_n++] = (tw_rec_t){ (int32_t)both[1], (int32_t)(have - both[0]),
                                           (int32_t)(back - both[0]), tw_wcore };
        } else tw_rec(both[0], have, back);
    }
    if (et) { esp_timer_stop(et); esp_timer_delete(et); }
#if TW_GPT
    if (gt) { gptimer_stop(gt); gptimer_disable(gt); gptimer_del_timer(gt); }
#endif
    tw_drop(warm);
    return tw_n;
}
