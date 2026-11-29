// SPDX-License-Identifier: Apache-2.0
// Copyright 2026 VoodooMods
/* MicroGoose networking on ESP-IDF; see mg_net.h. Linked only into
   programs that use it (`import net;` or `microgoose ... --net`). */
#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <netdb.h>
#include <fcntl.h>
#include <unistd.h>

#include "freertos/FreeRTOS.h"
#include "freertos/event_groups.h"
#include "freertos/queue.h"
#include "freertos/semphr.h"
#include "esp_event.h"
#include "esp_log.h"
#include "esp_netif.h"
#include "esp_netif_sntp.h"
#include "esp_wifi.h"
#include "nvs_flash.h"
#include "esp_http_client.h"
#include "esp_http_server.h"
#include "esp_crt_bundle.h"
#include "mdns.h"

#include "mg_net.h"

/* mg_fs.h (through mg_prefix.h) points these at the file tree; sockets
   want the real ones. */
#undef open
#undef stat
#undef rename
#undef unlink
#undef mkdir
#undef rmdir
#undef opendir
#undef fchmod

#define GOT_IP BIT0

static EventGroupHandle_t s_wifi;
static esp_netif_t *s_sta;
static int s_wifi_up, s_mdns_up;
static char s_ip[16];

static void on_wifi(void *arg, esp_event_base_t base, int32_t id, void *data) {
    (void)arg;
    if (base == WIFI_EVENT && id == WIFI_EVENT_STA_START) {
        esp_wifi_connect();
    } else if (base == WIFI_EVENT && id == WIFI_EVENT_STA_DISCONNECTED) {
        xEventGroupClearBits(s_wifi, GOT_IP);
        s_ip[0] = 0;
        esp_wifi_connect();                        /* keep trying */
    } else if (base == IP_EVENT && id == IP_EVENT_STA_GOT_IP) {
        ip_event_got_ip_t *e = data;
        snprintf(s_ip, sizeof s_ip, IPSTR, IP2STR(&e->ip_info.ip));
        xEventGroupSetBits(s_wifi, GOT_IP);
    }
}

int mg_net_nvs_init(void) {
    static int done;
    if (done) return 1;
    esp_err_t e = nvs_flash_init();
    if (e == ESP_ERR_NVS_NO_FREE_PAGES || e == ESP_ERR_NVS_NEW_VERSION_FOUND) {
        nvs_flash_erase();                         /* a new flash layout: start it over */
        e = nvs_flash_init();
    }
    done = e == ESP_OK;
    return done;
}

static int wifi_init_once(void) {
    if (s_wifi_up) return 1;
    /* The driver announces every buffer it sets up; keep the console the program's. */
    static const char *chatty[] = { "wifi", "wifi_init", "phy_init", "net80211", "pp",
                                    "esp_netif_handlers", "esp-x509-crt-bundle", "mdns_mem" };
    for (size_t i = 0; i < sizeof chatty / sizeof *chatty; i++)
        esp_log_level_set(chatty[i], ESP_LOG_WARN);
    if (!mg_net_nvs_init()) return 0;              /* the WiFi driver keeps calibration there */
    if (esp_netif_init() != ESP_OK) return 0;
    esp_err_t e = esp_event_loop_create_default();
    if (e != ESP_OK && e != ESP_ERR_INVALID_STATE) return 0;
    s_wifi = xEventGroupCreate();
    s_sta = esp_netif_create_default_wifi_sta();
    wifi_init_config_t cfg = WIFI_INIT_CONFIG_DEFAULT();
    if (esp_wifi_init(&cfg) != ESP_OK) return 0;
    esp_event_handler_instance_register(WIFI_EVENT, ESP_EVENT_ANY_ID, on_wifi, NULL, NULL);
    esp_event_handler_instance_register(IP_EVENT, IP_EVENT_STA_GOT_IP, on_wifi, NULL, NULL);
    esp_wifi_set_storage(WIFI_STORAGE_RAM);
    esp_wifi_set_mode(WIFI_MODE_STA);
    s_wifi_up = 1;
    return 1;
}

