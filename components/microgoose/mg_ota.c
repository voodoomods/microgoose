// SPDX-License-Identifier: Apache-2.0
// Copyright 2026 VoodooMods
/* MicroGoose: what a networked program's board runs beside the program.

   mg_ota_boot() (called from mg_config.c before main) joins WiFi, starts the
   network console (mg_console.c), SSH (mg_ssh_esp.c) and an update listener
   on MG_OTA_PORT:

     GET  /info     what the board runs (no secrets)
     GET  /nonce    a one-time challenge, good for 60 s
     POST /update   a new app image, written to the slot not running
     POST /restart

   A POST carries X-MG-Nonce and X-MG-Auth, an HMAC-SHA256 under the key
   `microgoose wifi` made:
     update:  HMAC(key, "update <nonce> <length> <sha256 of the image, hex>")
     restart: HMAC(key, "restart <nonce>")
   The header is checked before a byte is written; the image's SHA-256 is
   checked once it has all arrived, and only then does the board switch to
   it. With rollback on, a new app that fails before it reaches the network
   boots the previous one again.

   The WiFi password and the key live in NVS: a USB flash brings them (in
   mg_config.c), an update over WiFi carries none and the board keeps its own. */
#include <stdio.h>
#include <string.h>

#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "esp_http_server.h"
#include "esp_ota_ops.h"
#include "esp_random.h"
#include "esp_system.h"
#include "esp_timer.h"
#include "esp_log.h"
#include "nvs.h"
#include "psa/crypto.h"
#include "sdkconfig.h"

#include "mg_net.h"

static const char *TAG = "microgoose";

/* Written by microgoose (mg_config.c). Empty in an image sent over WiFi. */
extern const char mg_cfg_wifi_ssid[], mg_cfg_wifi_password[], mg_cfg_hostname[],
    mg_cfg_program[];
extern const unsigned char mg_cfg_ota_key[];
extern const unsigned mg_cfg_ota_key_len;

static char s_ssid[33], s_pass[65];
static uint8_t s_key[32];
static size_t s_key_len;

const char *mg_net_saved_ssid(void) { return s_ssid; }
const char *mg_net_saved_password(void) { return s_pass; }
const char *mg_net_hostname(void) { return mg_cfg_hostname; }

/* ---- secrets: from the image into NVS, or back out of NVS ---- */
static void load_secrets(void) {
    nvs_handle_t h;
    if (!mg_net_nvs_init() || nvs_open("microgoose", NVS_READWRITE, &h) != ESP_OK) {
        ESP_LOGE(TAG, "no NVS: cannot keep the WiFi settings");
        return;
    }
    if (mg_cfg_wifi_ssid[0]) {                        /* flashed over USB: remember them */
        snprintf(s_ssid, sizeof s_ssid, "%s", mg_cfg_wifi_ssid);
        snprintf(s_pass, sizeof s_pass, "%s", mg_cfg_wifi_password);
        s_key_len = mg_cfg_ota_key_len < sizeof s_key ? mg_cfg_ota_key_len : sizeof s_key;
        memcpy(s_key, mg_cfg_ota_key, s_key_len);
        char old[65];
        size_t n = sizeof old;
        uint8_t ok[32];
        size_t kn = sizeof ok;
        int same = nvs_get_str(h, "ssid", old, &n) == ESP_OK && !strcmp(old, s_ssid) &&
                   (n = sizeof old, nvs_get_str(h, "pass", old, &n) == ESP_OK) &&
                   !strcmp(old, s_pass) && nvs_get_blob(h, "key", ok, &kn) == ESP_OK &&
                   kn == s_key_len && !memcmp(ok, s_key, kn);
        if (!same) {
            nvs_set_str(h, "ssid", s_ssid);
            nvs_set_str(h, "pass", s_pass);
            nvs_set_blob(h, "key", s_key, s_key_len);
            nvs_commit(h);
        }
    } else {                                          /* updated over WiFi: use the saved ones */
        size_t n = sizeof s_ssid;
        if (nvs_get_str(h, "ssid", s_ssid, &n) != ESP_OK) s_ssid[0] = 0;
        n = sizeof s_pass;
        if (nvs_get_str(h, "pass", s_pass, &n) != ESP_OK) s_pass[0] = 0;
        s_key_len = sizeof s_key;
        if (nvs_get_blob(h, "key", s_key, &s_key_len) != ESP_OK) s_key_len = 0;
    }
    nvs_close(h);
}

