/* ESP_SENSOR - ESP32 D1: AHTx0 (temperature, humidity) + BMP280 (temperature, pressure)
   Publishes a single retained JSON payload, default topic ESP_SENSOR/data:
       {"temp":21.34,"hum":45.2,"pres":1013.25}
   All settings (WiFi, IP, MQTT, interval, power mode, offsets) are entered through
   the setup hotspot or http://<hostname>.local/config - see ConfigPortal.h.

   Power modes:
   - Stay connected : WiFi stays up in modem sleep, publishes every <interval> seconds.
   - Deep sleep     : wake -> measure -> publish -> sleep. After power-up or reset the device
                      first stays awake for 2 minutes (settings page + OTA).
   - Auto           : deep sleep if the interval is 10 s or more, otherwise stay connected. */

#include "commons.h"
#include "html_index.h"

// ─── Setup ────────────────────────────────────────────────────────────────────

void setup() {
  const bool timerWake = (esp_sleep_get_wakeup_cause() == ESP_SLEEP_WAKEUP_TIMER);

  setCpuFrequencyMhz(80);  // lowest clock that supports WiFi: less power and self-heating
  Serial.begin(115200);    // no "while (!Serial)": that hangs native-USB boards without a PC
  pinMode(LED_PIN, OUTPUT);
  digitalWrite(LED_PIN, LED_OFF);

  if (timerWake) {
    startAwakeLimit();
    deepSleepCycle();  // does not return
  }

  // Power-up or reset: opens the hotspot if there is no config or WiFi cannot be joined
  portal.begin(true);
  deepSleepMode = useDeepSleep();

  Serial.print("Hostname: ");
  Serial.println(portal.cfg.hostname);
  Serial.print("Wi-Fi connected! IP: ");
  Serial.println(WiFi.localIP());

  if (!sensors.begin(!deepSleepMode)) Serial.println("Sensor missing, check wiring!");

  setupOTA();  // also starts mDNS (<hostname>.local)
  setupMQTT();
  setupWebServer();

  lastWebActivity = millis();
  nextPublishAt = millis();
  Serial.println(deepSleepMode ? "Maintenance window open, deep sleep follows."
                               : "Setup complete, staying connected.");
}

bool useDeepSleep() {
  switch (portal.cfg.powerMode) {
    case POWER_DEEPSLEEP: return true;
    case POWER_CONNECTED: return false;
    default:              return portal.cfg.interval >= AUTO_SLEEP_FROM_S;
  }
}

// ─── Deep sleep ───────────────────────────────────────────────────────────────

// One complete timer-wake cycle: measure, join WiFi, publish, sleep again.
void deepSleepCycle() {
  if (!portal.begin(false)) {  // never opens the hotspot on a timer wake (battery)
    goToSleep(false);
  }
  if (sensors.begin(false)) takeReading();

  setupMQTT();
  bool ok = haveReading && mqttConnect() && publishReading();
  if (ok) {
    if (portal.cfg.led) blinkOnce();
    mqttClient.disconnect();
    delay(TX_DRAIN_MS);  // give the TCP stack time to send before the radio goes off
  }
  goToSleep(ok);
}

// Sleeps for the rest of the interval. After repeated failures it backs off to save power.
void goToSleep(bool success) {
  if (success) failCount = 0;
  else if (failCount < 1000) failCount++;

  uint64_t periodUs = (uint64_t)portal.cfg.interval * 1000000ULL;
  if (failCount > 3) {
    uint32_t backoffS = failCount * 10U;
    if (backoffS > MAX_BACKOFF_S) backoffS = MAX_BACKOFF_S;
    if (backoffS * 1000000ULL > periodUs) periodUs = backoffS * 1000000ULL;
  }

  uint64_t awakeUs = esp_timer_get_time();
  uint64_t sleepUs = periodUs > awakeUs + MIN_SLEEP_US ? periodUs - awakeUs : MIN_SLEEP_US;
  portal.ageWifiCache((uint32_t)((awakeUs + sleepUs) / 1000000ULL) + 1);

  Serial.printf("Awake %lu ms, sleeping %lu ms\n",
                (unsigned long)(awakeUs / 1000), (unsigned long)(sleepUs / 1000));
  Serial.flush();
  esp_sleep_enable_timer_wakeup(sleepUs);
  esp_deep_sleep_start();
}

// Safety net: a hanging sensor or network call must never keep a timer wake alive
void startAwakeLimit() {
  esp_timer_create_args_t args = {};
  args.callback = [](void*) {
    esp_sleep_enable_timer_wakeup(AWAKE_LIMIT_RETRY_US);
    esp_deep_sleep_start();
  };
  args.name = "awake_limit";
  esp_timer_handle_t timer;
  if (esp_timer_create(&args, &timer) == ESP_OK) esp_timer_start_once(timer, AWAKE_LIMIT_US);
}

// ─── OTA ──────────────────────────────────────────────────────────────────────

void setupOTA() {
  ArduinoOTA.setHostname(portal.cfg.hostname);
  ArduinoOTA.onStart([]() {
    Serial.println(ArduinoOTA.getCommand() == U_FLASH ? "Start updating sketch"
                                                      : "Start updating filesystem");
  });
  ArduinoOTA.onEnd([]() { Serial.println("\nEnd"); });
  ArduinoOTA.onProgress([](unsigned int progress, unsigned int total) {
    Serial.printf("Progress: %u%%\r", progress / (total / 100));
  });
  ArduinoOTA.onError([](ota_error_t error) {
    Serial.printf("OTA error[%u]\n", error);
    lastWebActivity = millis();  // keep the window open for another attempt
  });
  ArduinoOTA.begin();
  MDNS.addService("http", "tcp", 80);
}