static void mdns_name(const char *hostname) {
    if (!hostname || !hostname[0]) return;
    if (!s_mdns_up && mdns_init() == ESP_OK) s_mdns_up = 1;
    if (!s_mdns_up) return;
    mdns_hostname_set(hostname);
    mdns_instance_name_set("MicroGoose board");
}

int mg_net_wifi_start(const char *ssid, const char *password, const char *hostname,
                      int timeout_ms) {
    static char joined[33];
    if (!ssid || !ssid[0] || !wifi_init_once()) return 0;
    if (mg_net_wifi_connected() && !strncmp(joined, ssid, sizeof joined - 1)) {
        mdns_name(hostname);                       /* on it already (joined at boot) */
        return 1;
    }
    snprintf(joined, sizeof joined, "%s", ssid);
    if (hostname && hostname[0]) esp_netif_set_hostname(s_sta, hostname);
    wifi_config_t wc = { 0 };
    /* A 32-byte SSID or 64-character key fills its field with no NUL. */
    memcpy(wc.sta.ssid, ssid, strnlen(ssid, sizeof wc.sta.ssid));
    if (password) memcpy(wc.sta.password, password, strnlen(password, sizeof wc.sta.password));
    wc.sta.threshold.authmode = password && password[0] ? WIFI_AUTH_WPA2_PSK : WIFI_AUTH_OPEN;
    wc.sta.pmf_cfg.capable = true;
    static int started;
    if (started) {
        esp_wifi_disconnect();
        xEventGroupClearBits(s_wifi, GOT_IP);
    }
    if (esp_wifi_set_config(WIFI_IF_STA, &wc) != ESP_OK) return 0;
    if (!started) {
        if (esp_wifi_start() != ESP_OK) return 0;
        esp_wifi_set_ps(WIFI_PS_NONE);             /* answer quickly; it is a dev board */
        started = 1;
    } else {
        esp_wifi_connect();
    }
    int ok = mg_net_wifi_wait(timeout_ms);
    if (ok) {
        mdns_name(hostname);
        if (s_mdns_up && hostname && hostname[0])
            ESP_LOGI("microgoose", "wifi: joined %s as %s (%s.local)", ssid, s_ip, hostname);
        else
            ESP_LOGI("microgoose", "wifi: joined %s as %s", ssid, s_ip);
    } else {
        ESP_LOGW("microgoose", "wifi: could not join %s", ssid);
    }
    return ok;
}

int mg_net_wifi_connected(void) {
    return s_wifi && (xEventGroupGetBits(s_wifi) & GOT_IP) != 0;
}

int mg_net_wifi_wait(int timeout_ms) {
    if (!s_wifi) return 0;
    TickType_t t = timeout_ms < 0 ? portMAX_DELAY : pdMS_TO_TICKS(timeout_ms);
    return (xEventGroupWaitBits(s_wifi, GOT_IP, pdFALSE, pdTRUE, t) & GOT_IP) != 0;
}

int mg_net_wifi_ip(char *buf, size_t size) {
    if (!size) return 0;
    snprintf(buf, size, "%s", mg_net_wifi_connected() ? s_ip : "");
    return (int)strlen(buf);
}

int mg_net_wifi_rssi(void) {
    wifi_ap_record_t ap;
    return mg_net_wifi_connected() && esp_wifi_sta_get_ap_info(&ap) == ESP_OK ? ap.rssi : 0;
}

void mg_net_wifi_stop(void) {
    if (s_wifi_up) esp_wifi_disconnect();
}

