// Additional board URL:
// https://espressif.github.io/arduino-esp32/package_esp32_index.json
#pragma once

#if !defined(ESP32)
#error "ESP32 boards only"
#endif

#include <ArduinoOTA.h>
#include <ESPmDNS.h>
#include <PubSubClient.h>
#include <WebServer.h>
#include <WiFi.h>
#include <Wire.h>
#include "esp_sleep.h"
#include "esp_timer.h"

#include "ConfigPortal.h"
#include "Sensors.h"

/* EDIT FOLLOWING ITEMS ========================== */

#if defined(LED_BUILTIN)
#define LED_PIN LED_BUILTIN
#else
#define LED_PIN 2  // ESP32 D1 onboard LED
#endif
#define LED_ON       HIGH  // swap LED_ON / LED_OFF for an active-low LED
#define LED_OFF      LOW
#define LED_BLINK_MS 20

#define AUTO_SLEEP_FROM_S    10           // "Auto" power mode: deep sleep from this interval on
#define MAINTENANCE_MS       120000UL     // awake after reset in deep sleep mode (web + OTA)
#define MQTT_RETRY_INTERVAL  5000UL
#define WIFI_WATCHDOG_MS     600000UL
#define TX_DRAIN_MS          30
#define MIN_SLEEP_US         100000ULL    // 100 ms
#define MAX_BACKOFF_S        300          // longest sleep after repeated failures
#define AWAKE_LIMIT_US       30000000ULL  // hard limit for one timer wake
#define AWAKE_LIMIT_RETRY_US 60000000ULL

// WiFi / IP / MQTT / interval / offsets are not set here:
// they are entered through the setup hotspot (see ConfigPortal.h) and stored in flash.

/* END EDIT ITEMS ========================== */

ConfigPortal portal;
EnvSensors   sensors;
WebServer    server(80);
WiFiClient   wifiClient;
PubSubClient mqttClient(wifiClient);
String       mqttClientId;

char          jsonPayload[96] = "{\"temp\":null,\"hum\":null,\"pres\":null}";
bool          haveReading     = false;
bool          publishFailed   = false;
bool          deepSleepMode   = false;
unsigned long nextPublishAt   = 0;
unsigned long lastMqttRetry   = 0;
unsigned long lastWebActivity = 0;
unsigned long ledPulseAt      = 0;

RTC_DATA_ATTR uint16_t failCount = 0;  // survives deep sleep
