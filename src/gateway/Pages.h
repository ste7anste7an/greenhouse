#pragma once

#include <WebServer.h>

constexpr uint8_t MaxTemperatureLedBrightness = 100;
constexpr uint16_t MaxTemperatureLedPeriod = 3600;

struct TemperatureLedSettings {
  uint32_t color = 0xff0000;
  uint16_t periodSeconds = 10;
  uint8_t brightness = 10;
  uint8_t enabled = true;
};

void sendDashboard(WebServer& web);

String settingsPage(const String& csrf, const char* ssid, bool wifiPasswordSaved,
                    const char* pushToken, const char* pushUser, int16_t lowerLimit, int16_t upperLimit,
                    bool lowerAlert, bool upperAlert, bool offlineAlert, const String& pushStatus,
                    uint16_t interval, bool paired,
                    const char* pairingStatus, const TemperatureLedSettings* temperatureLed = nullptr,
                    const String& bluetooth = String());
