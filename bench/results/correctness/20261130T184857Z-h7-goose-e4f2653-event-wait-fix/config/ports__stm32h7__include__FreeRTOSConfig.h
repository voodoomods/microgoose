// SPDX-License-Identifier: Apache-2.0
// Copyright 2026 VoodooMods
/* FreeRTOS settings for the MicroGoose STM32H7 port. Goose threads are its
   tasks (see the pthread layer in mg_h7.c); they run at one priority,
   sharing the CPU in 1 ms time slices. A task waiting for an interrupt waits
   one priority up, so the interrupt switches to it at once, and comes
   back down without giving up the CPU (mg_h7.c, unboost). */
#pragma once
#include <stdint.h>
extern uint32_t SystemCoreClock;
void mg_rtos_assert(const char *file, int line);

#define configUSE_PREEMPTION                    1
#define configUSE_TIME_SLICING                  1
#define configUSE_PORT_OPTIMISED_TASK_SELECTION 1
#define configUSE_IDLE_HOOK                     1   /* sleeps in WFI */
#define configUSE_TICK_HOOK                     0
#define configCPU_CLOCK_HZ                      (SystemCoreClock)
#define configTICK_RATE_HZ                      1000
#define configMAX_PRIORITIES                    4
#define configMINIMAL_STACK_SIZE                256  /* words: the idle task */
#define configMAX_TASK_NAME_LEN                 12
#define configUSE_16_BIT_TICKS                  0
#define configIDLE_SHOULD_YIELD                 1
#define configUSE_TASK_NOTIFICATIONS            1
#define configUSE_MUTEXES                       1
#define configUSE_RECURSIVE_MUTEXES             1
#define configUSE_COUNTING_SEMAPHORES           0
#define configQUEUE_REGISTRY_SIZE               0
#define configUSE_QUEUE_SETS                    0
#define configUSE_NEWLIB_REENTRANT              0   /* one newlib state, locked in mg_h7.c */
#define configNUM_THREAD_LOCAL_STORAGE_POINTERS 1   /* Goose's thread-locals (emutls) */
#define configSUPPORT_STATIC_ALLOCATION         1   /* the main task's stack is in DTCM */
#define configSUPPORT_DYNAMIC_ALLOCATION        1
#define configUSE_MALLOC_FAILED_HOOK            0
/* Method 1 compares the saved stack pointer with the stack's end at each
   switch; it reads no stack memory, so it can't trip over an MPU guard. */
#define configCHECK_FOR_STACK_OVERFLOW          1
#define configUSE_TRACE_FACILITY                1   /* vTaskGetInfo: a stack's base */
#define configUSE_STATS_FORMATTING_FUNCTIONS    0
#define configGENERATE_RUN_TIME_STATS           0
#define configUSE_CO_ROUTINES                   0
#define configUSE_TIMERS                        0

#define INCLUDE_vTaskDelete                     1
#define INCLUDE_vTaskDelay                      1
#define INCLUDE_vTaskSuspend                    1
#define INCLUDE_xTaskGetSchedulerState          1
#define INCLUDE_xTaskGetCurrentTaskHandle       1
#define INCLUDE_uxTaskGetStackHighWaterMark     0
#define INCLUDE_vTaskPrioritySet                1
#define INCLUDE_uxTaskPriorityGet               1
#define INCLUDE_eTaskGetState                   1

/* The H7 has 4 priority bits. The kernel runs at the lowest priority;
   interrupts at priority 3 to 15 may call the ...FromISR functions, and
   only 0 to 2 stay unmasked in a critical section (none are used). */
#define configPRIO_BITS                         4
#define configKERNEL_INTERRUPT_PRIORITY         (15 << (8 - configPRIO_BITS))
#define configMAX_SYSCALL_INTERRUPT_PRIORITY    (3 << (8 - configPRIO_BITS))

#define configASSERT(x) do { if (!(x)) mg_rtos_assert(__FILE__, __LINE__); } while (0)

/* The port's handlers under CMSIS's names. SysTick stays mg_h7.c's own, which
   calls xPortSysTickHandler once the scheduler runs. */
#define vPortSVCHandler    SVC_Handler
#define xPortPendSVHandler PendSV_Handler
