// Sensors.h - AHTx0 + BMP280 on I2C
#pragma once
#include <Adafruit_AHTX0.h>
#include <Adafruit_BMP280.h>
#include <Arduino.h>
#include <Wire.h>

struct EnvReading {
  float temperature;  // degC, average of both sensors (NAN = unavailable)
  float humidity;     // %RH
  float pressure;     // hPa
};

class EnvSensors {
 public:
  // filtered = true : sensor stays powered and is read continuously -> IIR filter on
  // filtered = false: single shot after deep sleep -> no filter (it would have no history)
  // Returns true if at least one sensor answers.
  bool begin(bool filtered) {
    useFilter = filtered;
    Wire.begin();  // ESP32 D1: SDA = GPIO21, SCL = GPIO22
    startBmp();
    startAht();
    return bmpOk || ahtOk;
  }

  EnvReading read() {
    // retry a sensor that was missing earlier
    if (!bmpOk) startBmp();
    if (!ahtOk) startAht();

    EnvReading r = {NAN, NAN, NAN};
    float tBmp = NAN, tAht = NAN;

    if (bmpOk) {
      if (bmp.takeForcedMeasurement()) {
        float t = bmp.readTemperature();
        float p = bmp.readPressure() / 100.0f;
        if (p > 300.0f && p < 1100.0f) {  // BMP280 measuring range
          tBmp = t;
          r.pressure = p;
        } else {
          bmpOk = false;
        }
      } else {
        bmpOk = false;
      }
    }

    if (ahtOk) {
      // check presence first: the library waits forever on a sensor that stopped answering
      sensors_event_t hum, temp;
      if (present(AHTX0_I2CADDR_DEFAULT) && aht.getEvent(&hum, &temp)) {
        tAht = temp.temperature;
        r.humidity = hum.relative_humidity;
      } else {
        ahtOk = false;
      }
    }

    if (!isnan(tBmp) && !isnan(tAht)) r.temperature = (tBmp + tAht) / 2.0f;
    else if (!isnan(tBmp))            r.temperature = tBmp;
    else                              r.temperature = tAht;
    return r;
  }

 private:
  Adafruit_AHTX0  aht;
  Adafruit_BMP280 bmp;
  bool ahtOk = false;
  bool bmpOk = false;
  bool useFilter = false;

  static bool present(uint8_t address) {
    Wire.beginTransmission(address);
    return Wire.endTransmission() == 0;
  }

  void startBmp() {
    // both addresses are tried, no need to edit the library header
    bmpOk = bmp.begin(0x76) || bmp.begin(0x77);
    if (!bmpOk) {
      Serial.println(F("Could not find BMP280!"));
      return;
    }
    bmp.setSampling(Adafruit_BMP280::MODE_FORCED,   /* one measurement on request */
                    Adafruit_BMP280::SAMPLING_X2,   /* Temp. oversampling */
                    Adafruit_BMP280::SAMPLING_X16,  /* Pressure oversampling */
                    useFilter ? Adafruit_BMP280::FILTER_X16 : Adafruit_BMP280::FILTER_OFF,
                    Adafruit_BMP280::STANDBY_MS_1);
  }

  void startAht() {
    ahtOk = present(AHTX0_I2CADDR_DEFAULT) && aht.begin();
    if (!ahtOk) Serial.println(F("Could not find AHTxx!"));
  }
};
