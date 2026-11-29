// SPDX-License-Identifier: Apache-2.0
// Copyright 2026 VoodooMods
/* MicroGoose: the SSH server (mg_ssh.c) on the board. A task listens on
   MG_SSH_PORT and gives each connection a task of its own, at most
   two at once (one on a board without PSRAM).

   The host key is made on the board the first time and kept in NVS, so it
   stays the same across updates; the board prints its fingerprint at boot.
   The keys that may log in come with the image (mg_config.c, from the PC's
   ~/.microgoose); an image without any keeps the ones the board has.

   A board with PSRAM serves two connections with the core's full sizes
   (a 16 KB window: about 60 KB each, in PSRAM but the task's stack). One
   without, such as a WROOM-32, serves one with a 4 KB window (about 20 KB,
   plus the task's stack): SFTP moves 2 KB per request there. */
#include <errno.h>
#include <stdio.h>
#include <string.h>
#include <sys/socket.h>
#include <netinet/in.h>
#include <netinet/tcp.h>
#include <unistd.h>

#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "esp_ota_ops.h"
#include "esp_random.h"
#include "esp_system.h"
#include "esp_timer.h"
#include "nvs.h"
#include "sdkconfig.h"

#include "mg_net.h"
#include "mg_ssh.h"

static const char *TAG = "microgoose";

/* Written by microgoose (mg_config.c). */
extern const unsigned char mg_cfg_ssh_keys[][32];
extern const unsigned mg_cfg_ssh_key_count;
extern const char mg_cfg_program[];

#define MAX_KEYS 8
#define CONN_STACK 6144              /* a login peaks near 3 KB (measured on both chips) */
#define SMALL_WINDOW 4096
#define SMALL_PACKET 2048
/* A connection that would leave less than this free for the program is refused. */
#define HEAP_SPARE (8 * 1024)

static mg_ssh_config s_cfg;
static uint8_t s_keys[MAX_KEYS][32];
static int s_conns, s_max_conns;
static size_t s_need;                 /* internal RAM a connection takes, about */
static portMUX_TYPE s_mux = portMUX_INITIALIZER_UNLOCKED;

/* ---- what the server needs from the board ---- */
#define PSRAM_FIRST (MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT), (MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT)
void *mg_ssh_malloc(size_t n) { return heap_caps_malloc_prefer(n, 2, PSRAM_FIRST); }
void *mg_ssh_calloc(size_t k, size_t n) { return heap_caps_calloc_prefer(k, n, 2, PSRAM_FIRST); }
void *mg_ssh_realloc(void *p, size_t n) { return heap_caps_realloc_prefer(p, n, 2, PSRAM_FIRST); }

static void randomness(void *buf, size_t n) { esp_fill_random(buf, n); }
static uint32_t millis(void) { return (uint32_t)(esp_timer_get_time() / 1000); }
static void say(const char *msg) { ESP_LOGI(TAG, "%s", msg); }

static void info(void (*line)(void *, const char *), void *ctx) {
    char b[96], ip[20];
    const esp_partition_t *run = esp_ota_get_running_partition();
    snprintf(b, sizeof b, "program:  %s", mg_cfg_program[0] ? mg_cfg_program : "?");
    line(ctx, b);
    snprintf(b, sizeof b, "chip:     %s", CONFIG_IDF_TARGET);
    line(ctx, b);
    snprintf(b, sizeof b, "slot:     %s", run ? run->label : "?");
    line(ctx, b);
    long long s = esp_timer_get_time() / 1000000;
    snprintf(b, sizeof b, "uptime:   %lldh %02lldm %02llds", s / 3600, s / 60 % 60, s % 60);
    line(ctx, b);
    snprintf(b, sizeof b, "heap:     %u bytes free (%u at the least)",
             (unsigned)heap_caps_get_free_size(MALLOC_CAP_8BIT),
             (unsigned)heap_caps_get_minimum_free_size(MALLOC_CAP_8BIT));
    line(ctx, b);
    if (heap_caps_get_total_size(MALLOC_CAP_SPIRAM)) {
        snprintf(b, sizeof b, "internal: %u bytes free (%u at the least)",
                 (unsigned)heap_caps_get_free_size(MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT),
                 (unsigned)heap_caps_get_minimum_free_size(MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT));
        line(ctx, b);
    }
    size_t used, total;
    if (mgfs_flash_usage(&used, &total)) {
        snprintf(b, sizeof b, "flash/:   %u KB used of %u KB", (unsigned)(used / 1024),
                 (unsigned)(total / 1024));
        line(ctx, b);
    }
    if (mg_net_wifi_ip(ip, sizeof ip) > 0) {
        snprintf(b, sizeof b, "address:  %s (%s.local), %d dBm", ip, mg_net_hostname(),
                 mg_net_wifi_rssi());
        line(ctx, b);
    }
}