// ─── MQTT ─────────────────────────────────────────────────────────────────────

void setupMQTT() {
  mqttClientId = portal.deviceId();  // unique per chip
  mqttClient.setServer(portal.cfg.server, portal.cfg.port);
  mqttClient.setSocketTimeout(3);    // seconds
}

bool mqttConnect() {
  if (mqttClient.connected()) return true;
  Serial.print("Connecting to MQTT...");
  // swap for: mqttClient.connect(id, user, pass)  if auth needed
  bool ok = mqttClient.connect(mqttClientId.c_str());
  if (ok) {
    Serial.println(" connected!");
  } else {
    Serial.print(" failed, rc=");
    Serial.println(mqttClient.state());
  }
  return ok;
}

// Non-blocking retry for the connected mode
void mqttMaintain() {
  if (mqttClient.connected() || WiFi.status() != WL_CONNECTED) return;
  if (lastMqttRetry && millis() - lastMqttRetry < MQTT_RETRY_INTERVAL) return;
  lastMqttRetry = millis();
  mqttConnect();
}

// ─── Measure and publish ──────────────────────────────────────────────────────

void appendValue(char* out, size_t size, const char* key, float value, int decimals) {
  size_t used = strlen(out);
  const char* sep = used > 1 ? "," : "";
  if (isnan(value)) snprintf(out + used, size - used, "%s\"%s\":null", sep, key);
  else              snprintf(out + used, size - used, "%s\"%s\":%.*f", sep, key, decimals, value);
}

// Reads the sensors and rebuilds jsonPayload. Missing values are sent as null.
void takeReading() {
  EnvReading r = sensors.read();
  r.temperature += portal.cfg.tempOffset;  // NAN stays NAN
  r.pressure    += portal.cfg.presOffset;

  haveReading = !(isnan(r.temperature) && isnan(r.humidity) && isnan(r.pressure));

  strcpy(jsonPayload, "{");
  appendValue(jsonPayload, sizeof(jsonPayload), "temp", r.temperature, 2);
  appendValue(jsonPayload, sizeof(jsonPayload), "hum",  r.humidity,    1);
  appendValue(jsonPayload, sizeof(jsonPayload), "pres", r.pressure,    2);
  strlcat(jsonPayload, "}", sizeof(jsonPayload));
  Serial.println(jsonPayload);
}

bool publishReading() {
  bool ok = mqttClient.publish(portal.cfg.topic, jsonPayload, true);  // retain=true
  Serial.println(ok ? "MQTT publish OK" : "MQTT publish FAILED");
  return ok;
}

// ─── Web server ───────────────────────────────────────────────────────────────

void setupWebServer() {
  server.on("/", []() {
    lastWebActivity = millis();
    server.send_P(200, "text/html", MAIN_page);
  });
  server.on("/data", []() {
    lastWebActivity = millis();
    server.send(200, "application/json", jsonPayload);
  });
  portal.registerRoutes(server);  // adds /config (settings form) and /save
  server.onNotFound([]() { server.send(404, "text/plain", "Not found"); });
  server.begin();
  Serial.println("Web server started!");
}

// ─── Status LED ───────────────────────────────────────────────────────────────

void blinkOnce() {
  digitalWrite(LED_PIN, LED_ON);
  delay(LED_BLINK_MS);
  digitalWrite(LED_PIN, LED_OFF);
}

// Error (no WiFi, MQTT, publish or sensor) -> solid on, otherwise a short blink per publish.
// If the LED is disabled in the settings it stays off.
void ledService() {
  bool error = WiFi.status() != WL_CONNECTED || !mqttClient.connected() || publishFailed || !haveReading;
  bool pulse = ledPulseAt && millis() - ledPulseAt < LED_BLINK_MS;
  digitalWrite(LED_PIN, portal.cfg.led && (error || pulse) ? LED_ON : LED_OFF);
}

// ─── Main loop ────────────────────────────────────────────────────────────────
// Used in connected mode, and during the maintenance window in deep sleep mode.

void loop() {
  ArduinoOTA.handle();
  server.handleClient();
  mqttMaintain();
  mqttClient.loop();
  portal.loopButton();  // hold GPIO0 low for 5 s -> reboot into the setup hotspot

  // WiFi watchdog: after 10 min offline, reboot (ends up in the hotspot if the network is gone)
  static unsigned long wifiDownSince = 0;
  if (WiFi.status() != WL_CONNECTED) {
    if (!wifiDownSince) wifiDownSince = millis();
    else if (millis() - wifiDownSince > WIFI_WATCHDOG_MS) ESP.restart();
  } else {
    wifiDownSince = 0;
  }

  // Fixed publish cadence without drift
  if ((long)(millis() - nextPublishAt) >= 0) {
    const unsigned long periodMs = portal.cfg.interval * 1000UL;
    nextPublishAt += periodMs;
    if ((long)(millis() - nextPublishAt) >= 0) nextPublishAt = millis() + periodMs;  // fell behind

    takeReading();
    if (haveReading && mqttClient.connected()) {
      publishFailed = !publishReading();
      if (!publishFailed) ledPulseAt = millis();
    }
  }

  ledService();

  // every web request, including the settings page, extends the maintenance window
  const unsigned long lastUse = lastWebActivity > portal.activityAt() ? lastWebActivity : portal.activityAt();
  if (deepSleepMode && millis() - lastUse > MAINTENANCE_MS) {
    Serial.println("Maintenance window closed.");
    mqttClient.disconnect();
    delay(TX_DRAIN_MS);
    digitalWrite(LED_PIN, LED_OFF);
    goToSleep(true);
  }

  delay(5);  // lets the idle task run, so the CPU is not spinning
}
