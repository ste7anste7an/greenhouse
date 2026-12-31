#pragma once

#include <Arduino.h>

class WebServer;
class Preferences;

namespace gh {

constexpr size_t SetupWifiMinPasswordLength = 8;
constexpr size_t SetupWifiMaxPasswordLength = 32;
constexpr char DefaultSetupWifiPassword[] = "admin123";
constexpr char SetupUrl[] = "http://192.168.4.1/";
constexpr char SetupSettingsUrl[] = "http://192.168.4.1/settings";

struct SetupWifi {
  char ssid[18];  // Stored installation name, Greenhouse- plus six hex digits
  char key[SetupWifiMaxPasswordLength + 1];
};

enum class SetupTarget { Proxy, Sensor };

bool validSetupWifiPassword(const char* password);
bool validSetupWifi(const SetupWifi& wifi);
void beginGatewaySetupPassword(Preferences& settings, bool storageReady);
const char* gatewaySetupPassword();
void printGatewaySetupPassword();
String setupNetworkName(const char* installationName, SetupTarget target);
String setupWifiQr(const char* ssid, const char* password);
String setupWifiQr(const SetupWifi& wifi, SetupTarget target);
void sendSetupHome(WebServer& web, const char* title);
void redirectToSetup(WebServer& web, const char* url = SetupUrl);

}  // namespace gh