/* ---- authentication ---- */
static char s_nonce[33];
static int64_t s_nonce_at;
static volatile int s_updating;      /* an image is arriving */

static void hex(const uint8_t *b, size_t n, char *out) {
    static const char d[] = "0123456789abcdef";
    for (size_t i = 0; i < n; i++) {
        out[2 * i] = d[b[i] >> 4];
        out[2 * i + 1] = d[b[i] & 15];
    }
    out[2 * n] = 0;
}

/* 64 hex digits to 32 bytes; 0 if they aren't. */
static int unhex32(const char *s, uint8_t out[32]) {
    if (strlen(s) != 64) return 0;
    for (int i = 0; i < 64; i++) {
        char c = s[i];
        int v = c >= '0' && c <= '9' ? c - '0' : c >= 'a' && c <= 'f' ? c - 'a' + 10
              : c >= 'A' && c <= 'F' ? c - 'A' + 10 : -1;
        if (v < 0) return 0;
        out[i / 2] = (uint8_t)(i % 2 ? out[i / 2] | v : v << 4);
    }
    return 1;
}

static psa_key_id_t s_kid;                            /* the update key, in PSA */

static int import_key(void) {
    if (!s_key_len || psa_crypto_init() != PSA_SUCCESS) return 0;
    psa_key_attributes_t a = PSA_KEY_ATTRIBUTES_INIT;
    psa_set_key_usage_flags(&a, PSA_KEY_USAGE_VERIFY_MESSAGE);
    psa_set_key_algorithm(&a, PSA_ALG_HMAC(PSA_ALG_SHA_256));
    psa_set_key_type(&a, PSA_KEY_TYPE_HMAC);
    return psa_import_key(&a, s_key, s_key_len, &s_kid) == PSA_SUCCESS;
}

static int same_text(const char *a, const char *b) {      /* constant time for equal lengths */
    size_t n = strlen(a);
    if (n != strlen(b)) return 0;
    unsigned char d = 0;
    for (size_t i = 0; i < n; i++) d |= (unsigned char)(a[i] ^ b[i]);
    return d == 0;
}

/* The request's nonce, if it is the live one; it is used up either way. */
static int take_nonce(httpd_req_t *r) {
    char got[40];
    if (httpd_req_get_hdr_value_str(r, "X-MG-Nonce", got, sizeof got) != ESP_OK) return 0;
    int ok = s_nonce[0] && esp_timer_get_time() - s_nonce_at < 60 * 1000000LL &&
             same_text(got, s_nonce);
    s_nonce[0] = 0;
    return ok;
}

/* X-MG-Auth must be HMAC-SHA256(key, msg); PSA compares in constant time. */
static int check_auth(httpd_req_t *r, const char *msg) {
    char got[72];
    uint8_t mac[32];
    return s_kid && httpd_req_get_hdr_value_str(r, "X-MG-Auth", got, sizeof got) == ESP_OK &&
           unhex32(got, mac) &&
           psa_mac_verify(s_kid, PSA_ALG_HMAC(PSA_ALG_SHA_256), (const uint8_t *)msg,
                          strlen(msg), mac, sizeof mac) == PSA_SUCCESS;
}

static esp_err_t deny(httpd_req_t *r, const char *why) {
    ESP_LOGW(TAG, "update refused: %s", why);
    httpd_resp_set_status(r, "403 Forbidden");
    return httpd_resp_sendstr(r, why);
}

/* ---- handlers ---- */
static esp_err_t on_info(httpd_req_t *r) {
    char body[256];
    const esp_partition_t *run = esp_ota_get_running_partition();
    snprintf(body, sizeof body,
             "{\"microgoose\": 1, \"program\": \"%s\", \"chip\": \"%s\", \"slot\": \"%s\", "
             "\"uptime_ms\": %lld, \"console_port\": %d}\n",
             mg_cfg_program, CONFIG_IDF_TARGET, run ? run->label : "?",
             (long long)(esp_timer_get_time() / 1000), MG_CONSOLE_PORT);
    httpd_resp_set_type(r, "application/json");
    return httpd_resp_sendstr(r, body);
}

