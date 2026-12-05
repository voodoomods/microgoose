// SPDX-License-Identifier: Apache-2.0
// Copyright 2026 VoodooMods
/* The STM32H7's part of the native C benchmarks, set up the way MicroGoose's
   port (ports/stm32h7/src/mg_h7.c) sets up the chip: 400 MHz from the
   internal oscillator, both caches on, the RTT console at the start of
   DTCM, newlib's malloc over the rest of RAM, the suite as a task at
   priority 1 on the DTCM stack, and a timer interrupt and a pin's at
   priority 3. */
#include <errno.h>
#include <malloc.h>
#include <stddef.h>
#include <string.h>

#include "FreeRTOS.h"
#include "bench_port.h"
#include "queue.h"
#include "stm32h7xx_hal.h"
#include "task.h"

/* ---- RTT console: SEGGER's control block layout, as in mg_h7.c ---- */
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

#define DTCM_BASE 0x20000000u
#define DTCM_END 0x20020000u
#define RTT_UP (DTCM_BASE + 0x100u)
#define RTT_UP_SIZE 0x2000u
#define RTT_DOWN (RTT_UP + RTT_UP_SIZE)
#define STACK_LO 0x20002420u          /* mg_h7.c's PSP_STACK_LO */
#define STACK_HI DTCM_END
static rtt_cb_t *const s_rtt = (rtt_cb_t *)DTCM_BASE;

static void rtt_init(void) {
    memset(s_rtt, 0, sizeof *s_rtt);
    s_rtt->MaxNumUpBuffers = 1;
    s_rtt->MaxNumDownBuffers = 1;
    s_rtt->aUp[0] = (rtt_buf_t){ "Terminal", (char *)RTT_UP, RTT_UP_SIZE, 0, 0, 0 };
    s_rtt->aDown[0] = (rtt_buf_t){ "Terminal", (char *)RTT_DOWN, 16, 0, 0, 0 };
    __DMB();
    memcpy(s_rtt->acID, "SEGGER RTT", 11);
    __DMB();
}