/* ---- time ---- */
int mg_net_ntp_sync(int timeout_ms) {
    static int inited;
    if (!mg_net_wifi_connected()) return 0;
    if (!inited) {
        esp_sntp_config_t c = ESP_NETIF_SNTP_DEFAULT_CONFIG("pool.ntp.org");
        if (esp_netif_sntp_init(&c) != ESP_OK) return 0;
        inited = 1;
    }
    return esp_netif_sntp_sync_wait(pdMS_TO_TICKS(timeout_ms)) == ESP_OK;
}

/* ---- HTTP client ---- */
typedef struct { mg_sink_fn sink; void *ctx; } sink_t;

static esp_err_t on_http(esp_http_client_event_t *e) {
    sink_t *s = e->user_data;
    if (e->event_id == HTTP_EVENT_ON_DATA && s->sink && e->data_len > 0)
        s->sink(s->ctx, e->data, (size_t)e->data_len);
    return ESP_OK;
}

static esp_http_client_method_t method_of(const char *m) {
    if (!strcmp(m, "POST")) return HTTP_METHOD_POST;
    if (!strcmp(m, "PUT")) return HTTP_METHOD_PUT;
    if (!strcmp(m, "PATCH")) return HTTP_METHOD_PATCH;
    if (!strcmp(m, "DELETE")) return HTTP_METHOD_DELETE;
    if (!strcmp(m, "HEAD")) return HTTP_METHOD_HEAD;
    return HTTP_METHOD_GET;
}

int mg_net_http(const char *method, const char *url, const char *content_type,
                const void *body, size_t body_len, mg_sink_fn sink, void *ctx, int timeout_ms) {
    sink_t s = { sink, ctx };
    esp_http_client_config_t c = {
        .url = url, .event_handler = on_http, .user_data = &s, .timeout_ms = timeout_ms,
        .crt_bundle_attach = esp_crt_bundle_attach, .method = method_of(method),
    };
    esp_http_client_handle_t h = esp_http_client_init(&c);
    if (!h) return -1;
    if (body) {
        if (content_type && content_type[0])
            esp_http_client_set_header(h, "Content-Type", content_type);
        esp_http_client_set_post_field(h, body, (int)body_len);
    }
    esp_err_t e = esp_http_client_perform(h);
    int status = e == ESP_OK ? esp_http_client_get_status_code(h) : -1;
    esp_http_client_cleanup(h);
    return status;
}

/* ---- sockets ---- */
static int wait_fd(int fd, int for_write, int timeout_ms) {
    fd_set fs;
    FD_ZERO(&fs);
    FD_SET(fd, &fs);
    struct timeval tv = { timeout_ms / 1000, (timeout_ms % 1000) * 1000 };
    int r = select(fd + 1, for_write ? NULL : &fs, for_write ? &fs : NULL, NULL,
                   timeout_ms < 0 ? NULL : &tv);
    return r;                                       /* 1 ready, 0 timeout, -1 error */
}

static int resolve(const char *host, int port, int type, struct sockaddr_storage *out,
                   socklen_t *len) {
    char ps[8];
    snprintf(ps, sizeof ps, "%d", port);
    struct addrinfo hints = { .ai_family = AF_INET, .ai_socktype = type }, *res = NULL;
    if (getaddrinfo(host, ps, &hints, &res) != 0 || !res) return 0;
    memcpy(out, res->ai_addr, res->ai_addrlen);
    *len = res->ai_addrlen;
    freeaddrinfo(res);
    return 1;
}

int mg_net_tcp_connect(const char *host, int port, int timeout_ms) {
    struct sockaddr_storage sa;
    socklen_t len;
    if (!resolve(host, port, SOCK_STREAM, &sa, &len)) return -1;
    int fd = socket(AF_INET, SOCK_STREAM, 0);
    if (fd < 0) return -1;
    fcntl(fd, F_SETFL, fcntl(fd, F_GETFL, 0) | O_NONBLOCK);
    int r = connect(fd, (struct sockaddr *)&sa, len);
    if (r < 0 && errno == EINPROGRESS && wait_fd(fd, 1, timeout_ms) == 1) {
        int err = 0;
        socklen_t el = sizeof err;
        getsockopt(fd, SOL_SOCKET, SO_ERROR, &err, &el);
        r = err ? -1 : 0;
    }
    if (r < 0) { close(fd); return -1; }
    fcntl(fd, F_SETFL, fcntl(fd, F_GETFL, 0) & ~O_NONBLOCK);
    return fd;
}

