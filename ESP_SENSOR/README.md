# ESP_SENSOR - ESP32 D1 with AHTx0 + BMP280

Publishes a retained JSON message, default topic `ESP_SENSOR/data`:

    {"temp":21.34,"hum":45.2,"pres":1013.25}

A value is `null` when its sensor does not answer. `temp` is the average of both sensors.

## Requirements (Arduino IDE)
- Board package: esp32, board "WEMOS D1 MINI ESP32" (or "ESP32 Dev Module")
- Libraries: Adafruit AHTX0, Adafruit BMP280, PubSubClient (plus their dependencies)
- Put all files in a folder named `ESP_SENSOR` and open `ESP_SENSOR.ino`
- No library edits needed: BMP280 addresses 0x76 and 0x77 are both tried

## Wiring
| Sensor | ESP32 D1 |
|---|---|
| VCC | 3V3 |
| GND | GND |
| SDA | GPIO21 |
| SCL | GPIO22 |

## First setup
1. Flash, power up, and join the open WiFi network `ESP_SENSOR-XXXXXX`.
2. Fill in WiFi, MQTT server/port/topic, interval and power mode, then save.
3. Later changes: `http://<hostname>.local/config`.
4. Back to the hotspot: press reset, then press it again within 3 s (about half a second apart
   is fine). Holding GPIO0 low for 5 s while the device is awake also works.

## Power modes
| Mode | Behaviour |
|---|---|
| Auto (default) | deep sleep if the interval is 10 s or more, else stay connected |
| Deep sleep | wake, measure, publish, sleep |
| Stay connected | WiFi modem sleep, fixed cadence |

In deep sleep mode the device stays awake after power-up/reset until 2 minutes pass without
web requests. Use that window (press reset) for the settings page and OTA updates.

The serial monitor prints `Awake ... ms` before each sleep. If that exceeds the interval,
messages arrive slower than configured. A static IP and a broker IP address shorten it.

After more than 3 failed cycles the sleep time grows, up to 5 minutes.

## Notes
- The default pressure offset is -1.0 hPa (as in the original sketch).
- A connected ESP32 warms its surroundings; calibrate with the temperature offset.
- The hotspot and OTA have no password.
