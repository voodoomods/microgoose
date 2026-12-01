/* EXPERIMENT ONLY: mg_sync's counters (count3.py) for faults_costs.goose.
   Weak, so a build without the counters links and prints zeros. */
#include <stdint.h>
#include "esp_cpu.h"
__attribute__((weak)) volatile uint32_t mg_sync_dbg[8];
static int64_t tc_dbg(int64_t i) { return mg_sync_dbg[i]; }
static void tc_reset(void) { for (int i = 0; i < 8; i++) mg_sync_dbg[i] = 0; }
static int64_t tc_cyc(void) { return (int64_t)esp_cpu_get_cycle_count(); }