static esp_err_t on_nonce(httpd_req_t *r) {
    uint8_t b[16];
    esp_fill_random(b, sizeof b);
    hex(b, sizeof b, s_nonce);
    s_nonce_at = esp_timer_get_time();
    httpd_resp_set_type(r, "text/plain");
    return httpd_resp_sendstr(r, s_nonce);
}

static void restart_soon(void *arg) {
    (void)arg;
    vTaskDelay(pdMS_TO_TICKS(1000));                  /* let the reply cross the WiFi */
    esp_restart();
}

static esp_err_t on_restart(httpd_req_t *r) {
    char nonce[33], msg[48];
    snprintf(nonce, sizeof nonce, "%s", s_nonce);
    if (!take_nonce(r)) return deny(r, "stale or missing nonce\n");
    snprintf(msg, sizeof msg, "restart %s", nonce);
    if (!check_auth(r, msg)) return deny(r, "bad signature\n");
    ESP_LOGI(TAG, "restarting, as asked over the network");
    httpd_resp_sendstr(r, "restarting\n");
    xTaskCreate(restart_soon, "mg_restart", 2048, NULL, 5, NULL);
    return ESP_OK;
}

static esp_err_t do_update(httpd_req_t *r) {
    char nonce[33], sha_hex[72], msg[160];
    snprintf(nonce, sizeof nonce, "%s", s_nonce);
    if (!take_nonce(r)) return deny(r, "stale or missing nonce\n");
    if (httpd_req_get_hdr_value_str(r, "X-MG-SHA256", sha_hex, sizeof sha_hex) != ESP_OK ||
        strlen(sha_hex) != 64)
        return deny(r, "missing X-MG-SHA256\n");
    snprintf(msg, sizeof msg, "update %s %u %s", nonce, (unsigned)r->content_len, sha_hex);
    if (!check_auth(r, msg)) return deny(r, "bad signature\n");

    const esp_partition_t *next = esp_ota_get_next_update_partition(NULL);
    if (!next || r->content_len > next->size) {
        httpd_resp_set_status(r, "413 Payload Too Large");
        return httpd_resp_sendstr(r, "the image does not fit the update slot\n");
    }
    ESP_LOGI(TAG, "update: receiving %u bytes into %s", (unsigned)r->content_len, next->label);
    s_updating = 1;
    esp_ota_handle_t ota;
    if (esp_ota_begin(next, OTA_WITH_SEQUENTIAL_WRITES, &ota) != ESP_OK) {
        httpd_resp_send_500(r);
        return ESP_FAIL;
    }
    psa_hash_operation_t sha = PSA_HASH_OPERATION_INIT;
    psa_hash_setup(&sha, PSA_ALG_SHA_256);
    static char buf[4096];
    size_t got = 0;
    const char *err = NULL;
    while (got < r->content_len && !err) {
        int n = httpd_req_recv(r, buf, sizeof buf);
        if (n == HTTPD_SOCK_ERR_TIMEOUT) continue;
        if (n <= 0) { err = "the upload stopped\n"; break; }
        psa_hash_update(&sha, (const uint8_t *)buf, (size_t)n);
        if (esp_ota_write(ota, buf, (size_t)n) != ESP_OK) err = "flash write failed\n";
        got += (size_t)n;
    }
    uint8_t digest[32];
    char digest_hex[65];
    size_t dlen = 0;
    if (psa_hash_finish(&sha, digest, sizeof digest, &dlen) != PSA_SUCCESS || dlen != 32) {
        psa_hash_abort(&sha);
        if (!err) err = "could not hash the image\n";
    }
    hex(digest, sizeof digest, digest_hex);
    if (!err && !same_text(digest_hex, sha_hex)) err = "the image does not match its SHA-256\n";
    if (err) {
        esp_ota_abort(ota);
        ESP_LOGW(TAG, "update failed: %s", err);
        httpd_resp_set_status(r, "400 Bad Request");
        return httpd_resp_sendstr(r, err);
    }
    if (esp_ota_end(ota) != ESP_OK) {                 /* checks the image itself */
        httpd_resp_set_status(r, "400 Bad Request");
        return httpd_resp_sendstr(r, "not a valid app image for this chip\n");
    }
    if (esp_ota_set_boot_partition(next) != ESP_OK) {
        httpd_resp_send_500(r);
        return ESP_FAIL;
    }
    ESP_LOGI(TAG, "update: %u bytes in %s; restarting into it", (unsigned)got, next->label);
    httpd_resp_sendstr(r, "updated; restarting\n");
    xTaskCreate(restart_soon, "mg_restart", 2048, NULL, 5, NULL);
    return ESP_OK;
}

