// ConfigPortal.h - first-boot hotspot + settings page (ESP32), adapted from P1-ESP-BE
// Same firmware on every device: no credentials in code.
//
//  - No saved config, or WiFi join fails after power-up/reset
//      -> open AP "ESP_SENSOR-XXXXXX" + captive portal
//  - On a deep sleep timer wake the hotspot is never opened (the device just sleeps again)
//  - While awake and connected, the same form is available at http://<device>/config
//  - Press reset twice within 3 s -> hotspot (for D1 boards without a BOOT button)
//  - Or hold GPIO0 low (BOOT button or jumper to GND) for 5 s while awake -> hotspot
//  - Settings are stored in EEPROM (flash), then the device reboots and applies them.
//
// NOTE: the BOOT pin must be HIGH at power-up/reset (low = flash mode). That is why the
// button is only evaluated while the sketch is running (loopButton), not at boot.
#pragma once
#include <Arduino.h>
#include <DNSServer.h>
#include <EEPROM.h>
#include <WebServer.h>
#include <WiFi.h>
#include "esp_system.h"

#define PORTAL_DEFAULT_TOPIC    "ESP_SENSOR/data"
#define PORTAL_DEFAULT_INTERVAL 1       // seconds
#define PORTAL_DEFAULT_PRES_OFF -1.0f   // hPa, correction for newer BMP280
#define WIFI_CACHE_MAX_AGE_S    3600UL  // renew the DHCP lease at least this often
#define DOUBLE_RESET_WINDOW_MS  3000UL  // second reset within this time opens the hotspot

#if defined(CONFIG_IDF_TARGET_ESP32C3) || defined(CONFIG_IDF_TARGET_ESP32C6)
  #define PORTAL_BUTTON_PIN 9
#elif defined(CONFIG_IDF_TARGET_ESP32C5)
  #define PORTAL_BUTTON_PIN 28
#else
  #define PORTAL_BUTTON_PIN 0
#endif

enum PowerMode : uint8_t { POWER_AUTO = 0, POWER_DEEPSLEEP = 1, POWER_CONNECTED = 2 };

struct NetConfig {
  uint32_t magic;
  uint8_t  useDhcp;      // 1 = DHCP, 0 = static
  uint8_t  forcePortal;  // set by loopButton(); cleared on next boot
  char     ssid[33];
  char     pass[65];
  char     server[65];   // MQTT broker hostname or IP
  uint16_t port;         // MQTT port
  char     topic[65];    // MQTT topic
  char     ip[16];
  char     gw[16];
  char     mask[16];
  char     dns[16];
  uint8_t  led;          // 1 = status LED enabled
  char     hostname[33];
  uint32_t interval;     // publish interval (s)
  uint8_t  powerMode;    // PowerMode
  float    tempOffset;   // degC, added to the reading
  float    presOffset;   // hPa, added to the reading
  uint8_t  resetMarker;  // 1 while the double reset window is open
};  // append new fields at the end to keep older saved configs readable

// Last successful connection, kept in RTC memory to rejoin quickly after deep sleep
struct WifiCache {
  bool     valid;
  uint8_t  bssid[6];
  uint8_t  channel;
  uint32_t ip, gw, mask, dns;
  uint32_t ageS;
};
RTC_DATA_ATTR WifiCache wifiCache;

class ConfigPortal {
 public:
  NetConfig cfg;

  // Returns true once connected to the configured WiFi.
  // coldBoot = true : if the portal is needed it blocks until saved (then the device reboots).
  // coldBoot = false: timer wake, only tries to connect.
  bool begin(bool coldBoot, uint8_t buttonPin = PORTAL_BUTTON_PIN) {
    btnPin = buttonPin;
    pinMode(btnPin, INPUT_PULLUP);
    EEPROM.begin(sizeof(NetConfig));
    bool valid = load();

    if (coldBoot && valid && (cfg.forcePortal || doubleReset())) {
      cfg.forcePortal = 0;
      save();
      runPortal();
    }
    if (valid && connectSta(coldBoot)) return true;
    if (coldBoot) runPortal();
    return false;
  }

  // Add /config (form) and /save (POST) to an existing web server, e.g. the main one.
  void registerRoutes(WebServer& ws) {
    ws.on("/config", HTTP_GET, [this, &ws]() { sendConfigPage(ws); });
    ws.on("/save", HTTP_POST, [this, &ws]() { handleSave(ws); });
  }

