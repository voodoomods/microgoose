// SPDX-License-Identifier: Apache-2.0
// Copyright 2026 VoodooMods
/* MicroGoose networking on ESP-IDF (mg_net.c): WiFi, mDNS, time, HTTP,
   sockets. Plain C; Goose reaches it through mg_net_glue.h (`import net;`).
   Every call that waits takes a timeout in milliseconds. */
#pragma once
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* Where a call delivers bytes it receives (an HTTP body, say). */
typedef void (*mg_sink_fn)(void *ctx, const void *data, size_t len);

/* ---- WiFi ---- */
/* Join a network as a station and wait for an address. Starts the WiFi
   driver on first use; after that, switches networks. Keeps reconnecting
   if the link drops. hostname also names the board on mDNS
   (<hostname>.local); NULL or "" keeps the last one. 1 when connected. */
int mg_net_wifi_start(const char *ssid, const char *password, const char *hostname,
                      int timeout_ms);
int mg_net_wifi_connected(void);
int mg_net_wifi_wait(int timeout_ms);              /* 1 once connected */
int mg_net_wifi_ip(char *buf, size_t size);         /* "192.168.1.23"; its length */
int mg_net_wifi_rssi(void);                         /* dBm, or 0 when not connected */
void mg_net_wifi_stop(void);

/* ---- time ---- */
/* Set the clock from NTP (pool.ntp.org): time_ns() is wall-clock time after. */
int mg_net_ntp_sync(int timeout_ms);

/* ---- HTTP client (http:// and https://, verified against the CA bundle) ---- */
/* The status code (200, 404, ...), or -1 when there was no response. The
   response body goes to sink. body may be NULL for no request body. */
int mg_net_http(const char *method, const char *url, const char *content_type,
                const void *body, size_t body_len, mg_sink_fn sink, void *ctx, int timeout_ms);

/* ---- sockets (lwIP): descriptors, or -1 ---- */
int mg_net_tcp_connect(const char *host, int port, int timeout_ms);
int mg_net_tcp_listen(int port);
int mg_net_tcp_accept(int listener, int timeout_ms);   /* -1 on timeout too */
int mg_net_udp_open(int port);                         /* 0: any port */
/* Bytes sent, or -1. */
int mg_net_send(int sock, const void *data, size_t len);
int mg_net_udp_send(int sock, const char *host, int port, const void *data, size_t len);
/* Bytes received; 0 when a TCP peer closed; -1 on error; -2 on timeout. */
int mg_net_recv(int sock, void *buf, size_t size, int timeout_ms);
void mg_net_close(int sock);

/* ---- HTTP server, answered from the program ---- */
/* The program polls: http_next hands it the next request, http_reply
   answers it. One request is in flight at a time; a request the program
   doesn't answer within 30 s gets a 503. */
int mg_net_http_serve(int port);                       /* 1 when listening */
/* The request's id (>= 1), or 0 when none came within the timeout. Method,
   path (with its query) and body go to the sinks. */
int mg_net_http_next(mg_sink_fn method, mg_sink_fn path, mg_sink_fn body, void *method_ctx,
                     void *path_ctx, void *body_ctx, int timeout_ms);
int mg_net_http_reply(int id, int status, const char *content_type, const void *body,
                      size_t len);

/* ---- MQTT (mg_mqtt.c) ---- */
/* One broker connection at a time. url: mqtt://, mqtts:// (TLS, checked
   against the CA bundle), ws:// or wss://, with an optional :port.
   client_id NULL or "": the hostname and the end of the MAC. user and
   password NULL or "" for none. esp-mqtt reconnects by itself after a
   drop, and subscriptions are sent again each time. */
#define MG_MQTT_MSG_MAX (64 * 1024)   /* larger messages are dropped */
int mg_mqtt_connect(const char *url, const char *client_id, const char *user,
                    const char *password, int timeout_ms);   /* 1 once connected */
/* What the broker publishes for the board if it drops off without
   mg_mqtt_disconnect; for the next mg_mqtt_connect. topic "" clears it. */
void mg_mqtt_will(const char *topic, const void *payload, size_t len, int qos, int retain);
int mg_mqtt_connected(void);
void mg_mqtt_disconnect(void);                  /* also forgets the subscriptions */
int mg_mqtt_publish(const char *topic, const void *payload, size_t len, int qos, int retain);
int mg_mqtt_subscribe(const char *topic, int qos);   /* + and # wildcards */
int mg_mqtt_unsubscribe(const char *topic);
/* The next message, its topic and payload to the sinks: 1, or 0 when none
   came in time. */
int mg_mqtt_next(mg_sink_fn topic, mg_sink_fn payload, void *topic_ctx, void *payload_ctx,
                 int timeout_ms);

/* ---- the board's own services (mg_ota.c, mg_console.c) ---- */
#define MG_OTA_PORT 3232          /* update listener: /info, /nonce, /update, /restart */
#define MG_CONSOLE_PORT 3233      /* network console: what the board prints, from boot */

/* Before main() in a networked program: join WiFi, start the console and
   the update listener. */
void mg_ota_boot(void);
/* The network the board joined at boot (from USB-flashed settings, kept in NVS). */
const char *mg_net_saved_ssid(void);
const char *mg_net_saved_password(void);
const char *mg_net_hostname(void);
int mg_net_nvs_init(void);                /* 1 when NVS is usable */
int mg_console_start(void);               /* tee the console into the history ring */
int mg_console_serve(int port);           /* serve it over TCP */
/* Read the history: what reader `pos` hasn't had yet, at most max bytes
   (a reader that fell behind skips ahead). Start at mg_console_oldest()
   for everything since boot. */
size_t mg_console_take(uint32_t *pos, char *buf, size_t max);
uint32_t mg_console_oldest(void);

/* ---- SSH (mg_ssh_esp.c) ---- */
#define MG_SSH_PORT 22
/* Serve SSH and SFTP on MG_SSH_PORT, for the keys microgoose put in the
   image (or the board kept from an earlier one). 1 when listening. */
int mg_ssh_start(void);

#ifdef __cplusplus
}
#endif