static esp_err_t on_update(httpd_req_t *r) {
    esp_err_t e = do_update(r);
    s_updating = 0;
    return e;
}

static int serve_updates(void) {
    httpd_handle_t srv;
    httpd_config_t c = HTTPD_DEFAULT_CONFIG();
    c.server_port = MG_OTA_PORT;
    c.ctrl_port = 32770;                              /* apart from a program's own server */
    c.stack_size = 6144;
    c.core_id = 0;
    c.max_open_sockets = 3;
    c.lru_purge_enable = true;
    if (httpd_start(&srv, &c) != ESP_OK) return 0;
    httpd_uri_t uris[] = {
        { .uri = "/info", .method = HTTP_GET, .handler = on_info },
        { .uri = "/nonce", .method = HTTP_GET, .handler = on_nonce },
        { .uri = "/update", .method = HTTP_POST, .handler = on_update },
        { .uri = "/restart", .method = HTTP_POST, .handler = on_restart },
    };
    for (size_t i = 0; i < sizeof uris / sizeof *uris; i++) httpd_register_uri_handler(srv, &uris[i]);
    return 1;
}

/* Once the board is online: its .local name (if it joined late), and a new
   app proves itself by getting this far, so it stays. */
static void when_online(void *arg) {
    (void)arg;
    mg_net_wifi_wait(-1);
    mg_net_wifi_start(s_ssid, s_pass, mg_cfg_hostname, 0);   /* already on: names it */
    esp_ota_img_states_t st;
    const esp_partition_t *run = esp_ota_get_running_partition();
    if (esp_ota_get_state_partition(run, &st) == ESP_OK && st == ESP_OTA_IMG_PENDING_VERIFY) {
        esp_ota_mark_app_valid_cancel_rollback();
        ESP_LOGI(TAG, "update: the new app is online; keeping it");
    }
    vTaskDelete(NULL);
}

void mg_ota_boot(void) {
    mg_console_start();                               /* capture from here on */
    load_secrets();
    if (!s_ssid[0]) {
        ESP_LOGE(TAG, "no WiFi network on this board: flash it over USB once "
                      "(microgoose run FILE) after `microgoose wifi SSID`");
        return;
    }
    mg_net_wifi_start(s_ssid, s_pass, mg_cfg_hostname, 20000);   /* keeps trying if not yet */
    int ota = import_key() && serve_updates();
    int con = mg_console_serve(MG_CONSOLE_PORT);
    int ssh = mg_ssh_start();
    if (!ota || !con || !ssh)
        ESP_LOGW(TAG, "update listener %s, network console %s, ssh %s", ota ? "up" : "DOWN",
                 con ? "up" : "DOWN", ssh ? "up" : "DOWN");
    xTaskCreatePinnedToCore(when_online, "mg_online", 4096, NULL, 3, NULL, 0);
    esp_reset_reason_t why = esp_reset_reason();
    if (ota && (why == ESP_RST_PANIC || why == ESP_RST_INT_WDT || why == ESP_RST_TASK_WDT ||
                why == ESP_RST_WDT)) {
        /* A program that crashes at once would otherwise leave no time to replace it. */
        printf("[microgoose] the last run crashed: waiting 15 s for an update before "
               "starting the program\n");
        vTaskDelay(pdMS_TO_TICKS(15000));
        while (s_updating) vTaskDelay(pdMS_TO_TICKS(100));   /* let one that started finish */
    }
}