static void restart_soon(void *arg) {
    (void)arg;
    vTaskDelay(pdMS_TO_TICKS(1000));                  /* let "restarting" cross the WiFi */
    esp_restart();
}
static void restart(void) {
    ESP_LOGI(TAG, "restarting, as asked over SSH");
    xTaskCreate(restart_soon, "mg_restart", 2048, NULL, 5, NULL);
}

/* ---- the connection's socket ---- */
static int io_read(void *ctx, void *buf, size_t n, int timeout_ms) {
    int s = (int)(intptr_t)ctx;
    fd_set r;
    FD_ZERO(&r);
    FD_SET(s, &r);
    struct timeval tv = { timeout_ms / 1000, (timeout_ms % 1000) * 1000 };
    int k = select(s + 1, &r, NULL, NULL, &tv);
    if (k == 0) return -2;
    if (k < 0) return -1;
    int got = recv(s, buf, n, 0);
    return got < 0 ? -1 : got;
}
/* lwIP fails a send with ENOMEM when WiFi has no RAM left for the packet,
   which on a board without PSRAM happens while the program uses most of
   it. That passes as the client acknowledges what was sent: wait for it. */
#define SEND_PATIENCE_US (10 * 1000000LL)
static int io_write(void *ctx, const void *buf, size_t n) {
    int s = (int)(intptr_t)ctx;
    size_t at = 0;
    int64_t give_up = 0;
    while (at < n) {                                  /* SO_SNDTIMEO ends a stuck one */
        int k = send(s, (const char *)buf + at, n - at, 0);
        if (k > 0) {
            at += (size_t)k;
            give_up = 0;
            continue;
        }
        if (k < 0 && (errno == ENOMEM || errno == EAGAIN || errno == EWOULDBLOCK)) {
            int64_t now = esp_timer_get_time();
            if (!give_up) give_up = now + SEND_PATIENCE_US;
            if (now < give_up) {
                vTaskDelay(pdMS_TO_TICKS(10));
                continue;
            }
            ESP_LOGW(TAG, "ssh: dropped a connection: no RAM to send in for 10 s");
        }
        return -1;
    }
    return (int)n;
}

static void conn_task(void *arg) {
    int s = (int)(intptr_t)arg;
    mg_ssh_io io = { (void *)(intptr_t)s, io_read, io_write };
    mg_ssh_serve(&s_cfg, &io);
    close(s);
    taskENTER_CRITICAL(&s_mux);
    s_conns--;
    taskEXIT_CRITICAL(&s_mux);
    vTaskDelete(NULL);
}

static void listen_task(void *arg) {
    int lst = (int)(intptr_t)arg;
    for (;;) {
        int c = accept(lst, NULL, NULL);
        if (c < 0) {
            vTaskDelay(pdMS_TO_TICKS(100));
            continue;
        }
        taskENTER_CRITICAL(&s_mux);
        int busy = s_conns >= s_max_conns;
        if (!busy) s_conns++;
        taskEXIT_CRITICAL(&s_mux);
        size_t free8 = heap_caps_get_free_size(MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT);
        size_t block = heap_caps_get_largest_free_block(MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT);
        if (busy || free8 < s_need + HEAP_SPARE || block < CONN_STACK) {
            if (busy)
                ESP_LOGW(TAG, "ssh: refused a connection: the board serves no more at once");
            else
                ESP_LOGW(TAG, "ssh: refused a connection: %u bytes of RAM free (largest piece %u); "
                              "it needs about %u", (unsigned)free8, (unsigned)block,
                         (unsigned)(s_need + HEAP_SPARE));
            close(c);
            if (!busy) {
                taskENTER_CRITICAL(&s_mux);
                s_conns--;
                taskEXIT_CRITICAL(&s_mux);
            }
            continue;
        }
        struct timeval st = { 10, 0 };
        int one = 1;
        setsockopt(c, SOL_SOCKET, SO_SNDTIMEO, &st, sizeof st);
        setsockopt(c, IPPROTO_TCP, TCP_NODELAY, &one, sizeof one);
        setsockopt(c, SOL_SOCKET, SO_KEEPALIVE, &one, sizeof one);
        /* Core 0, beside WiFi and lwIP; the program runs on core 1. */
        if (xTaskCreatePinnedToCore(conn_task, "mg_ssh", CONN_STACK, (void *)(intptr_t)c, 3,
                                    NULL, 0) != pdPASS) {
            close(c);
            taskENTER_CRITICAL(&s_mux);
            s_conns--;
            taskEXIT_CRITICAL(&s_mux);
        }
    }
}