  // Time of the last settings page request (millis)
  uint32_t activityAt() const { return lastActivity; }

  // Call from loop(): holding the button for holdMs reboots into the portal.
  void loopButton(uint32_t holdMs = 5000) {
    if (digitalRead(btnPin) == LOW) {
      if (!pressed) { pressed = true; pressedAt = millis(); }
      else if (millis() - pressedAt >= holdMs) {
        cfg.forcePortal = 1;
        save();
        ESP.restart();
      }
    } else {
      pressed = false;
    }
  }

  // Call before deep sleep so a cached DHCP lease expires
  void ageWifiCache(uint32_t seconds) {
    if (!wifiCache.valid || !cfg.useDhcp) return;
    wifiCache.ageS += seconds;
    if (wifiCache.ageS >= WIFI_CACHE_MAX_AGE_S) wifiCache.valid = false;
  }

  // "ESP_SENSOR-XXXXXX" - used for AP name and MQTT client id.
  // Uses the last 3 MAC bytes; the first 3 are the manufacturer code, shared between chips.
  String deviceId() {
    char b[24];
    snprintf(b, sizeof(b), "ESP_SENSOR-%06X", (unsigned)((ESP.getEfuseMac() >> 24) & 0xFFFFFF));
    return String(b);
  }

  bool load() {
    EEPROM.get(0, cfg);
    if (cfg.magic != MAGIC) {
      memset(&cfg, 0, sizeof(cfg));
      cfg.useDhcp = 1;
      cfg.port = 1883;
      cfg.led = 1;
      cfg.interval = PORTAL_DEFAULT_INTERVAL;
      cfg.powerMode = POWER_AUTO;
      cfg.presOffset = PORTAL_DEFAULT_PRES_OFF;
      strcpy(cfg.topic, PORTAL_DEFAULT_TOPIC);
      strcpy(cfg.hostname, defaultHost().c_str());
      return false;
    }
    cfg.ssid[32] = cfg.pass[64] = cfg.server[64] = cfg.topic[64] = cfg.hostname[32] = 0;
    cfg.ip[15] = cfg.gw[15] = cfg.mask[15] = cfg.dns[15] = 0;
    if (!cfg.topic[0]) strcpy(cfg.topic, PORTAL_DEFAULT_TOPIC);
    if (!cfg.port) cfg.port = 1883;
    if (cfg.led > 1) cfg.led = 1;
    if (cfg.interval < 1 || cfg.interval > 86400) cfg.interval = PORTAL_DEFAULT_INTERVAL;
    if (cfg.powerMode > POWER_CONNECTED) cfg.powerMode = POWER_AUTO;
    if (!isfinite(cfg.tempOffset)) cfg.tempOffset = 0;
    if (!isfinite(cfg.presOffset)) cfg.presOffset = PORTAL_DEFAULT_PRES_OFF;
    String h(cfg.hostname);
    if (!h.length() || cleanHost(h) != h) strcpy(cfg.hostname, defaultHost().c_str());
    return true;
  }

  void save() {
    cfg.magic = MAGIC;
    EEPROM.put(0, cfg);
    EEPROM.commit();
  }

 private:
  static const uint32_t MAGIC = 0x454E5631;  // "ENV1"
  WebServer web{80};
  DNSServer dns;
  uint8_t  btnPin = 0;
  bool     pressed = false;
  uint32_t pressedAt = 0;
  uint32_t lastActivity = 0;
  bool     inPortal = false;

  String defaultHost() {
    String h = deviceId();
    h.toLowerCase();
    h.replace('_', '-');  // underscore is not allowed in a hostname
    return h;             // e.g. esp-sensor-a1b2c3
  }