/* Waits up to ~2 s for room when the host isn't reading, then drops. */
static void rtt_raw(const char *p, size_t n) {
    rtt_buf_t *b = &s_rtt->aUp[0];
    uint32_t from = 0;
    while (n) {
        unsigned wr = b->WrOff, rd = b->RdOff;
        unsigned space = rd > wr ? rd - wr - 1 : b->SizeOfBuffer - wr + rd - 1;
        if (!space) {
            if (!from) from = DWT->CYCCNT | 1;
            if (DWT->CYCCNT - from > 2u * SystemCoreClock) return;
            continue;
        }
        from = 0;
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

void bp_write(const char *s, int n) { rtt_raw(s, (size_t)n); }

/* ---- time: a 64-bit cycle count, sampled every tick so no wrap is missed ---- */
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
int64_t bp_now_us(void) { return (int64_t)(cycles64() / (SystemCoreClock / 1000000u)); }

/* ---- heap: newlib's malloc between .bss and the handlers' stack ---- */
extern char end, _estack;
#define MSP_RESERVE (8 * 1024)
static char *s_brk = &end;
void *_sbrk(ptrdiff_t incr) {
    char *prev = s_brk;
    if (s_brk + incr > &_estack - MSP_RESERVE) { errno = ENOMEM; return (void *)-1; }
    s_brk += incr;
    return prev;
}
static int tasks_on(void) {
    return xTaskGetSchedulerState() != taskSCHEDULER_NOT_STARTED && !(SCB->ICSR & SCB_ICSR_VECTACTIVE_Msk);
}
void __malloc_lock(struct _reent *r) { (void)r; if (tasks_on()) vTaskSuspendAll(); }
void __malloc_unlock(struct _reent *r) { (void)r; if (tasks_on()) (void)xTaskResumeAll(); }
void *pvPortMalloc(size_t n) { return malloc(n); }
void vPortFree(void *p) { free(p); }
int32_t bp_free_heap(void) {
    struct mallinfo mi = mallinfo();
    return (int32_t)((&_estack - MSP_RESERVE) - s_brk) + (int32_t)mi.fordblks;
}

int bp_core_id(void) { return 0; }
int bp_cpu_mhz(void) { return (int)(SystemCoreClock / 1000000u); }
int bp_hardware_threads(void) { return 1; }
unsigned bp_worker_prio(void) { return 1; }     /* mg_h7.c's GOOSE_PRIO */
uint32_t bp_stack_depth(uint32_t bytes) { return bytes / sizeof(StackType_t); }

/* ---- the timer: TIM5 at 1 MHz, its interrupt at priority 3 ---- */
static QueueHandle_t s_ticks;
void TIM5_IRQHandler(void) {
    if (!(TIM5->SR & TIM_SR_UIF)) return;
    TIM5->SR = ~TIM_SR_UIF;
    int64_t now = bp_now_us();
    BaseType_t woke = pdFALSE;
    xQueueSendFromISR(s_ticks, &now, &woke);
    portYIELD_FROM_ISR(woke);
}
int bp_timer_start(uint32_t period_us) {
    if (!s_ticks) s_ticks = xQueueCreate(64, sizeof(int64_t));
    xQueueReset(s_ticks);
    RCC->APB1LENR |= RCC_APB1LENR_TIM5EN;
    (void)RCC->APB1LENR;
    TIM5->CR1 = TIM_CR1_URS;
    TIM5->PSC = 200 - 1;                  /* APB1 timers run at 200 MHz */
    TIM5->ARR = period_us - 1;
    TIM5->EGR = TIM_EGR_UG;
    TIM5->SR = 0;
    TIM5->DIER = TIM_DIER_UIE;
    NVIC_SetPriority(TIM5_IRQn, 3);
    NVIC_EnableIRQ(TIM5_IRQn);
    TIM5->CR1 |= TIM_CR1_ARPE | TIM_CR1_CEN;
    return 1;
}
int bp_timer_wait(int64_t *stamp_us, uint32_t timeout_ms) {
    return xQueueReceive(s_ticks, stamp_us, pdMS_TO_TICKS(timeout_ms)) == pdTRUE;
}
void bp_timer_stop(void) {
    TIM5->CR1 = 0;
    TIM5->DIER = 0;
    NVIC_DisableIRQ(TIM5_IRQn);
}

/* ---- the pin: PB0, TIM3's channel 3 puts the wave out, EXTI0 takes its
   rising edges at priority 3. EXTI sees the pin's input in every mode. ---- */
static QueueHandle_t s_edges;
void EXTI0_IRQHandler(void) {
    EXTI_D1->PR1 = 1u;
    int64_t now = bp_now_us();
    BaseType_t woke = pdFALSE;
    xQueueSendFromISR(s_edges, &now, &woke);
    portYIELD_FROM_ISR(woke);
}
int bp_pin_wave(uint32_t hz) {
    if (!hz) { TIM3->CR1 = 0; TIM3->CCER = 0; return 1; }
    RCC->APB1LENR |= RCC_APB1LENR_TIM3EN;
    RCC->AHB4ENR |= RCC_AHB4ENR_GPIOBEN;
    (void)RCC->AHB4ENR;
    uint32_t period = 1000000u / hz;      /* APB1 timers run at 200 MHz: 1 MHz ticks */
    TIM3->CR1 = 0;
    TIM3->PSC = 200 - 1;
    TIM3->ARR = period - 1;
    TIM3->CCMR2 = (TIM3->CCMR2 & ~0xFFu) | (6u << 4) | (1u << 3);   /* channel 3: PWM mode 1, preload */
    TIM3->CCR3 = period / 2;
    TIM3->CCER = TIM_CCER_CC3E;
    TIM3->EGR = TIM_EGR_UG;
    GPIO_InitTypeDef gi = { .Pin = GPIO_PIN_0, .Mode = GPIO_MODE_AF_PP, .Pull = GPIO_NOPULL,
                            .Speed = GPIO_SPEED_FREQ_HIGH, .Alternate = GPIO_AF2_TIM3 };
    HAL_GPIO_Init(GPIOB, &gi);
    TIM3->CR1 = TIM_CR1_ARPE | TIM_CR1_CEN;
    return 1;
}
void bp_pin_watch(int on) {
    if (!s_edges) s_edges = xQueueCreate(64, sizeof(int64_t));
    EXTI_D1->IMR1 &= ~1u;
    EXTI->RTSR1 &= ~1u;
    EXTI_D1->PR1 = 1u;
    xQueueReset(s_edges);
    if (!on) { NVIC_DisableIRQ(EXTI0_IRQn); return; }
    RCC->APB4ENR |= RCC_APB4ENR_SYSCFGEN;
    (void)RCC->APB4ENR;
    SYSCFG->EXTICR[0] = (SYSCFG->EXTICR[0] & ~0xFu) | 1u;           /* line 0: port B */
    EXTI->RTSR1 |= 1u;
    NVIC_SetPriority(EXTI0_IRQn, 3);
    NVIC_EnableIRQ(EXTI0_IRQn);
    EXTI_D1->IMR1 |= 1u;
}
int bp_pin_wait(int64_t *stamp_us, uint32_t timeout_ms) {
    return xQueueReceive(s_edges, stamp_us, pdMS_TO_TICKS(timeout_ms)) == pdTRUE;
}

/* ---- the kernel's hooks, interrupts and faults ---- */
extern void xPortSysTickHandler(void);
void SysTick_Handler(void) {
    HAL_IncTick();
    (void)cycles64();
    if (xTaskGetSchedulerState() != taskSCHEDULER_NOT_STARTED) xPortSysTickHandler();
}
static void die(const char *why) {
    __disable_irq();
    rtt_raw("\n", 1);
    rtt_raw(why, strlen(why));
    rtt_raw("\n[bench] ended by a fault\n", 26);
    for (;;) {}
}
void HardFault_Handler(void) { die("HardFault"); }
void MemManage_Handler(void) { die("MemManage fault"); }
void BusFault_Handler(void) { die("BusFault"); }
void UsageFault_Handler(void) { die("UsageFault"); }
void vApplicationIdleHook(void) { __WFI(); }
void vApplicationStackOverflowHook(TaskHandle_t t, char *name) { (void)t; (void)name; die("stack overflow"); }
void mg_rtos_assert(const char *file, int line) { (void)file; (void)line; die("FreeRTOS assert"); }
void vApplicationGetIdleTaskMemory(StaticTask_t **tcb, StackType_t **stack, uint32_t *words) {
    static StaticTask_t s_idle_tcb;
    static StackType_t s_idle_stack[configMINIMAL_STACK_SIZE];
    *tcb = &s_idle_tcb;
    *stack = s_idle_stack;
    *words = configMINIMAL_STACK_SIZE;
}

/* ---- boot: mg_h7.c's clock_400mhz() and main() ---- */
static int clock_400mhz(void) {
    HAL_PWREx_ConfigSupply(PWR_LDO_SUPPLY);
    __HAL_PWR_VOLTAGESCALING_CONFIG(PWR_REGULATOR_VOLTAGE_SCALE1);
    while (!__HAL_PWR_GET_FLAG(PWR_FLAG_VOSRDY)) {}
    RCC_OscInitTypeDef o = {0};
    o.OscillatorType = RCC_OSCILLATORTYPE_HSI;
    o.HSIState = RCC_HSI_DIV1;
    o.HSICalibrationValue = RCC_HSICALIBRATION_DEFAULT;
    o.PLL.PLLState = RCC_PLL_ON;
    o.PLL.PLLSource = RCC_PLLSOURCE_HSI;
    o.PLL.PLLM = 4;
    o.PLL.PLLN = 50;
    o.PLL.PLLP = 2;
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
    c.AHBCLKDivider = RCC_HCLK_DIV2;
    c.APB3CLKDivider = RCC_APB3_DIV2;
    c.APB1CLKDivider = RCC_APB1_DIV2;
    c.APB2CLKDivider = RCC_APB2_DIV2;
    c.APB4CLKDivider = RCC_APB4_DIV2;
    return HAL_RCC_ClockConfig(&c, FLASH_LATENCY_2) == HAL_OK;
}

static void suite_task(void *arg) {
    (void)arg;
    bench_main();
    for (;;) vTaskDelay(portMAX_DELAY);
}

int main(void) {
    rtt_init();
    HAL_Init();
    DBGMCU->CR |= DBGMCU_CR_DBG_SLEEPD1 | DBGMCU_CR_DBG_STOPD1 | DBGMCU_CR_DBG_STANDBYD1 |
                  DBGMCU_CR_DBG_CKD1EN | DBGMCU_CR_DBG_CKD3EN;
    if (!clock_400mhz()) die("PLL failed");
    SCB_EnableICache();
    SCB_EnableDCache();
    CoreDebug->DEMCR |= CoreDebug_DEMCR_TRCENA_Msk;
    DWT->CYCCNT = 0;
    DWT->CTRL |= DWT_CTRL_CYCCNTENA_Msk;
    static StaticTask_t tcb;
    xTaskCreateStatic(suite_task, "bench", (STACK_HI - STACK_LO) / sizeof(StackType_t), NULL, 1,
                      (StackType_t *)STACK_LO, &tcb);
    vTaskStartScheduler();
    return 0;
}