int mg_net_tcp_listen(int port) {
    int fd = socket(AF_INET, SOCK_STREAM, 0);
    if (fd < 0) return -1;
    int one = 1;
    setsockopt(fd, SOL_SOCKET, SO_REUSEADDR, &one, sizeof one);
    struct sockaddr_in a = { .sin_family = AF_INET, .sin_port = htons(port) };
    if (bind(fd, (struct sockaddr *)&a, sizeof a) < 0 || listen(fd, 4) < 0) {
        close(fd);
        return -1;
    }
    return fd;
}

int mg_net_tcp_accept(int listener, int timeout_ms) {
    if (wait_fd(listener, 0, timeout_ms) != 1) return -1;
    return accept(listener, NULL, NULL);
}

int mg_net_udp_open(int port) {
    int fd = socket(AF_INET, SOCK_DGRAM, 0);
    if (fd < 0) return -1;
    struct sockaddr_in a = { .sin_family = AF_INET, .sin_port = htons(port) };
    if (bind(fd, (struct sockaddr *)&a, sizeof a) < 0) { close(fd); return -1; }
    return fd;
}

int mg_net_send(int sock, const void *data, size_t len) {
    size_t done = 0;
    while (done < len) {
        int w = send(sock, (const char *)data + done, len - done, 0);
        if (w < 0) return done ? (int)done : -1;
        done += (size_t)w;
    }
    return (int)done;
}

int mg_net_udp_send(int sock, const char *host, int port, const void *data, size_t len) {
    struct sockaddr_storage sa;
    socklen_t sl;
    if (!resolve(host, port, SOCK_DGRAM, &sa, &sl)) return -1;
    return sendto(sock, data, len, 0, (struct sockaddr *)&sa, sl);
}

int mg_net_recv(int sock, void *buf, size_t size, int timeout_ms) {
    int r = wait_fd(sock, 0, timeout_ms);
    if (r == 0) return -2;
    if (r < 0) return -1;
    return recv(sock, buf, size, 0);
}

void mg_net_close(int sock) {
    if (sock >= 0) close(sock);
}

/* ---- HTTP server ---- */
#define BODY_MAX (64 * 1024)
typedef struct {
    int id;
    char method[8];
    char *path;
    uint8_t *body;
    size_t len;
    int status;
    char ctype[64];
    void *reply;                       /* the program's answer, copied */
    size_t reply_len;
    SemaphoreHandle_t answered;
} req_t;

static QueueHandle_t s_reqs;           /* ids, from the server task to the program */
static SemaphoreHandle_t s_lock;       /* guards s_live and what it points at */
static req_t *s_live;                  /* the request the server task is holding open */
static int s_next_id;

/* Runs on the HTTP server's task, one request at a time. q lives on this
   task's stack, so the program only ever reaches it through s_live, under
   s_lock, after checking the id: a stale id from the queue finds nothing. */
