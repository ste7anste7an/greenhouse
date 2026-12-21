#include "SetupPortal.h"
#include "PairingSetup.h"
#include "WebLogin.h"

#include <DNSServer.h>
#include <WebServer.h>
#include <WiFi.h>
#include <mbedtls/platform_util.h>

namespace {

constexpr uint32_t SetupWindow = 5 * 60 * 1000;
constexpr char Realm[] = "Greenhouse sensor";

String setupForm(const String& csrf, uint16_t interval, bool paired, bool retry) {
  String page;
  page.reserve(1800);
  page += F("<!doctype html><html lang=\"en\"><meta charset=\"utf-8\">"
            "<meta name=\"viewport\" content=\"width=device-width, initial-scale=1\">"
            "<title>Greenhouse sensor setup</title><style>"
            "body{font:18px system-ui;margin:1.5rem auto;padding:0 1rem;max-width:28rem}"
            "label,input{display:block;margin:.6rem 0}input{width:100%;padding:.55rem;box-sizing:border-box}"
            "button{font:inherit;padding:.45rem .8rem}</style>"
            "<h1>Greenhouse sensor</h1><p>Start pairing on the proxy, then enter the same password here.</p>");
  if (retry) {
    page += F("<p role=\"alert\">Pairing failed. Check the password and the pairing window on the proxy.</p>");
  }
  page += F("<form method=\"post\" action=\"/save\"><input type=\"hidden\" name=\"csrf\" value=\"");
  page += csrf;
  page += F("\"><label for=\"password\">Pairing password</label>"
            "<input id=\"password\" name=\"password\" type=\"password\" autocomplete=\"new-password\" "
            "minlength=\"6\" maxlength=\"64\" pattern=\"[ -~]{6,64}\" title=\"6 to 64 printable characters\"");
  page += paired ? F(" placeholder=\"Leave blank to keep current pairing\"") : F(" required");
  page += F("><label for=\"interval\">Interval if gateway is unavailable (seconds)</label>"
            "<input id=\"interval\" name=\"interval\" type=\"number\" min=\"10\" max=\"3600\" required value=\"");
  page += String(interval);
  page += F("\"><button>Save and start measuring</button></form><section><h2>Login</h2>"
            "<p>Use 8 to 64 printable characters. Enter <code>admin</code> to restore the initial login.</p>");
  page += gh::passwordForm("/password", csrf);
  page += F("</section></html>");
  return page;
}

}  // namespace

void runSensorSetup(RadioSettings& settings, SecureRadio& radio, uint8_t& channel, SetupStatus status) {
  const auto& shared = settings.setupWifi();
  const bool useShared = gh::validSetupWifi(shared);
  const String password = settings.setupPassword();
  uint8_t mac[6]{};
  esp_read_mac(mac, ESP_MAC_WIFI_STA);
  char ssid[32];
  if (useShared) {
    const String network = gh::setupNetworkName(shared.ssid, gh::SetupTarget::Sensor);
    strlcpy(ssid, network.c_str(), sizeof(ssid));
  } else {
    snprintf(ssid, sizeof(ssid), "Greenhouse-Sensor-%02X%02X%02X", mac[3], mac[4], mac[5]);
  }
  WiFi.persistent(false);
  String csrf;
  bool saved = false;
  bool retry = false;
  String webPassword = settings.webPassword();
  char code[MaxPairingCodeLength + 1]{};
  WebServer server(80);
  DNSServer dns;
  server.on("/", HTTP_GET, [&] {
    gh::sendSetupHome(server, "Greenhouse sensor setup");
  });
  server.on("/settings", HTTP_GET, [&] {
    if (gh::authorizeWeb(server, Realm, webPassword.c_str())) {
      server.send(200, "text/html; charset=utf-8",
                  setupForm(csrf, settings.interval(), settings.paired() || settings.stagedPairing(), retry));
    }
  });
  server.on("/save", HTTP_POST, [&] {
    if (!gh::authorizeWeb(server, Realm, webPassword.c_str(), &csrf)) {
      return;
    }
    const String key = server.arg("password");
    const String interval = server.arg("interval");
    uint16_t seconds;
    if ((key.isEmpty() && !settings.paired() && !settings.stagedPairing()) ||
        (!key.isEmpty() && (key.length() != strlen(key.c_str()) || !RadioSettings::validPairingCode(key.c_str()))) ||
        !RadioSettings::parseInterval(interval.c_str(), seconds)) {
      server.send(400, "text/plain", "Enter 6 to 64 printable characters and an interval from 10 to 3600 seconds.");
      return;
    }
    if (!settings.setInterval(seconds)) {
      server.send(500, "text/plain", "Could not save sensor settings to flash.");
      return;
    }
    strlcpy(code, key.c_str(), sizeof(code));
    server.send(200, "text/plain", key.isEmpty()
        ? "Saved. The sensor will close setup Wi-Fi and start measuring."
        : "Pairing started. Check Sensor pairing on the proxy. If pairing fails, reconnect to setup Wi-Fi and retry.");
    saved = true;
  });
  server.on("/password", HTTP_POST, [&] {
    if (!gh::authorizeWeb(server, Realm, webPassword.c_str(), &csrf)) {
      return;
    }
    const String password = server.arg("newPassword");
    if (!gh::validWebPassword(password)) {
      server.send(400, "text/plain", "Use 8 to 64 printable characters, or admin to restore the initial login.");
      return;
    }
    if (!settings.setWebPassword(password)) {
      server.send(500, "text/plain", "Could not save the login password.");
      return;
    }
    webPassword = password;
    gh::sendPasswordSaved(server, "/settings");
  });
  server.onNotFound([&] {
    if (server.method() == HTTP_GET || server.method() == HTTP_HEAD) {
      gh::redirectToSetup(server);
    } else {
      server.send(404, "text/plain", "Page not found.");
    }
  });

  const uint32_t started = millis();
  while (millis() - started < SetupWindow) {
    if (!WiFi.mode(WIFI_AP) || !WiFi.softAP(ssid, password.c_str(), 1, false, 1)) {
      WiFi.mode(WIFI_OFF);
      Serial.println("Could not start sensor setup Wi-Fi");
      return;
    }
    const IPAddress address = WiFi.softAPIP();
    Serial.printf("Sensor setup Wi-Fi: %s http://%s/\n", ssid, address.toString().c_str());
    if (status) {
      status(ssid, address, password == gh::DefaultSetupWifiPassword);
    }
    char token[33]{};
    uint8_t random[16];
    esp_fill_random(random, sizeof(random));
    for (size_t index = 0; index < sizeof(random); ++index) {
      snprintf(token + index * 2, 3, "%02x", random[index]);
    }
    csrf = token;
    saved = false;
    dns.setTTL(0);
    dns.start(53, "*", address);
    server.begin();
    while (!saved && millis() - started < SetupWindow) {
      dns.processNextRequest();
      server.handleClient();
      delay(3);
    }
    if (saved) {
      delay(400);
    }
    server.stop();
    dns.stop();
    WiFi.softAPdisconnect(true);
    WiFi.mode(WIFI_OFF);
    if (!code[0]) {
      break;
    }
    const uint8_t pairedChannel = pairSensor(radio, settings, code, channel);
    mbedtls_platform_zeroize(code, sizeof(code));
    if (pairedChannel) {
      channel = pairedChannel;
      break;
    }
    retry = true;
  }
}
