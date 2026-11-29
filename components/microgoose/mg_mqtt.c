// SPDX-License-Identifier: Apache-2.0
// Copyright 2026 VoodooMods
/* MicroGoose MQTT on ESP-IDF's esp-mqtt client (the espressif/mqtt
   component); see mg_net.h. One broker connection at a time.

   esp-mqtt runs its own task. Messages it receives are put back together
   here (it hands over large ones in pieces) and queued for the program,
   which takes them with mg_mqtt_next. Subscriptions are remembered and
   sent again whenever the client reconnects, so a program that
   subscribed once keeps its messages across a broker restart or a WiFi
   drop.

   Each connection has its own record (conn_t): the client, its event
   bits and the message it is putting together. Ending a connection
   retires the record. A connected client is stopped in place, which sends
   the broker a DISCONNECT (so it does not publish the last will) and takes
   up to a second. One that never got connected is stopped by a short-lived
   task instead, because esp-mqtt can take seconds to notice, and the
   program should not wait for it. Messages carry their connection's
   number, so one queued by a retired connection is never handed over. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "freertos/FreeRTOS.h"
#include "freertos/event_groups.h"
#include "freertos/queue.h"
#include "freertos/semphr.h"
#include "freertos/task.h"
#include "esp_crt_bundle.h"
#include "esp_log.h"
#include "esp_mac.h"
#include "mqtt_client.h"

#include "mg_net.h"

#define TAG "microgoose"
#define CONNECTED BIT0
#define FAILED BIT1
#define QUEUE_LEN 16
#define SUBS_MAX 16

typedef struct {
    char *topic;
    uint8_t *data;
    size_t len;
    unsigned gen;                      /* the connection that received it */
} msg_t;

typedef struct {
    esp_mqtt_client_handle_t client;
    EventGroupHandle_t ev;
    unsigned gen;
    msg_t part;                        /* the message being put back together */
    size_t got;
    int skip;
} conn_t;

static conn_t *s_conn;                 /* the program's connection, or NULL */
static unsigned s_gen;                 /* the number of the latest connection */
static QueueHandle_t s_msgs;           /* msg_t, from the client's task to the program */
static SemaphoreHandle_t s_lock;       /* guards s_subs */
static struct { char *topic; int qos; } s_subs[SUBS_MAX];
static unsigned s_dropped;

/* The last will, for the next mg_mqtt_connect. */
static char *s_will_topic;
static uint8_t *s_will_msg;
static size_t s_will_len;
static int s_will_qos, s_will_retain;

static void free_msg(msg_t *m) {
    free(m->topic);
    free(m->data);
    memset(m, 0, sizeof *m);
}

static char *dup_n(const char *s, size_t n) {
    char *c = malloc(n + 1);
    if (c) {
        memcpy(c, s, n);
        c[n] = 0;
    }
    return c;
}

/* What to show of a broker URL: without a user name and password in it. */
static void shown_url(const char *url, char *out, size_t size) {
    const char *host = strstr(url, "://");
    host = host ? host + 3 : url;
    const char *at = strchr(host, '@'), *slash = strchr(host, '/');
    if (at && (!slash || at < slash)) {
        snprintf(out, size, "%.*s%s", (int)(host - url), url, at + 1);
    } else {
        snprintf(out, size, "%s", url);
    }
}

static const char *refusal(esp_mqtt_connect_return_code_t c) {
    switch (c) {
    case MQTT_CONNECTION_REFUSE_PROTOCOL: return "it does not speak this MQTT version";
    case MQTT_CONNECTION_REFUSE_ID_REJECTED: return "it rejected the client id";
    case MQTT_CONNECTION_REFUSE_SERVER_UNAVAILABLE: return "it is unavailable";
    case MQTT_CONNECTION_REFUSE_BAD_USERNAME: return "bad user name or password";
    case MQTT_CONNECTION_REFUSE_NOT_AUTHORIZED: return "not authorized";
    default: return "it refused";
    }
}

