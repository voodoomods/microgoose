// SPDX-License-Identifier: Apache-2.0
// Copyright 2026 VoodooMods
/* MicroGoose: the C side of lib/net.goose. `microgoose build` passes this
   header to the Goose compiler (--include) for programs that `import net;`,
   so it is compiled into the program's C after Goose's own type
   declarations: it can take Goose's slices (sl_u8: data and length) and
   append to its string builders (gs_rref, through gs_bld_append), and hands
   plain C to mg_net.c. */
#pragma once
#include <stdlib.h>
#include <string.h>
#include "mg_net.h"

/* A Goose string as a C string; free() it. */
static char *mg_g_cstr(sl_u8 s) {
    size_t n = s.len > 0 ? (size_t)s.len : 0;
    char *c = (char *)malloc(n + 1);
    if (!c) return NULL;
    if (n) memcpy(c, s.data, n);
    c[n] = 0;
    return c;
}

static void mg_g_append(void *ctx, const void *data, size_t len) {
    gs_bld_append(*(gs_rref *)ctx, data, (int64_t)len);
}

/* ---- WiFi ---- */
static uint8_t mg_g_wifi_connect(void) {
    /* The network `microgoose wifi` saved: the board joined it before main(). */
    return (uint8_t)mg_net_wifi_start(mg_net_saved_ssid(), mg_net_saved_password(),
                                      mg_net_hostname(), 20000);
}
static uint8_t mg_g_wifi_join(sl_u8 ssid, sl_u8 password) {
    char *s = mg_g_cstr(ssid), *p = mg_g_cstr(password);
    int ok = s && p && mg_net_wifi_start(s, p, mg_net_hostname(), 20000);
    free(s);
    free(p);
    return (uint8_t)ok;
}
static uint8_t mg_g_wifi_connected(void) { return (uint8_t)mg_net_wifi_connected(); }
static uint8_t mg_g_wifi_wait(gs_i32 timeout_ms) { return (uint8_t)mg_net_wifi_wait((int)timeout_ms); }
static void mg_g_wifi_ip(gs_rref out) {
    char ip[16];
    int n = mg_net_wifi_ip(ip, sizeof ip);
    gs_bld_append(out, ip, n);
}
static gs_i32 mg_g_wifi_rssi(void) { return (gs_i32)mg_net_wifi_rssi(); }
static uint8_t mg_g_ntp_sync(gs_i32 timeout_ms) { return (uint8_t)mg_net_ntp_sync((int)timeout_ms); }

/* ---- HTTP client ---- */
static gs_i32 mg_g_http_request(sl_u8 method, sl_u8 url, sl_u8 content_type, sl_u8 body,
                                gs_rref response) {
    char *m = mg_g_cstr(method), *u = mg_g_cstr(url), *t = mg_g_cstr(content_type);
    int r = -1;
    if (m && u && t)
        r = mg_net_http(m, u, t, body.len > 0 ? body.data : NULL, (size_t)(body.len > 0 ? body.len : 0),
                        mg_g_append, &response, 30000);
    free(m);
    free(u);
    free(t);
    return (gs_i32)r;
}
static gs_i32 mg_g_http_get(sl_u8 url, gs_rref response) {
    char *u = mg_g_cstr(url);
    int r = u ? mg_net_http("GET", u, NULL, NULL, 0, mg_g_append, &response, 30000) : -1;
    free(u);
    return (gs_i32)r;
}
static gs_i32 mg_g_http_post(sl_u8 url, sl_u8 content_type, sl_u8 body, gs_rref response) {
    sl_u8 post = { (uint8_t *)"POST", 4 };
    return mg_g_http_request(post, url, content_type, body, response);
}

