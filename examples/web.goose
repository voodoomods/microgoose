// SPDX-License-Identifier: Apache-2.0
// Copyright 2026 VoodooMods
// MicroGoose: a Goose program on the network. `import net;` joins the WiFi
// network `microgoose wifi` saved, sets the clock, fetches a page over
// HTTPS, then answers HTTP itself: open http://microgoose.local/ (or the
// address it prints) in a browser.
//   microgoose wifi YOUR-SSID
//   microgoose new web --example web
//   microgoose run web/main.goose --target s3 --seconds 120
import std;
import os;
import mcu;
import net;

fn main() {
    if !wifi_connect() {
        print("could not join the WiFi network");
        return;
    }
    var ip: u8[>..] = [];
    wifi_ip(ip);
    print("joined as ", ip, ", signal ", wifi_rssi(), " dBm");

    if ntp_sync(10000) {
        print("clock set: ", time() as i64, " seconds since 1970");
    }

    var page: u8[>..] = [];
    let status = http_get("https://example.com/", page);
    print("GET https://example.com/ -> ", status, ", ", page.len, " bytes");

    if !http_serve(80) {
        print("could not start the web server");
        return;
    }
    print("serving http://", ip, "/");
    var hits = 0;
    var method: u8[>..] = [];
    var path: u8[>..] = [];
    var body: u8[>..] = [];
    loop {
        method.clear();
        path.clear();
        body.clear();
        let id = http_next(method, path, body, -1);
        if id == 0 { continue; }
        hits++;
        print(method, " ", path);
        var reply: u8[>..] = [];
        if path == "/" {
            format(reply, "<h1>Hello from Goose</h1><p>request ", hits, ", up ",
                   millis() / 1000, " s, ", free_heap(), " bytes free, chip at ",
                   chip_temp_c(), " C</p>");
            http_reply(id, 200, "text/html", reply);
        } else {
            format(reply, "no page at ", path, "\n");
            http_reply(id, 404, "text/plain", reply);
        }
    }
}