static void resubscribe(esp_mqtt_client_handle_t c) {
    xSemaphoreTake(s_lock, portMAX_DELAY);
    for (int i = 0; i < SUBS_MAX; i++)
        if (s_subs[i].topic) esp_mqtt_client_subscribe_single(c, s_subs[i].topic, s_subs[i].qos);
    xSemaphoreGive(s_lock);
}

static void on_data(conn_t *c, esp_mqtt_event_handle_t e) {
    msg_t *p = &c->part;
    if (e->current_data_offset == 0) {           /* the first piece: it has the topic */
        free_msg(p);
        c->got = 0;
        c->skip = e->total_data_len > MG_MQTT_MSG_MAX;
        if (c->skip) {
            ESP_LOGW(TAG, "mqtt: dropped a %d-byte message on %.*s (over %d bytes)",
                     e->total_data_len, e->topic_len, e->topic, MG_MQTT_MSG_MAX);
            return;
        }
        p->topic = dup_n(e->topic, (size_t)e->topic_len);
        p->len = (size_t)e->total_data_len;
        p->data = malloc(p->len ? p->len : 1);
        p->gen = c->gen;
        if (!p->topic || !p->data) {
            free_msg(p);
            c->skip = 1;
            s_dropped++;
            return;
        }
    }
    if (c->skip || !p->data) return;
    size_t off = (size_t)e->current_data_offset, n = (size_t)e->data_len;
    if (off + n > p->len) n = off < p->len ? p->len - off : 0;
    memcpy(p->data + off, e->data, n);
    c->got += n;
    if (c->got < p->len) return;
    if (xQueueSend(s_msgs, p, 0) == pdTRUE) {
        memset(p, 0, sizeof *p);                 /* the queue owns it now */
    } else {
        if (s_dropped++ % 100 == 0)
            ESP_LOGW(TAG, "mqtt: the program is not keeping up; dropped %u messages so far",
                     s_dropped);
        free_msg(p);
    }
}

static void on_mqtt(void *arg, esp_event_base_t base, int32_t id, void *data) {
    conn_t *c = arg;
    esp_mqtt_event_handle_t e = data;
    switch ((esp_mqtt_event_id_t)id) {
    case MQTT_EVENT_CONNECTED:
        resubscribe(e->client);
        xEventGroupClearBits(c->ev, FAILED);
        xEventGroupSetBits(c->ev, CONNECTED);
        break;
    case MQTT_EVENT_DISCONNECTED:
        xEventGroupClearBits(c->ev, CONNECTED);
        break;
    case MQTT_EVENT_ERROR:
        if (e->error_handle->error_type == MQTT_ERROR_TYPE_CONNECTION_REFUSED)
            ESP_LOGW(TAG, "mqtt: the broker refused the connection: %s",
                     refusal(e->error_handle->connect_return_code));
        xEventGroupSetBits(c->ev, FAILED);
        break;
    case MQTT_EVENT_DATA:
        on_data(c, e);
        break;
    default:
        break;
    }
}

static void free_conn(conn_t *c) {
    if (c->client) esp_mqtt_client_destroy(c->client);   /* stops its task first */
    free_msg(&c->part);
    if (c->ev) vEventGroupDelete(c->ev);
    free(c);
}

#define RETIRING_MAX 2                 /* clients stopped in the background at once */
static int s_retiring;           /* __atomic: tasks on either core */

static void retire_task(void *arg) {
    free_conn(arg);
    __atomic_fetch_sub(&s_retiring, 1, __ATOMIC_SEQ_CST);
    vTaskDelete(NULL);
}

/* End a connection; see the top of the file. A program that keeps
   retrying an unreachable broker would pile up clients still giving up
   (about 13 KB each), so past RETIRING_MAX they are stopped in place. */