/* ---- sockets ---- */
static gs_i32 mg_g_tcp_connect(sl_u8 host, gs_i32 port, gs_i32 timeout_ms) {
    char *h = mg_g_cstr(host);
    int fd = h ? mg_net_tcp_connect(h, (int)port, (int)timeout_ms) : -1;
    free(h);
    return (gs_i32)fd;
}
static gs_i32 mg_g_tcp_listen(gs_i32 port) { return (gs_i32)mg_net_tcp_listen((int)port); }
static gs_i32 mg_g_tcp_accept(gs_i32 listener, gs_i32 timeout_ms) {
    return (gs_i32)mg_net_tcp_accept((int)listener, (int)timeout_ms);
}
static gs_i32 mg_g_udp_open(gs_i32 port) { return (gs_i32)mg_net_udp_open((int)port); }
static gs_i32 mg_g_net_send(gs_i32 sock, sl_u8 data) {
    return (gs_i32)mg_net_send((int)sock, data.data, (size_t)(data.len > 0 ? data.len : 0));
}
static gs_i32 mg_g_udp_send(gs_i32 sock, sl_u8 host, gs_i32 port, sl_u8 data) {
    char *h = mg_g_cstr(host);
    int r = h ? mg_net_udp_send((int)sock, h, (int)port, data.data,
                                (size_t)(data.len > 0 ? data.len : 0)) : -1;
    free(h);
    return (gs_i32)r;
}
static gs_i32 mg_g_net_recv(gs_i32 sock, gs_rref out, gs_i32 max, gs_i32 timeout_ms) {
    size_t n = max > 0 ? (size_t)max : 1460;
    if (n > 16384) n = 16384;
    char *buf = (char *)malloc(n);
    if (!buf) return -1;
    int r = mg_net_recv((int)sock, buf, n, (int)timeout_ms);
    if (r > 0) gs_bld_append(out, buf, r);
    free(buf);
    return (gs_i32)r;
}
static void mg_g_net_close(gs_i32 sock) { mg_net_close((int)sock); }

/* ---- HTTP server ---- */
static uint8_t mg_g_http_serve(gs_i32 port) { return (uint8_t)mg_net_http_serve((int)port); }
static gs_i32 mg_g_http_next(gs_rref method, gs_rref path, gs_rref body, gs_i32 timeout_ms) {
    return (gs_i32)mg_net_http_next(mg_g_append, mg_g_append, mg_g_append, &method, &path, &body,
                                    (int)timeout_ms);
}
static uint8_t mg_g_http_reply(gs_i32 id, gs_i32 status, sl_u8 content_type, sl_u8 body) {
    char *t = mg_g_cstr(content_type);
    int ok = t && mg_net_http_reply((int)id, (int)status, t, body.data,
                                    (size_t)(body.len > 0 ? body.len : 0));
    free(t);
    return (uint8_t)ok;
}

/* ---- MQTT ---- */
static uint8_t mg_g_mqtt_connect(sl_u8 url, sl_u8 client_id, sl_u8 user, sl_u8 password,
                                 gs_i32 timeout_ms) {
    char *u = mg_g_cstr(url), *i = mg_g_cstr(client_id), *n = mg_g_cstr(user),
         *p = mg_g_cstr(password);
    int ok = u && i && n && p && mg_mqtt_connect(u, i, n, p, (int)timeout_ms);
    free(u);
    free(i);
    free(n);
    free(p);
    return (uint8_t)ok;
}
static void mg_g_mqtt_will(sl_u8 topic, sl_u8 payload, gs_i32 qos, uint8_t retain) {
    char *t = mg_g_cstr(topic);
    if (t) mg_mqtt_will(t, payload.data, (size_t)(payload.len > 0 ? payload.len : 0), (int)qos,
                        retain);
    free(t);
}
static uint8_t mg_g_mqtt_connected(void) { return (uint8_t)mg_mqtt_connected(); }
static void mg_g_mqtt_disconnect(void) { mg_mqtt_disconnect(); }
static uint8_t mg_g_mqtt_publish(sl_u8 topic, sl_u8 payload, gs_i32 qos, uint8_t retain) {
    char *t = mg_g_cstr(topic);
    int ok = t && mg_mqtt_publish(t, payload.data, (size_t)(payload.len > 0 ? payload.len : 0),
                                  (int)qos, retain);
    free(t);
    return (uint8_t)ok;
}
static uint8_t mg_g_mqtt_subscribe(sl_u8 topic, gs_i32 qos) {
    char *t = mg_g_cstr(topic);
    int ok = t && mg_mqtt_subscribe(t, (int)qos);
    free(t);
    return (uint8_t)ok;
}
static uint8_t mg_g_mqtt_unsubscribe(sl_u8 topic) {
    char *t = mg_g_cstr(topic);
    int ok = t && mg_mqtt_unsubscribe(t);
    free(t);
    return (uint8_t)ok;
}
static uint8_t mg_g_mqtt_next(gs_rref topic, gs_rref payload, gs_i32 timeout_ms) {
    return (uint8_t)mg_mqtt_next(mg_g_append, mg_g_append, &topic, &payload, (int)timeout_ms);
}
