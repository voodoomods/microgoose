// SPDX-License-Identifier: Apache-2.0
// Copyright 2026 VoodooMods
/* The C side of event_wake.goose: puts a running event timer's interrupts
   at a chosen point after the 1 ms system tick (SysTick's wrap). The H7's
   event timers and SysTick run from the same PLL, so the phase set here
   holds for as long as the timer runs. H7 only. */
#include <stdint.h>
#if defined(STM32H743xx)
#include "stm32h7xx.h"

/* mg_h7.c's event timers, by id - 1000 (its k_ev_tim). */
static TIM_TypeDef *wake_tim(int32_t id) {
    switch (id - 1000) {
    case 0: return TIM5;
    case 1: return TIM6;
    case 2: return TIM7;
    case 3: return TIM12;
    default: return 0;
    }
}

/* CPU cycles since SysTick last wrapped: it counts down from LOAD. */
static uint32_t since_tick(void) { return SysTick->LOAD - SysTick->VAL; }

/* Restarts timer `id`'s count offset_ns after a tick, so each of its
   interrupts comes that long after one. Returns the offset read just
   before the restart, in ns; -1 for no such timer or an offset past the
   tick's period. Interrupts are off for up to 2 ms meanwhile: a tick that
   comes then is handled late, not lost. */
static int32_t timer_phase(int32_t id, int32_t offset_ns) {
    TIM_TypeDef *t = wake_tim(id);
    uint32_t per_us = SystemCoreClock / 1000000u;
    uint32_t want = (uint32_t)((uint64_t)(uint32_t)offset_ns * per_us / 1000u);
    if (!t || offset_ns < 0 || want >= SysTick->LOAD) return -1;
    uint32_t primask = __get_PRIMASK();
    __disable_irq();
    uint32_t prev = since_tick(), now;
    int wrapped = 0;
    for (;;) {                                    /* the next wrap, then the offset */
        now = since_tick();
        if (now < prev) wrapped = 1;
        prev = now;
        if (wrapped && now >= want) break;
    }
    t->EGR = TIM_EGR_UG;                          /* count and prescaler from 0; URS: no event */
    (void)t->EGR;                                 /* the write has reached the timer */
    __set_PRIMASK(primask);
    return (int32_t)((uint64_t)now * 1000u / per_us);
}
#else
static int32_t timer_phase(int32_t id, int32_t offset_ns) { (void)id; (void)offset_ns; return -1; }
#endif
