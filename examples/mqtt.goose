// SPDX-License-Identifier: Apache-2.0
// Copyright 2026 VoodooMods
// MicroGoose: a Goose program on MQTT. It connects to a broker, says it is
// online (and leaves a last will saying offline), publishes its chip
// temperature every 5 seconds, and answers commands sent to microgoose/cmd:
// "ping", "uptime" and "stop". Set `broker` to your broker first.
//   microgoose wifi YOUR-SSID
//   microgoose new mqtt --example mqtt
//   microgoose run mqtt/main.goose --target s3 --seconds 120
// and from the PC (Mosquitto's clients):
//   mosquitto_sub -h BROKER -t 'microgoose/#' -v
//   mosquitto_pub -h BROKER -t microgoose/cmd -m ping
import std;
import mcu;
import net;

fn main() {
    let broker = "mqtt://192.168.1.10";
    if !wifi_connect() {
        print("could not join the WiFi network");
        return;
    }
    mqtt_will("microgoose/status", "offline", 1, true);
    if !mqtt_connect(broker, "", "", "", 10000) {
        print("could not connect to ", broker);
        return;
    }
    mqtt_publish("microgoose/status", "online", 1, true);
    mqtt_subscribe("microgoose/cmd", 1);
    print("connected to ", broker, "; send commands to microgoose/cmd");

    var topic: u8[>..] = [];
    var payload: u8[>..] = [];
    var text: u8[>..] = [];
    var next_report = millis();
    loop {
        let now = millis();
        if now >= next_report {
            text.clear();
            format(text, chip_temp_c());
            mqtt_publish("microgoose/temp", text, 0, false);
            next_report = now + 5000;
        }
        topic.clear();
        payload.clear();
        if !mqtt_next(topic, payload, (next_report - now) as i32) { continue; }
        print(topic, ": ", payload);
        text.clear();
        if payload == "ping" {
            mqtt_publish("microgoose/reply", "pong", 1, false);
        } else if payload == "uptime" {
            format(text, millis() / 1000, " s");
            mqtt_publish("microgoose/reply", text, 1, false);
        } else if payload == "stop" {
            mqtt_publish("microgoose/status", "stopped", 1, true);
            break;
        } else {
            format(text, "unknown command: ", payload);
            mqtt_publish("microgoose/reply", text, 1, false);
        }
    }
    mqtt_disconnect();
    print("done");
}
