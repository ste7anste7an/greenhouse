#include "SetupWifi.h"

#include <WebServer.h>
#include <Preferences.h>
#include <esp_random.h>

namespace {

constexpr char SetupPrefix[] = "Greenhouse-";
constexpr char SetupPasswordKey[] = "setupApKey";
char gatewayPassword[17]{};

}  // namespace

void gh::beginGatewaySetupPassword(Preferences& settings, bool storageReady) {
  if (*gatewayPassword) return;
  if (storageReady &&
      settings.getString(SetupPasswordKey, gatewayPassword, sizeof(gatewayPassword)) == sizeof(gatewayPassword) &&
      strlen(gatewayPassword) == sizeof(gatewayPassword) - 1 &&
      strspn(gatewayPassword, "0123456789abcdef") == sizeof(gatewayPassword) - 1) return;
  uint8_t bytes[8];
  // Both callers start the Wi-Fi radio before generating the credential.
  esp_fill_random(bytes, sizeof(bytes));
  for (size_t i = 0; i < sizeof(bytes); ++i) {
    snprintf(gatewayPassword + 2 * i, 3, "%02x", static_cast<unsigned>(bytes[i]));
  }
  if (storageReady && settings.putString(SetupPasswordKey, gatewayPassword) != sizeof(gatewayPassword) - 1) {
    Serial.println("Could not save this device's setup Wi-Fi password.");
  }
}

const char* gh::gatewaySetupPassword() { return gatewayPassword; }

void gh::printGatewaySetupPassword() {
  if (*gatewayPassword) Serial.printf("Setup Wi-Fi password: %s\r\n", gatewayPassword);
  else Serial.println("Enable the gateway's Wi-Fi to initialise its setup password.");
}

bool gh::validSetupWifiPassword(const char* password) {
  const size_t length = strlen(password);
  if (length < SetupWifiMinPasswordLength || length > SetupWifiMaxPasswordLength) {
    return false;
  }
  for (size_t index = 0; index < length; ++index) {
    if (password[index] < ' ' || password[index] > '~') {
      return false;
    }
  }
  return true;
}

bool gh::validSetupWifi(const SetupWifi& wifi) {
  constexpr char Hex[] = "0123456789abcdefABCDEF";
  return wifi.ssid[sizeof(wifi.ssid) - 1] == '\0' &&
         wifi.key[sizeof(wifi.key) - 1] == '\0' &&
         strncmp(wifi.ssid, SetupPrefix, sizeof(SetupPrefix) - 1) == 0 &&
         strspn(wifi.ssid + sizeof(SetupPrefix) - 1, Hex) == 6 &&
         validSetupWifiPassword(wifi.key);
}

String gh::setupNetworkName(const char* installationName, SetupTarget target) {
  String name = SetupPrefix;
  name += target == SetupTarget::Proxy ? F("Proxy-") : F("Sensor-");
  name += installationName + sizeof(SetupPrefix) - 1;
  return name;
}

String gh::setupWifiQr(const SetupWifi& wifi, SetupTarget target) {
  if (!validSetupWifi(wifi)) {
    return "";
  }
  return setupWifiQr(setupNetworkName(wifi.ssid, target).c_str(), wifi.key);
}

String gh::setupWifiQr(const char* ssid, const char* password) {
  auto appendField = [](String& qr, const char* value) {
    for (const char* character = value; *character; ++character) {
      if (strchr("\\;,:\"", *character)) qr += '\\';
      qr += *character;
    }
  };
  String qr = F("WIFI:T:WPA;S:");
  appendField(qr, ssid);
  qr += F(";P:");
  appendField(qr, password);
  qr += F(";;");
  return qr;
}

void gh::sendSetupHome(WebServer& web, const char* title) {
  const String host = web.hostHeader();
  if (!host.isEmpty() && host != "192.168.4.1" && host != "192.168.4.1:80") {
    redirectToSetup(web);
    return;
  }
  String page = F("<!doctype html><html lang=\"en\"><meta charset=\"utf-8\">"
                  "<meta name=\"viewport\" content=\"width=device-width, initial-scale=1\">"
                  "<title>Greenhouse setup</title><style>"
                  "body{font:18px system-ui;margin:2rem auto;padding:0 1rem;max-width:28rem}"
                  "a{display:inline-block;padding:.65rem .85rem;background:#165b41;color:#fff;border-radius:.35rem}"
                  "</style><h1>");
  page += title;
  page += F("</h1><a href=\"/settings\">Open settings</a></html>");
  web.sendHeader("Cache-Control", "no-store");
  web.send(200, "text/html; charset=utf-8", page);
}

void gh::redirectToSetup(WebServer& web, const char* url) {
  web.sendHeader("Cache-Control", "no-store");
  web.sendHeader("Location", url);
  web.send(302);
}
