/* EXPERIMENT ONLY. The C side of phase_sweep.goose: a wait that ends at a
   scheduler tick. */
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

static void ps_tick(void) { vTaskDelay(2); }
