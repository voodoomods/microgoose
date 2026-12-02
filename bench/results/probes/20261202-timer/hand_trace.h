/* EXPERIMENT ONLY. The C side of hand_trace.goose: reads the ring that
   vary_trace.py's build of the port fills, one record per late wake. */
#include <stdint.h>
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "esp_cpu.h"

typedef struct { int64_t now; int32_t age; int16_t what; int16_t spin; uint32_t again; } mg_hand_rec_t;
extern mg_hand_rec_t mg_hand_log[128];
extern volatile uint32_t mg_hand_n;

static volatile int8_t ht_core = -1;         /* the core the worker last ran on */
static void ht_mark(void) { ht_core = (int8_t)esp_cpu_get_core_id(); }
static void ht_gone(void) { ht_core = -1; }
static int32_t ht_wcore(void) { return ht_core; }
static int32_t ht_mcore(void) { return esp_cpu_get_core_id(); }
static int32_t ht_n(void) { return (int32_t)mg_hand_n; }
static int64_t ht_at(int32_t i, int32_t f) {
    const mg_hand_rec_t *r = &mg_hand_log[i & 127];
    return f == 0 ? r->now : f == 1 ? r->age : f == 2 ? r->what : f == 3 ? r->spin : (int64_t)r->again;
}