static void retire(conn_t *c) {
    if (!c) return;
    if (c->client && !(xEventGroupGetBits(c->ev) & CONNECTED)) {
        if (__atomic_add_fetch(&s_retiring, 1, __ATOMIC_SEQ_CST) <= RETIRING_MAX &&
            xTaskCreate(retire_task, "mqtt_retire", 3072, c, 5, NULL) == pdPASS)
            return;
        __atomic_fetch_sub(&s_retiring, 1, __ATOMIC_SEQ_CST);
    }
    free_conn(c);
}

static int init_once(void) {
    if (!s_msgs) s_msgs = xQueueCreate(QUEUE_LEN, sizeof(msg_t));
    if (!s_lock) s_lock = xSemaphoreCreateMutex();
    return s_msgs && s_lock;
}

void mg_mqtt_will(const char *topic, const void *payload, size_t len, int qos, int retain) {
    free(s_will_topic);
    free(s_will_msg);
    s_will_topic = NULL;
    s_will_msg = NULL;
    s_will_len = 0;
    if (!topic || !topic[0]) return;
    s_will_topic = strdup(topic);
    s_will_msg = malloc(len ? len : 1);
    if (!s_will_topic || !s_will_msg) {
        free(s_will_topic);
        free(s_will_msg);
        s_will_topic = NULL;
        s_will_msg = NULL;
        return;
    }
    if (len) memcpy(s_will_msg, payload, len);
    s_will_len = len;
    s_will_qos = qos;
    s_will_retain = retain;
}

int mg_mqtt_connect(const char *url, const char *client_id, const char *user,
                    const char *password, int timeout_ms) {
    if (!init_once()) return 0;
    mg_mqtt_disconnect();
    char id[64];
    if (!client_id || !client_id[0]) {
        uint8_t mac[6] = { 0 };
        esp_read_mac(mac, ESP_MAC_WIFI_STA);
        snprintf(id, sizeof id, "%s-%02x%02x%02x", mg_net_hostname(), mac[3], mac[4], mac[5]);
        client_id = id;
    }
    esp_mqtt_client_config_t cfg = {
        .broker.address.uri = url,
        .broker.verification.crt_bundle_attach = esp_crt_bundle_attach,
        .credentials.client_id = client_id,
        .credentials.username = user && user[0] ? user : NULL,
        .credentials.authentication.password = password && password[0] ? password : NULL,
        /* How long one network step may take, connecting included: about the
           program's timeout, so a client that gave up stops soon after. */
        .network.timeout_ms = timeout_ms < 0 || timeout_ms > 10000 ? 10000
                              : timeout_ms < 1000 ? 1000 : timeout_ms,
    };
    if (s_will_topic) {
        cfg.session.last_will.topic = s_will_topic;
        cfg.session.last_will.msg = (const char *)s_will_msg;
        cfg.session.last_will.msg_len = (int)s_will_len;
        cfg.session.last_will.qos = s_will_qos;
        cfg.session.last_will.retain = s_will_retain;
    }
    char shown[96];
    shown_url(url, shown, sizeof shown);
    conn_t *c = calloc(1, sizeof *c);
    if (!c || !(c->ev = xEventGroupCreate())) {
        free(c);
        return 0;
    }
    c->gen = ++s_gen;
    c->client = esp_mqtt_client_init(&cfg);
    if (!c->client) {
        ESP_LOGW(TAG, "mqtt: cannot use %s", shown);
        free_conn(c);
        return 0;
    }
    esp_mqtt_client_register_event(c->client, MQTT_EVENT_ANY, on_mqtt, c);
    if (esp_mqtt_client_start(c->client) != ESP_OK) {
        free_conn(c);
        return 0;
    }
    TickType_t t = timeout_ms < 0 ? portMAX_DELAY : pdMS_TO_TICKS(timeout_ms);
    EventBits_t bits = xEventGroupWaitBits(c->ev, CONNECTED | FAILED, pdFALSE, pdFALSE, t);
    if (!(bits & CONNECTED)) {
        ESP_LOGW(TAG, "mqtt: could not connect to %s", shown);
        retire(c);
        return 0;
    }
    s_conn = c;
    ESP_LOGI(TAG, "mqtt: connected to %s as %s", shown, client_id);
    return 1;
}

