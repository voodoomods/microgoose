// SPDX-License-Identifier: Apache-2.0
// Copyright 2026 VoodooMods
// MicroGoose: networking for Goose programs on the ESP32s. `import net;`
// Each extern binds to C in components/microgoose/include/mg_net_glue.h,
// which mg_net.c backs with ESP-IDF's WiFi, lwIP and HTTP. Waits take a
// timeout in milliseconds; -1 waits forever.

// --- WiFi -----------------------------------------------------------------
// Join the network `microgoose wifi` saved (or MG_WIFI_SSID/MG_WIFI_PASSWORD
// when the program was built). True once the board has an address.
extern fn wifi_connect() -> bool = "mg_g_wifi_connect";
// Join this network instead.
extern fn wifi_join(ssid: const u8[:], password: const u8[:]) -> bool = "mg_g_wifi_join";
extern fn wifi_connected() -> bool = "mg_g_wifi_connected";
extern fn wifi_wait(timeout_ms: i32) -> bool = "mg_g_wifi_wait";
extern fn wifi_ip(out: u8[>..]&) = "mg_g_wifi_ip";             // appends "192.168.1.23"
extern fn wifi_rssi() -> i32 = "mg_g_wifi_rssi";               // signal, dBm

// Set the clock from NTP; afterwards time() and time_ns() tell the date.
extern fn ntp_sync(timeout_ms: i32) -> bool = "mg_g_ntp_sync";

// --- HTTP client (http:// and https://) --------------------------------------
// The status code (200, 404, ...), or -1 when nothing answered. The
// response body is appended to `response`.
extern fn http_get(url: const u8[:], response: u8[>..]&) -> i32 = "mg_g_http_get";
extern fn http_post(url: const u8[:], content_type: const u8[:], body: const u8[:],
                    response: u8[>..]&) -> i32 = "mg_g_http_post";
// Any method: "GET", "POST", "PUT", "PATCH", "DELETE", "HEAD".
extern fn http_request(method: const u8[:], url: const u8[:], content_type: const u8[:],
                       body: const u8[:], response: u8[>..]&) -> i32 = "mg_g_http_request";

// --- HTTP server ----------------------------------------------------------------
// Serve HTTP on `port`, answered by the program: http_next hands over the
// next request (its id, or 0 when none came in time) and http_reply answers
// it. A request left unanswered for 30 s gets a 503.
extern fn http_serve(port: i32) -> bool = "mg_g_http_serve";
extern fn http_next(method: u8[>..]&, path: u8[>..]&, body: u8[>..]&, timeout_ms: i32) -> i32
    = "mg_g_http_next";
extern fn http_reply(id: i32, status: i32, content_type: const u8[:], body: const u8[:]) -> bool
    = "mg_g_http_reply";

// --- sockets ---------------------------------------------------------------------
// Socket handles, or -1. net_recv appends what arrived (at most `max`
// bytes) and returns its length: 0 when a TCP peer closed, -1 on an
// error, -2 when nothing came in time.
extern fn tcp_connect(host: const u8[:], port: i32, timeout_ms: i32) -> i32 = "mg_g_tcp_connect";
extern fn tcp_listen(port: i32) -> i32 = "mg_g_tcp_listen";
extern fn tcp_accept(listener: i32, timeout_ms: i32) -> i32 = "mg_g_tcp_accept";
extern fn udp_open(port: i32) -> i32 = "mg_g_udp_open";       // 0: any port
extern fn udp_send(sock: i32, host: const u8[:], port: i32, data: const u8[:]) -> i32
    = "mg_g_udp_send";
extern fn net_send(sock: i32, data: const u8[:]) -> i32 = "mg_g_net_send";
extern fn net_recv(sock: i32, out: u8[>..]&, max: i32, timeout_ms: i32) -> i32 = "mg_g_net_recv";
extern fn net_close(sock: i32) = "mg_g_net_close";

// --- MQTT ----------------------------------------------------------------------
// One broker at a time. url: "mqtt://host", "mqtt://host:1884", "mqtts://host"
// (TLS, checked like https://), "ws://" or "wss://". client_id "": the
// board's name and the end of its MAC; user and password "" for none.
// After a drop the board reconnects by itself and subscribes again.
extern fn mqtt_connect(url: const u8[:], client_id: const u8[:], user: const u8[:],
                       password: const u8[:], timeout_ms: i32) -> bool = "mg_g_mqtt_connect";
// Before mqtt_connect: what the broker publishes for the board when it
// drops off without mqtt_disconnect. topic "" clears it.
extern fn mqtt_will(topic: const u8[:], payload: const u8[:], qos: i32, retain: bool)
    = "mg_g_mqtt_will";
extern fn mqtt_connected() -> bool = "mg_g_mqtt_connected";
extern fn mqtt_disconnect() = "mg_g_mqtt_disconnect";       // also forgets the subscriptions
// qos 0, 1 or 2. Topics take the + and # wildcards; 16 subscriptions at most.
extern fn mqtt_publish(topic: const u8[:], payload: const u8[:], qos: i32, retain: bool) -> bool
    = "mg_g_mqtt_publish";
extern fn mqtt_subscribe(topic: const u8[:], qos: i32) -> bool = "mg_g_mqtt_subscribe";
extern fn mqtt_unsubscribe(topic: const u8[:]) -> bool = "mg_g_mqtt_unsubscribe";
// The next message: its topic and payload appended; false when none came
// in time. Up to 16 wait; messages over 64 KB are dropped.
extern fn mqtt_next(topic: u8[>..]&, payload: u8[>..]&, timeout_ms: i32) -> bool
    = "mg_g_mqtt_next";