/* ---- keys ---- */
static int load_keys(void) {
    nvs_handle_t h;
    if (!mg_net_nvs_init() || nvs_open("microgoose", NVS_READWRITE, &h) != ESP_OK) return 0;
    uint8_t seed[32];
    size_t n = sizeof seed;
    if (nvs_get_blob(h, "ssh_host", seed, &n) != ESP_OK || n != sizeof seed) {
        esp_fill_random(seed, sizeof seed);           /* WiFi is on: true randomness */
        if (nvs_set_blob(h, "ssh_host", seed, sizeof seed) != ESP_OK || nvs_commit(h) != ESP_OK) {
            nvs_close(h);
            return 0;
        }
    }
    mg_ssh_host_key(seed, s_cfg.host_secret, s_cfg.host_public);   /* wipes the seed */

    unsigned k = mg_cfg_ssh_key_count < MAX_KEYS ? mg_cfg_ssh_key_count : MAX_KEYS;
    if (k) {                                          /* the image brings them: remember them */
        uint8_t old[MAX_KEYS * 32];
        n = sizeof old;
        memcpy(s_keys, mg_cfg_ssh_keys, k * 32);
        if (nvs_get_blob(h, "ssh_keys", old, &n) != ESP_OK || n != k * 32 ||
            memcmp(old, s_keys, n)) {
            nvs_set_blob(h, "ssh_keys", s_keys, k * 32);
            nvs_commit(h);
        }
    } else {
        n = sizeof s_keys;
        if (nvs_get_blob(h, "ssh_keys", s_keys, &n) == ESP_OK) k = (unsigned)(n / 32);
    }
    nvs_close(h);
    s_cfg.keys = (const uint8_t(*)[32])s_keys;
    s_cfg.nkeys = (int)k;
    return 1;
}

int mg_ssh_start(void) {
    static int started;
    if (started) return 1;
    if (!load_keys()) {
        ESP_LOGW(TAG, "ssh: no NVS for the host key; not serving SSH");
        return 0;
    }
    if (!s_cfg.nkeys) {
        ESP_LOGW(TAG, "ssh: no keys may log in; not serving SSH");
        return 0;
    }
    s_cfg.random = randomness;
    s_cfg.millis = millis;
    s_cfg.log = say;
    s_cfg.services.info = info;
    s_cfg.services.console = mg_console_take;
    s_cfg.services.console_start = mg_console_oldest;
    s_cfg.services.restart = restart;
    if (heap_caps_get_total_size(MALLOC_CAP_SPIRAM)) {
        s_max_conns = 2;
        s_need = 4 * 1024 + CONN_STACK;         /* the buffers go to PSRAM */
    } else {
        s_cfg.window = SMALL_WINDOW;
        s_cfg.max_packet = SMALL_PACKET;
        s_max_conns = 1;
        s_need = 4 * SMALL_WINDOW + CONN_STACK;    /* an SFTP session peaks near this */
    }

    int lst = socket(AF_INET, SOCK_STREAM, 0);
    if (lst < 0) return 0;
    int one = 1;
    setsockopt(lst, SOL_SOCKET, SO_REUSEADDR, &one, sizeof one);
    struct sockaddr_in a = { .sin_family = AF_INET, .sin_port = htons(MG_SSH_PORT) };
    if (bind(lst, (struct sockaddr *)&a, sizeof a) < 0 || listen(lst, 2) < 0) {
        close(lst);
        return 0;
    }
    if (xTaskCreatePinnedToCore(listen_task, "mg_sshd", 3072, (void *)(intptr_t)lst, 3, NULL,
                                0) != pdPASS) {
        close(lst);
        return 0;
    }
    char fp[52];
    mg_ssh_fingerprint(s_cfg.host_public, fp);
    ESP_LOGI(TAG, "ssh: port %d, host key %s, %d key%s may log in", MG_SSH_PORT, fp,
             s_cfg.nkeys, s_cfg.nkeys == 1 ? "" : "s");
    started = 1;
    return 1;
}