int mg_mqtt_connected(void) {
    return s_conn && (xEventGroupGetBits(s_conn->ev) & CONNECTED);
}

void mg_mqtt_disconnect(void) {
    conn_t *c = s_conn;
    s_conn = NULL;
    s_gen++;                                     /* what it queued is stale now */
    retire(c);
    msg_t m;
    while (s_msgs && xQueueReceive(s_msgs, &m, 0) == pdTRUE) free_msg(&m);
    if (s_lock) {
        xSemaphoreTake(s_lock, portMAX_DELAY);
        for (int i = 0; i < SUBS_MAX; i++) {
            free(s_subs[i].topic);
            s_subs[i].topic = NULL;
        }
        xSemaphoreGive(s_lock);
    }
}

int mg_mqtt_publish(const char *topic, const void *payload, size_t len, int qos, int retain) {
    if (!s_conn) return 0;
    return esp_mqtt_client_publish(s_conn->client, topic, (const char *)payload, (int)len, qos,
                                   retain) >= 0;
}

int mg_mqtt_subscribe(const char *topic, int qos) {
    if (!s_conn || !topic || !topic[0]) return 0;
    xSemaphoreTake(s_lock, portMAX_DELAY);
    int slot = -1;
    for (int i = 0; i < SUBS_MAX; i++) {
        if (s_subs[i].topic && !strcmp(s_subs[i].topic, topic)) {
            slot = i;
            break;
        }
        if (!s_subs[i].topic && slot < 0) slot = i;
    }
    int ok = slot >= 0;
    if (ok && !s_subs[slot].topic) ok = (s_subs[slot].topic = strdup(topic)) != NULL;
    if (ok) s_subs[slot].qos = qos;
    xSemaphoreGive(s_lock);
    if (!ok) {
        ESP_LOGW(TAG, "mqtt: cannot subscribe to %s: %d subscriptions at most", topic, SUBS_MAX);
        return 0;
    }
    /* Not connected right now: it is sent when the client reconnects. */
    return !mg_mqtt_connected() ||
           esp_mqtt_client_subscribe_single(s_conn->client, topic, qos) >= 0;
}

int mg_mqtt_unsubscribe(const char *topic) {
    if (!s_conn || !topic) return 0;
    xSemaphoreTake(s_lock, portMAX_DELAY);
    int found = 0;
    for (int i = 0; i < SUBS_MAX; i++) {
        if (s_subs[i].topic && !strcmp(s_subs[i].topic, topic)) {
            free(s_subs[i].topic);
            s_subs[i].topic = NULL;
            found = 1;
        }
    }
    xSemaphoreGive(s_lock);
    if (!found) return 0;
    return !mg_mqtt_connected() || esp_mqtt_client_unsubscribe(s_conn->client, topic) >= 0;
}

int mg_mqtt_next(mg_sink_fn topic, mg_sink_fn payload, void *topic_ctx, void *payload_ctx,
                 int timeout_ms) {
    if (!s_msgs) return 0;
    TickType_t until = xTaskGetTickCount() + pdMS_TO_TICKS(timeout_ms < 0 ? 0 : timeout_ms);
    for (;;) {
        TickType_t now = xTaskGetTickCount();
        TickType_t t = timeout_ms < 0 ? portMAX_DELAY : (until > now ? until - now : 0);
        msg_t m;
        if (xQueueReceive(s_msgs, &m, t) != pdTRUE) return 0;
        if (m.gen != s_gen) {                    /* from a connection that ended */
            free_msg(&m);
            continue;
        }
        topic(topic_ctx, m.topic, strlen(m.topic));
        if (m.len) payload(payload_ctx, m.data, m.len);
        free_msg(&m);
        return 1;
    }
}
