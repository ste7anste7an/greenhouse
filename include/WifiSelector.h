#pragma once

#include <Arduino.h>

class WebServer;

namespace gh {

constexpr uint32_t TtgoLoraWifiConnectTimeoutMs = 30000;

void connectToStrongestWifi(const char* ssid, const char* password);
void appendWifiSettings(String& page, const __FlashStringHelper* action, const String& csrf,
                        const char* ssid, bool wifiPasswordSaved);
void startWifiScan(WebServer& web);
void sendWifiScan(WebServer& web);
void serviceWifiScan();
bool wifiScanInProgress();

}  // namespace gh