static esp_err_t on_request(httpd_req_t *r) {
    req_t q = { 0 };
    q.id = ++s_next_id;
    snprintf(q.method, sizeof q.method, "%s", http_method_str(r->method));
    q.path = strdup(r->uri);
    size_t want = r->content_len < BODY_MAX ? r->content_len : BODY_MAX;
    q.body = want ? malloc(want) : NULL;
    while (q.body && q.len < want) {
        int n = httpd_req_recv(r, (char *)q.body + q.len, want - q.len);
        if (n <= 0) break;
        q.len += (size_t)n;
    }
    q.answered = xSemaphoreCreateBinary();
    int ok = 0;
    if (q.path && q.answered) {
        xSemaphoreTake(s_lock, portMAX_DELAY);
        s_live = &q;
        xSemaphoreGive(s_lock);
        ok = xQueueSend(s_reqs, &q.id, 0) == pdTRUE &&
             xSemaphoreTake(q.answered, pdMS_TO_TICKS(30000)) == pdTRUE;
        xSemaphoreTake(s_lock, portMAX_DELAY);
        s_live = NULL;                             /* the program can no longer reach q */
        if (!ok && xSemaphoreTake(q.answered, 0) == pdTRUE) ok = 1;   /* answered just now */
        xSemaphoreGive(s_lock);
    }
    if (!ok) {
        httpd_resp_set_status(r, "503 Service Unavailable");
        httpd_resp_sendstr(r, "the program did not answer\n");
    } else {
        char st[48];
        snprintf(st, sizeof st, "%d %s", q.status, q.status < 400 ? "OK" : "Error");
        httpd_resp_set_status(r, st);
        if (q.ctype[0]) httpd_resp_set_type(r, q.ctype);
        httpd_resp_send(r, q.reply, (ssize_t)q.reply_len);
    }
    free(q.reply);
    free(q.path);
    free(q.body);
    if (q.answered) vSemaphoreDelete(q.answered);
    return ESP_OK;
}

int mg_net_http_serve(int port) {
    static httpd_handle_t srv;
    if (srv) return 1;
    s_reqs = xQueueCreate(1, sizeof(int));
    s_lock = xSemaphoreCreateMutex();
    httpd_config_t c = HTTPD_DEFAULT_CONFIG();
    c.server_port = (uint16_t)port;
    c.ctrl_port = (uint16_t)(port + 1);
    c.uri_match_fn = httpd_uri_match_wildcard;
    c.stack_size = 6144;
    if (httpd_start(&srv, &c) != ESP_OK) return 0;
    httpd_uri_t any = { .uri = "/*", .method = HTTP_ANY, .handler = on_request };
    return httpd_register_uri_handler(srv, &any) == ESP_OK;
}

int mg_net_http_next(mg_sink_fn method, mg_sink_fn path, mg_sink_fn body, void *method_ctx,
                     void *path_ctx, void *body_ctx, int timeout_ms) {
    if (!s_reqs) return 0;
    TickType_t until = xTaskGetTickCount() + pdMS_TO_TICKS(timeout_ms < 0 ? 0 : timeout_ms);
    for (;;) {
        TickType_t now = xTaskGetTickCount();
        TickType_t t = timeout_ms < 0 ? portMAX_DELAY : (until > now ? until - now : 0);
        int id;
        if (xQueueReceive(s_reqs, &id, t) != pdTRUE) return 0;
        xSemaphoreTake(s_lock, portMAX_DELAY);
        req_t *q = s_live;
        if (q && q->id == id) {
            method(method_ctx, q->method, strlen(q->method));
            path(path_ctx, q->path, strlen(q->path));
            if (q->len) body(body_ctx, q->body, q->len);
            xSemaphoreGive(s_lock);
            return id;
        }
        xSemaphoreGive(s_lock);                    /* it timed out already; take the next */
    }
}

int mg_net_http_reply(int id, int status, const char *content_type, const void *body,
                      size_t len) {
    if (!s_lock) return 0;
    xSemaphoreTake(s_lock, portMAX_DELAY);
    req_t *q = s_live;
    int ok = q && q->id == id && !q->status;
    if (ok) {
        q->reply = len ? malloc(len) : NULL;
        if (q->reply) memcpy(q->reply, body, len);
        q->reply_len = q->reply ? len : 0;
        q->status = status > 0 ? status : 500;
        snprintf(q->ctype, sizeof q->ctype, "%s", content_type ? content_type : "");
        xSemaphoreGive(q->answered);
    }
    xSemaphoreGive(s_lock);
    return ok;
}
