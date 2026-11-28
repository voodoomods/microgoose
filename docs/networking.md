# Networking

`import net;` gives a Goose program WiFi, HTTP and sockets on the ESP32-S3 and
the classic ESP32. It works the same way as `import esp;`: `lib/net.goose`
is a list of `extern fn`s, and `components/microgoose/mg_net.c` implements
them on ESP-IDF's WiFi driver, lwIP and HTTP stacks. The STM32H743 has no
radio, so building a networked program for `h7` is an error.

## Saving your network

The board joins the network you save once on your PC:

```bash
microgoose wifi MyNetwork
```

It asks for the password and saves it in `~/.microgoose/wifi.json`
(readable only by you). `--name kitchen` names the boards on the network
(`kitchen.local`); the default name is `microgoose`. `microgoose wifi` alone
shows what is saved, `--forget` deletes it, and `--open` saves a network
with no password.

`MG_WIFI_SSID` and `MG_WIFI_PASSWORD` take the place of the saved file, for
CI and scripts. The password is built into the firmware only when the
program uses the network; other programs carry empty settings.

## A first networked program

`examples/web.goose` joins the network, sets the clock, fetches a page over
HTTPS, and then serves its own page:

```bash
microgoose new web --example web
microgoose run web/main.goose --target s3 --seconds 120
```

```text
I (1234) microgoose: wifi: joined MyNetwork as 192.168.1.23 (microgoose.local)
joined as 192.168.1.23, signal -48 dBm
clock set: 1795900000 seconds since 1970
GET https://example.com/ -> 200, 577 bytes
serving http://192.168.1.23/
GET /
```

Open `http://microgoose.local/` in a browser. Name resolution with `.local`
needs mDNS on the PC: it is built into macOS, Linux and current Windows.

## The API

Waits take a timeout in milliseconds, and `-1` waits forever. Strings go in
as any `u8` array or slice; text comes back appended to a builder
(`u8[>..]`), as in the rest of Goose's standard library.

### WiFi and time

| Function | Returns | Notes |
|---|---|---|
| `wifi_connect()` | `bool` | joins the saved network; true once the board has an address |
| `wifi_join(ssid, password)` | `bool` | joins this network instead |
| `wifi_connected()` | `bool` | |
| `wifi_wait(timeout_ms)` | `bool` | waits for a link that dropped; the board reconnects by itself |
| `wifi_ip(out)` | — | appends the address, `192.168.1.23` |
| `wifi_rssi()` | `i32` | signal strength, dBm |
| `ntp_sync(timeout_ms)` | `bool` | sets the clock from `pool.ntp.org`; then `time()` is the date |

### HTTP client

| Function | Returns |
|---|---|
| `http_get(url, response)` | the status code, or `-1` when nothing answered |
| `http_post(url, content_type, body, response)` | the same |
| `http_request(method, url, content_type, body, response)` | the same; any method |

`https://` URLs are checked against ESP-IDF's bundle of common root
certificates. The response body is appended to `response`.

### HTTP server

The program answers the requests itself, one at a time:

```goose
http_serve(80);
loop {
    method.clear(); path.clear(); body.clear();
    let id = http_next(method, path, body, -1);
    if id == 0 { continue; }
    http_reply(id, 200, "text/plain", "hello\n");
}
```

| Function | Returns | Notes |
|---|---|---|
| `http_serve(port)` | `bool` | starts listening |
| `http_next(method, path, body, timeout_ms)` | `i32` | the next request's id, or `0` when none came in time; the path keeps its query string |
| `http_reply(id, status, content_type, body)` | `bool` | answers request `id` |

A request the program leaves unanswered for 30 seconds gets a
`503 Service Unavailable`. Request bodies are cut at 64 KB.

### Sockets

| Function | Returns |
|---|---|
| `tcp_connect(host, port, timeout_ms)` | a socket, or `-1` |
| `tcp_listen(port)` | a listening socket, or `-1` |
| `tcp_accept(listener, timeout_ms)` | a connected socket, or `-1` (also on a timeout) |
| `udp_open(port)` | a socket bound to `port` (`0`: any), or `-1` |
| `net_send(sock, data)` | bytes sent, or `-1` |
| `udp_send(sock, host, port, data)` | bytes sent, or `-1` |
| `net_recv(sock, out, max, timeout_ms)` | bytes appended to `out`; `0` when a TCP peer closed, `-1` on an error, `-2` on a timeout |
| `net_close(sock)` | — |

## Joining before `main()`

`--net` makes the board join the saved network before the program starts,
whether or not the program imports `net`:

```bash
microgoose run main.goose --net --name lab-bench
```

## Memory

WiFi, lwIP and the HTTP server take their memory from the chip's internal
RAM, plus buffers for TLS while an `https://` request runs. On the
WROOM-32, which has no PSRAM, `examples/web.goose` still has 67 KB of heap
free while it serves pages after an HTTPS fetch, with the default 16 KB data
stacks. Raise `--reserve` with that budget in mind.

Tested on the ESP32-S3 and the WROOM-32: joining, `.local` names, NTP, an
HTTPS GET, and the server answering 30 requests sent at once (they queue and
are answered in turn).

`chip_temp_c()` reads −273 on the classic ESP32, which has no temperature
sensor (see [Hardware API](hardware-api.md#sensors-and-system)).