  // hostname rules: a-z 0-9 '-', no leading/trailing '-', max 32 chars
  static String cleanHost(String s) {
    s.trim();
    s.toLowerCase();
    String o;
    for (unsigned i = 0; i < s.length() && o.length() < 32; i++) {
      char c = s[i];
      if ((c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '-') o += c;
    }
    while (o.length() && o[0] == '-') o.remove(0, 1);
    while (o.length() && o[o.length() - 1] == '-') o.remove(o.length() - 1);
    return o;
  }

  // True when reset was pressed again while the previous start was still waiting here.
  // Kept in flash, because the reset button also clears RTC memory.
  bool doubleReset() {
    esp_reset_reason_t reason = esp_reset_reason();
    if (reason != ESP_RST_POWERON && reason != ESP_RST_EXT) return false;  // not after OTA, save, crash
    if (cfg.resetMarker == 1) {
      cfg.resetMarker = 0;
      return true;  // caller saves
    }
    cfg.resetMarker = 1;
    save();
    delay(DOUBLE_RESET_WINDOW_MS);
    cfg.resetMarker = 0;
    save();
    return false;
  }

  void startSta() {
    WiFi.persistent(false);       // no flash write on every wake
    WiFi.setHostname(cfg.hostname);  // before mode (older cores) ...
    WiFi.mode(WIFI_STA);
    WiFi.setHostname(cfg.hostname);  // ... and after (newer cores)
  }

  void applyStaticIp() {
    IPAddress ip, gw, mask, d;
    if (ip.fromString(cfg.ip) && gw.fromString(cfg.gw) && mask.fromString(cfg.mask)) {
      if (!d.fromString(cfg.dns)) d = gw;
      WiFi.config(ip, gw, mask, d);
    }
  }

  bool waitForWifi(uint32_t timeoutMs) {
    uint32_t t0 = millis();
    while (WiFi.status() != WL_CONNECTED && millis() - t0 < timeoutMs) delay(10);
    return WiFi.status() == WL_CONNECTED;
  }

  bool connectSta(bool coldBoot) {
    startSta();
    bool resetToDhcp = false;

    // Fast path: same access point, channel and address as last time (no scan, no DHCP)
    if (!coldBoot && wifiCache.valid) {
      if (cfg.useDhcp) {
        WiFi.config(IPAddress(wifiCache.ip), IPAddress(wifiCache.gw),
                    IPAddress(wifiCache.mask), IPAddress(wifiCache.dns));
      } else {
        applyStaticIp();
      }
      WiFi.begin(cfg.ssid, cfg.pass, wifiCache.channel, wifiCache.bssid);
      if (waitForWifi(3000)) return true;

      // stale cache (router changed channel, ...): start over
      wifiCache.valid = false;
      WiFi.disconnect(true);
      delay(50);
      startSta();
      resetToDhcp = cfg.useDhcp;  // drop the cached address again
    }

    if (resetToDhcp) WiFi.config(IPAddress((uint32_t)0), IPAddress((uint32_t)0), IPAddress((uint32_t)0));
    if (!cfg.useDhcp) applyStaticIp();
    WiFi.begin(cfg.ssid, cfg.pass);
    if (!waitForWifi(coldBoot ? 15000 : 10000)) return false;

    memcpy(wifiCache.bssid, WiFi.BSSID(), sizeof(wifiCache.bssid));
    wifiCache.channel = WiFi.channel();
    wifiCache.ip   = (uint32_t)WiFi.localIP();
    wifiCache.gw   = (uint32_t)WiFi.gatewayIP();
    wifiCache.mask = (uint32_t)WiFi.subnetMask();
    wifiCache.dns  = (uint32_t)WiFi.dnsIP();
    wifiCache.ageS = 0;
    wifiCache.valid = true;
    return true;
  }

  static String esc(const char* s) {
    String o;
    for (; *s; s++) {
      switch (*s) {
        case '&': o += F("&amp;"); break;
        case '<': o += F("&lt;"); break;
        case '>': o += F("&gt;"); break;
        case '"': o += F("&quot;"); break;
        default: o += *s;
      }
    }
    return o;
  }

  static String field(const char* label, const char* name, const char* val, const char* extra = "") {
    String s = F("<label>");
    s += label;
    s += F("<input name='");
    s += name;
    s += F("' value=\"");
    s += esc(val);
    s += F("\" ");
    s += extra;
    s += F("></label>");
    return s;
  }

  static String option(int value, const char* text, int current) {
    String s = F("<option value='");
    s += value;
    s += "'";
    if (value == current) s += F(" selected");
    s += ">";
    s += text;
    s += F("</option>");
    return s;
  }

  void sendConfigPage(WebServer& ws) {
    lastActivity = millis();
    String h = F("<!doctype html><html><head><meta charset='utf-8'>"
                 "<meta name='viewport' content='width=device-width,initial-scale=1'>"
                 "<title>ESP_SENSOR settings</title><style>"
                 "body{font-family:sans-serif;max-width:420px;margin:1em auto;padding:0 1em}"
                 "label{display:block;margin:.7em 0}input,select{width:100%;padding:.5em;box-sizing:border-box}"
                 "small{color:#666}button{padding:.7em 1.2em;margin-top:1em}</style></head><body>"
                 "<h2>ESP_SENSOR settings</h2>");
    if (!inPortal) h += F("<p><a href='/'>&larr; Back to readings</a></p>");
    h += F("<form method='POST' action='/save'><h3>Device</h3>");
    h += field("Hostname", "hostname", cfg.hostname, "maxlength='32' pattern='[A-Za-z0-9\\-]+'");
    h += F("<small>Reachable as hostname.local on most networks</small>");
    h += F("<label>Status LED<select name='led'>");
    h += option(1, "On (blink per publish, solid on error)", cfg.led);
    h += option(0, "Off", cfg.led);
    h += F("</select></label><h3>WiFi</h3>");
    h += F("<label>Network (SSID)<input name='ssid' list='nets' maxlength='32' required value=\"");
    h += esc(cfg.ssid);
    h += F("\"></label><datalist id='nets'>");
    int n = WiFi.scanComplete();
    for (int i = 0; i < n; i++) {
      h += F("<option value=\"");
      h += esc(WiFi.SSID(i).c_str());
      h += F("\">");
    }
    h += F("</datalist><label>Password<input name='pass' type='password' maxlength='64' autocomplete='off'>"
           "<small>Leave blank to keep the current password</small></label>");
    h += F("<label>IP mode<select name='dhcp' id='dhcp' onchange='t()'>");
    h += option(1, "Dynamic (DHCP)", cfg.useDhcp);
    h += option(0, "Static", cfg.useDhcp);
    h += F("</select></label><div id='st'>");
    h += field("IP address", "ip", cfg.ip);
    h += field("Gateway", "gw", cfg.gw);
    h += field("Subnet mask", "mask", cfg.mask[0] ? cfg.mask : "255.255.255.0");
    h += field("DNS", "dns", cfg.dns);
    h += F("</div><h3>MQTT</h3>");
    h += field("Server (host or IP)", "server", cfg.server, "maxlength='64' required");
    h += field("Port", "port", String(cfg.port).c_str(), "type='number' min='1' max='65535'");
    h += field("Topic", "topic", cfg.topic, "maxlength='64'");
    h += F("<h3>Measurement</h3>");
    h += field("Publish interval (s)", "interval", String(cfg.interval).c_str(),
               "type='number' min='1' max='86400' required");
    h += F("<label>Power mode<select name='power'>");
    h += option(POWER_AUTO, "Auto (deep sleep from 10 s)", cfg.powerMode);
    h += option(POWER_DEEPSLEEP, "Deep sleep", cfg.powerMode);
    h += option(POWER_CONNECTED, "Stay connected", cfg.powerMode);
    h += F("</select></label><small>With deep sleep, intervals of a few seconds may not be met. "
           "This page is then only reachable for 2 minutes after a reset.</small>");
    h += field("Temperature offset (&deg;C, added)", "toff", String(cfg.tempOffset, 2).c_str(),
               "inputmode='decimal'");
    h += field("Pressure offset (hPa, added)", "poff", String(cfg.presOffset, 2).c_str(),
               "inputmode='decimal'");
    h += F("<button type='submit'>Save &amp; reboot</button></form>"
           "<script>function t(){document.getElementById('st').style.display="
           "document.getElementById('dhcp').value=='1'?'none':'block'}t()</script>"
           "</body></html>");
    ws.send(200, "text/html", h);
  }

  static void copy(char* dst, size_t sz, const String& v) {
    strncpy(dst, v.c_str(), sz - 1);
    dst[sz - 1] = 0;
  }

  static float toNumber(String s) {
    s.replace(',', '.');  // accept a decimal comma
    return s.toFloat();
  }

  void handleSave(WebServer& ws) {
    lastActivity = millis();
    String ssid = ws.arg("ssid");
    String server = ws.arg("server");
    ssid.trim();
    server.trim();
    if (!ssid.length() || !server.length()) {
      ws.send(400, "text/plain", "SSID and server are required");
      return;
    }
    bool dhcp = ws.arg("dhcp") != "0";
    if (!dhcp) {
      IPAddress t;
      if (!t.fromString(ws.arg("ip")) || !t.fromString(ws.arg("gw")) || !t.fromString(ws.arg("mask"))) {
        ws.send(400, "text/plain", "Invalid static IP, gateway or mask");
        return;
      }
    }
    // keep the old password if the field is left blank and the SSID is unchanged
    String np = ws.arg("pass");
    if (np.length() || ssid != String(cfg.ssid)) copy(cfg.pass, sizeof(cfg.pass), np);
    copy(cfg.ssid, sizeof(cfg.ssid), ssid);
    copy(cfg.server, sizeof(cfg.server), server);
    long p = ws.arg("port").toInt();
    cfg.port = (p >= 1 && p <= 65535) ? (uint16_t)p : 1883;
    String topic = ws.arg("topic");
    topic.trim();
    copy(cfg.topic, sizeof(cfg.topic), topic.length() ? topic : String(PORTAL_DEFAULT_TOPIC));
    String host = cleanHost(ws.arg("hostname"));
    copy(cfg.hostname, sizeof(cfg.hostname), host.length() ? host : defaultHost());
    cfg.useDhcp = dhcp;
    cfg.led = ws.arg("led") != "0";
    copy(cfg.ip, sizeof(cfg.ip), ws.arg("ip"));
    copy(cfg.gw, sizeof(cfg.gw), ws.arg("gw"));
    copy(cfg.mask, sizeof(cfg.mask), ws.arg("mask"));
    copy(cfg.dns, sizeof(cfg.dns), ws.arg("dns"));
    long iv = ws.arg("interval").toInt();
    cfg.interval = (iv >= 1 && iv <= 86400) ? (uint32_t)iv : PORTAL_DEFAULT_INTERVAL;
    long pm = ws.arg("power").toInt();
    cfg.powerMode = (pm >= POWER_AUTO && pm <= POWER_CONNECTED) ? (uint8_t)pm : (uint8_t)POWER_AUTO;
    cfg.tempOffset = toNumber(ws.arg("toff"));
    cfg.presOffset = toNumber(ws.arg("poff"));
    cfg.forcePortal = 0;
    save();
    wifiCache.valid = false;

    String r = F("<meta name='viewport' content='width=device-width,initial-scale=1'>"
                 "<h3>Saved.</h3><p>The device is rebooting and will join your network. "
                 "Open it again in about 20 seconds at <b>http://");
    r += esc(cfg.hostname);
    r += F(".local/</b>");
    if (!cfg.useDhcp) {
      r += F(" or <b>http://");
      r += esc(cfg.ip);
      r += F("/</b>");
    }
    r += F(".</p>");
    ws.send(200, "text/html", r);
    delay(1500);
    ESP.restart();
  }

  void runPortal() {
    inPortal = true;
    WiFi.persistent(false);
    WiFi.mode(WIFI_AP_STA);   // STA side is needed for scanning
    WiFi.disconnect();        // stop connection attempts, they block the scan
    WiFi.scanNetworks(true);  // async
    WiFi.softAP(deviceId().c_str());  // open AP; pass a 2nd arg (min 8 chars) for a password

    dns.start(53, "*", WiFi.softAPIP());  // captive portal: every name resolves to us
    web.on("/", [this]() { sendConfigPage(web); });
    registerRoutes(web);
    web.onNotFound([this]() {  // phones probe random URLs; send them to the form
      web.sendHeader("Location", String("http://") + WiFi.softAPIP().toString() + "/", true);
      web.send(302, "text/plain", "");
    });
    web.begin();

    const uint32_t IDLE_TIMEOUT = 5UL * 60UL * 1000UL;
    bool hadConfig = (cfg.ssid[0] != 0);
    lastActivity = millis();
    for (;;) {
      dns.processNextRequest();
      web.handleClient();
      delay(2);
      if (WiFi.softAPgetStationNum() > 0) lastActivity = millis();  // someone is connected
      // If a config exists (router was just offline) retry it after 5 idle minutes
      if (hadConfig && millis() - lastActivity > IDLE_TIMEOUT) ESP.restart();
    }
  }
};
