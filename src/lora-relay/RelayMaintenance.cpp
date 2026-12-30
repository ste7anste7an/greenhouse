#ifdef GREENHOUSE_RELAY_MAINTENANCE

#include "RelayMaintenance.h"
#include "BleThermometers.h"
#if __has_include("Esp32RelayWifi.local.h")
#include "Esp32RelayWifi.local.h"
#else
static constexpr char Esp32WifiSsid[] = "";
static constexpr char Esp32WifiPassword[] = "";
#endif
#include "FirmwareUpdate.h"
#include "GreenhouseWeb.h"
#include "RelayHeaters.h"
#include "RemoteTunnel.h"
#include "SetupWifi.h"
#include "WifiSelector.h"
#if defined(GREENHOUSE_UNIT_C6L)
#include "UnitC6lRelayDisplay.h"
#elif defined(GREENHOUSE_T190_RELAY)
#include "T190Board.h"
#endif

#include <DNSServer.h>

#include <WiFi.h>
#include <atomic>
#include <esp_system.h>
#include <mbedtls/platform_util.h>

namespace {

#ifdef GREENHOUSE_T190_RELAY
constexpr uint8_t MaintenanceButton = gh::t190::WifiButton;
constexpr uint32_t WifiDiagnosticsMs = 12000;
uint32_t wifiDiagnosticsStartedAt;
bool wifiDiagnosticsShown;
std::atomic<unsigned> wifiDisconnectReason{0};
#elif !defined(GREENHOUSE_UNIT_C6L)
constexpr uint8_t MaintenanceButton = LEFT_BUTTON;  // S1 / GPIO0
#endif
constexpr uint32_t HoldMs = 5000;
constexpr uint32_t WifiRetryMs = 60000;
constexpr char WifiConfigKey[] = "wifiConfig";
struct RelayWifiConfig {
  char ssid[33];
  char password[64];
};
constexpr uint32_t ResumeMarker = 0x47525746;
RTC_NOINIT_ATTR uint32_t resumeMarker;
std::atomic<bool> wifiRequested{false};
std::atomic<bool> wifiEnabled{false};
std::atomic<bool> webStopPending{false};
std::atomic<uint32_t> webStopAt{0};
WebServer web(80);
DNSServer setupDns;
RelayWifiConfig wifiConfig{};
char setupName[25]{};
std::atomic<bool> setupRunning{false};
bool wifiSettingsReady;
bool wifiConfigChanged;
uint32_t wifiConfigChangedAt;
Preferences otaSettings;
std::atomic<bool> otaPasswordRequested{false};
String csrf;
portMUX_TYPE snapshotLock = portMUX_INITIALIZER_UNLOCKED;
gh::RelayMaintenanceStatus snapshot{0, 0, 0, 0, 0, gh::InvalidTemperature, gh::InvalidHumidity, 0, 0, false};

gh::RelayMaintenanceStatus readSnapshot() {
  portENTER_CRITICAL(&snapshotLock);
  const auto copy = snapshot;
  portEXIT_CRITICAL(&snapshotLock);
  return copy;
}

void sendStatus() {
  const auto data = readSnapshot();
  const auto wifi = gh::relayMaintenanceWifi();
  char response[600];
  const String temperature = gh::validTemperature(data.temperature) ? String(data.temperature / 100.0, 2) : String("null");
  const String humidity = data.humidity <= 10000 ? String(data.humidity / 100.0, 2) : String("null");
  snprintf(response, sizeof(response),
           "{\"temperature\":%s,\"humidity\":%s,\"loraOnline\":%s,\"reports\":%lu,"
           "\"reportReplies\":%lu,\"probes\":%lu,\"probeReplies\":%lu,\"transmitErrors\":%lu,"
           "\"rssi\":%d,\"snr\":%d,\"ip\":\"%s\",\"tunnel\":%s,\"version\":\"%s\"}",
           temperature.c_str(), humidity.c_str(), data.loraOnline ? "true" : "false",
           static_cast<unsigned long>(data.reports), static_cast<unsigned long>(data.reportReplies),
           static_cast<unsigned long>(data.probes), static_cast<unsigned long>(data.probeReplies),
           static_cast<unsigned long>(data.transmitErrors), data.downlinkRssi, data.downlinkSnr,
           wifi.ip, gh::remoteTunnelConnected() ? "true" : "false", GREENHOUSE_WIFI_GATEWAY_VERSION);
  web.sendHeader("Cache-Control", "no-store");
  web.send(200, "application/json", response);
}

void showDashboard() {
  gh::HtmlResponse page(web, 14000);
  page.sendContent_P(gh::PageStart);
  page.sendContent_P(PSTR("Greenhouse relay"));
  page.sendContent_P(gh::PageStyleAndBody);
  page.sendContent_P(PSTR(R"HTML(
<header><nav><strong>Greenhouse relay</strong><a href="settings">Settings</a>
<a href="firmware/online">Online update</a></nav></header>
<main>
  <section aria-label="Latest reading">
    <h1>Latest temperature</h1>
    <div id="temperature">—</div>
    <p>Relative humidity <span id="humidity">—</span></p>
    <p id="connection" class="muted" role="status">Reading relay status…</p>
  </section>
  <section>
    <h2>LoRa link</h2>
    <table><tbody>
      <tr><th scope="row">Link status</th><td id="lora">—</td></tr>
      <tr><th scope="row">Reports acknowledged</th><td id="reports">—</td></tr>
      <tr><th scope="row">Probes acknowledged</th><td id="probes">—</td></tr>
      <tr><th scope="row">Transmission errors</th><td id="errors">—</td></tr>
      <tr><th scope="row">Last reply RSSI / SNR</th><td id="signal">—</td></tr>
    </tbody></table>
  </section>
)HTML"));
  gh::showRelayHeaterSections(page, csrf);
  page.sendContent_P(PSTR(R"HTML(
  <section>
    <h2>Maintenance Wi-Fi</h2>
    <form action="wifi/off" method="post">
      <input type="hidden" name="csrf" value=")HTML"));
  page.sendContent(csrf);
  page.sendContent_P(PSTR(R"HTML(">
      <label for="ota-password">OTA password</label>
      <input id="ota-password" type="password" name="ota" required>
      <button>Turn Wi-Fi off</button>
    </form>
  </section>
</main>
<script>
const put = (id, value) => document.getElementById(id).textContent = value;
async function refresh() {
  try {
    const response = await fetch('api/status', {cache: 'no-store'});
    if (!response.ok) throw new Error();
    const d = await response.json();
    put('connection', 'Wi-Fi ' + d.ip + ' · ' + (d.tunnel ? 'Remote connected' : 'Remote not connected') + ' · ' + d.version);
    put('temperature', d.temperature === null ? '—' : d.temperature.toFixed(2) + ' °C');
    put('humidity', d.humidity === null ? '—' : d.humidity.toFixed(1) + ' % RH');
    put('lora', d.loraOnline ? 'Online' : 'Waiting for acknowledgements');
    put('reports', d.reportReplies + ' / ' + d.reports);
    put('probes', d.probeReplies + ' / ' + d.probes);
    put('errors', d.transmitErrors);
    put('signal', d.rssi ? d.rssi + ' dBm / ' + d.snr + ' dB' : '—');
  } catch { put('connection', 'Relay unavailable'); }
  setTimeout(refresh, 2000);
}
refresh();
</script></body></html>)HTML"));
  page.finish();
}

bool viaSetupWifi() {
  return setupRunning.load() && web.client().localIP() == WiFi.softAPIP();
}

void showWifiSettings() {
  String page;
  page.reserve(5600);
  gh::appendPageHead(page, F("Greenhouse relay settings"));
  page += F("<header><nav><strong>Greenhouse relay</strong><a href=\"./\">Dashboard</a></nav></header>"
            "<main><h1>Settings</h1><p><a href=\"firmware/online\">Online firmware update</a></p>");
  gh::appendWifiSettings(page, F("settings/wifi"), csrf, wifiConfig.ssid, wifiConfig.password[0] != '\0');
  page += F("</main></body></html>");
  web.sendHeader("Cache-Control", "no-store");
  web.send(200, "text/html; charset=utf-8", page);
}

bool authorizeWifiChange() {
  web.sendHeader("Cache-Control", "no-store");
  if (web.arg("csrf") == csrf) return true;
  web.send(403, "text/plain", "Open Wi-Fi settings again and retry.");
  return false;
}

void saveRelayWifi() {
  if (!authorizeWifiChange()) return;
  const String ssid = web.arg("ssid");
  String password = web.arg("wifiPassword");
  const bool open = web.hasArg("open");
  if (ssid.length() > 32 || password.length() > 63 ||
      ssid.length() != strlen(ssid.c_str()) || password.length() != strlen(password.c_str()) ||
      (!open && password.length() && password.length() < 8) ||
      (!open && !ssid.isEmpty() && password.isEmpty() &&
       (ssid != wifiConfig.ssid || !wifiConfig.password[0]))) {
    web.send(400, "text/plain", "Use a 1-32 byte SSID and an 8-63 byte password, or select Open network.");
    return;
  }
  RelayWifiConfig next = wifiConfig;
  strlcpy(next.ssid, ssid.c_str(), sizeof(next.ssid));
  if (open || ssid.isEmpty()) {
    mbedtls_platform_zeroize(next.password, sizeof(next.password));
  } else if (password.length()) {
    mbedtls_platform_zeroize(next.password, sizeof(next.password));
    strlcpy(next.password, password.c_str(), sizeof(next.password));
  }
  if (password.length()) mbedtls_platform_zeroize(&password[0], password.length());
  if (!wifiSettingsReady || otaSettings.putBytes(WifiConfigKey, &next, sizeof(next)) != sizeof(next)) {
    mbedtls_platform_zeroize(&next, sizeof(next));
    web.send(503, "text/plain", "Could not save your network settings.");
    return;
  }
  wifiConfig = next;
  mbedtls_platform_zeroize(&next, sizeof(next));
  web.send(200, "text/plain", "Wi-Fi saved. Join the new network and open the IP shown on the relay.");
  wifiConfigChangedAt = millis();
  wifiConfigChanged = true;
}

void startSetupWifi() {
  if (setupRunning.load()) return;
  if (WiFi.softAP(setupName, gh::DefaultSetupWifiPassword)) {
    setupDns.setTTL(0);
    setupDns.start(53, "*", WiFi.softAPIP());
    setupRunning = true;
    Serial.printf("Relay setup Wi-Fi: %s, http://%s/\r\n", setupName, WiFi.softAPIP().toString().c_str());
  }
}

void stopSetupWifi() {
  if (!setupRunning.exchange(false)) return;
  setupDns.stop();
  WiFi.softAPdisconnect(true);
}

void turnWifiOff() {
  if (web.arg("csrf") != csrf || !gh::firmwareUpdatePasswordMatches(web.arg("ota"))) {
    web.send(403, "text/plain", "Check the relay OTA password and reopen the dashboard.");
    return;
  }
#if defined(GREENHOUSE_T190_RELAY) || defined(GREENHOUSE_UNIT_C6L)
  web.send(200, "text/plain", "Wi-Fi is turning off. Hold the user button for five seconds to turn it on again.");
#else
  web.send(200, "text/plain", "Wi-Fi is turning off. Hold S1 for five seconds to turn it on again.");
#endif
  webStopAt = millis() + 1200;
  webStopPending = true;
}

void maintainWifi(void*) {
  bool serverStarted = false;
  bool tunnelStarted = false;
  bool reportedIp = false;
  bool connecting = false;
  uint32_t lastAttempt = 0;
  auto connectStation = [&] {
    WiFi.disconnect();
    lastAttempt = millis();
    connecting = wifiConfig.ssid[0] != 0;
    reportedIp = false;
    if (connecting) {
      gh::connectToStrongestWifi(wifiConfig.ssid, wifiConfig.password);
      Serial.printf("Relay maintenance Wi-Fi connecting to %s.\r\n", wifiConfig.ssid);
    } else {
      startSetupWifi();
    }
  };

  for (;;) {
    if (otaPasswordRequested.exchange(false)) gh::handleFirmwareUpdateCommand("OTA PASSWORD");
    if (webStopPending.load() && static_cast<int32_t>(millis() - webStopAt.load()) >= 0) {
      wifiRequested = false;
      webStopPending = false;
    }
    const bool requested = wifiRequested.load();
    if (requested && !wifiEnabled.load()) {
      WiFi.persistent(false);
      WiFi.mode(WIFI_STA);
      WiFi.setSleep(true);
      WiFi.setAutoReconnect(false);
      wifiEnabled = true;
      connectStation();
    } else if (!requested && wifiEnabled.load()) {
      if (serverStarted) web.stop();
      serverStarted = false;
      reportedIp = false;
      connecting = false;
      wifiConfigChanged = false;
      stopSetupWifi();
      WiFi.disconnect(true);
      WiFi.mode(WIFI_OFF);
      wifiEnabled = false;
      Serial.println("Relay maintenance Wi-Fi disabled.");
    }

    gh::serviceWifiScan();
    if (wifiEnabled.load()) {
      const uint32_t now = millis();
      if (wifiConfigChanged && now - wifiConfigChangedAt >= 1200 && !gh::wifiScanInProgress()) {
        wifiConfigChanged = false;
        connectStation();
      }
      const bool connected = WiFi.status() == WL_CONNECTED;
      if (connected) {
        connecting = false;
        if (!reportedIp) {
          stopSetupWifi();
          Serial.printf("Relay maintenance: http://%s/\r\n", WiFi.localIP().toString().c_str());
          reportedIp = true;
          configTime(0, 0, "pool.ntp.org", "time.cloudflare.com");
        }
        if (!tunnelStarted) {
          gh::startRemoteTunnel();
          tunnelStarted = true;
        }
      } else {
        if (reportedIp) {
          reportedIp = false;
          lastAttempt = now;
          connectStation();
        }
        if (connecting && millis() - lastAttempt >= gh::TtgoLoraWifiConnectTimeoutMs && !gh::wifiScanInProgress()) {
          WiFi.disconnect();
          connecting = false;
        }
        if (!connecting) {
          startSetupWifi();
          if (wifiConfig.ssid[0] && now - lastAttempt >= WifiRetryMs && !gh::wifiScanInProgress()) {
            connectStation();
          }
        }
      }
      if (connected || setupRunning.load()) {
        if (!serverStarted) {
          web.begin();
          serverStarted = true;
        }
        if (setupRunning.load()) setupDns.processNextRequest();
        web.handleClient();
        gh::finishFirmwareUpdateRequest();
      }
    }
    vTaskDelay(pdMS_TO_TICKS(20));
  }
}

}  // namespace

void gh::beginRelayMaintenance() {
  wifiSettingsReady = otaSettings.begin("relay-maint", false);
  if (!wifiSettingsReady || !otaSettings.isKey(WifiConfigKey) ||
      otaSettings.getBytesLength(WifiConfigKey) != sizeof(wifiConfig) ||
      otaSettings.getBytes(WifiConfigKey, &wifiConfig, sizeof(wifiConfig)) != sizeof(wifiConfig) ||
      wifiConfig.ssid[sizeof(wifiConfig.ssid) - 1] || wifiConfig.password[sizeof(wifiConfig.password) - 1]) {
    strlcpy(wifiConfig.ssid, Esp32WifiSsid, sizeof(wifiConfig.ssid));
    strlcpy(wifiConfig.password, Esp32WifiPassword, sizeof(wifiConfig.password));
  }
  const auto mac = ESP.getEfuseMac();
  snprintf(setupName, sizeof(setupName), "Greenhouse-Relay-%02X%02X%02X",
           static_cast<unsigned>(mac >> 24) & 0xff, static_cast<unsigned>(mac >> 32) & 0xff,
           static_cast<unsigned>(mac >> 40) & 0xff);
#ifndef GREENHOUSE_UNIT_C6L
  pinMode(MaintenanceButton, INPUT_PULLUP);
#endif
  WiFi.onEvent([](WiFiEvent_t event, WiFiEventInfo_t info) {
    if (event == ARDUINO_EVENT_WIFI_STA_DISCONNECTED && wifiRequested.load()) {
#ifdef GREENHOUSE_T190_RELAY
      wifiDisconnectReason = info.wifi_sta_disconnected.reason;
#endif
      Serial.printf("Relay Wi-Fi disconnected, reason %u.\r\n",
                    static_cast<unsigned>(info.wifi_sta_disconnected.reason));
    }
  }, ARDUINO_EVENT_WIFI_STA_DISCONNECTED);
  wifiRequested = esp_reset_reason() == ESP_RST_SW && resumeMarker == ResumeMarker;
  resumeMarker = 0;
  char nonce[25];
  for (size_t i = 0; i < 12; ++i) snprintf(nonce + i * 2, 3, "%02x", static_cast<unsigned>(esp_random() & 0xff));
  csrf = nonce;
  web.on("/", HTTP_GET, [] {
    if (viaSetupWifi()) gh::redirectToSetup(web, gh::SetupSettingsUrl);
    else showDashboard();
  });
  web.on("/settings", HTTP_GET, showWifiSettings);
  web.on("/settings/wifi", HTTP_POST, saveRelayWifi);
  web.on("/api/wifi/scan", HTTP_POST, [] { if (authorizeWifiChange()) gh::startWifiScan(web); });
  web.on("/api/wifi/scan", HTTP_GET, [] { gh::sendWifiScan(web); });
  web.onNotFound([] {
    if (viaSetupWifi() && (web.method() == HTTP_GET || web.method() == HTTP_HEAD)) {
      gh::redirectToSetup(web, gh::SetupSettingsUrl);
    } else {
      web.send(404, "text/plain", "Page not found.");
    }
  });
  web.on("/api/status", HTTP_GET, sendStatus);
  web.on("/wifi/off", HTTP_POST, turnWifiOff);
  gh::registerRelayHeaters(web, csrf, viaSetupWifi);
  registerFirmwareUpdate(web, otaSettings, wifiSettingsReady);
  registerFirmwareDownload(web, csrf);
  const bool taskReady = xTaskCreate(maintainWifi, "relay-wifi", 6144, nullptr, 1, nullptr) == pdPASS;
  if (!taskReady) Serial.println("Could not start relay maintenance.");
  confirmFirmwareBoot(wifiSettingsReady && taskReady);
}

void gh::requestRelayOtaPassword() { otaPasswordRequested = true; }

void gh::serviceRelayMaintenance() {
  static bool pressed = false;
  static bool toggled = false;
  static uint32_t pressedAt = 0;
  const uint32_t now = millis();
#ifdef GREENHOUSE_UNIT_C6L
  const bool buttonDown = unitC6lButtonPressed();
#else
  const bool buttonDown = digitalRead(MaintenanceButton) == LOW;
#endif
  if (!buttonDown) {
#if defined(GREENHOUSE_UNIT_C6L)
    if (pressed && !toggled && now - pressedAt >= 35) cycleUnitC6lScreen();
#elif defined(GREENHOUSE_T190_RELAY)
    if (pressed && !toggled && now - pressedAt >= 35) {
      wifiDiagnosticsStartedAt = now;
      wifiDiagnosticsShown = true;
      const auto wifi = relayMaintenanceWifi();
      Serial.printf("Wi-Fi %s; SSID %s; IP %s; RSSI %ld dBm; channel %ld; disconnect reason %u; tunnel %s.\r\n",
                    wifi.connected ? "connected" : wifi.setup ? "setup AP" : wifi.enabled ? "connecting" : "off",
                    wifi.ssid[0] ? wifi.ssid : "-", wifi.ip[0] ? wifi.ip : "-",
                    static_cast<long>(wifi.rssi), static_cast<long>(wifi.channel), wifi.disconnectReason,
                    remoteTunnelConnected() ? "connected" : "offline");
    }
#endif
    pressed = false;
    toggled = false;
  } else if (!pressed) {
    pressed = true;
    pressedAt = now;
  } else if (!toggled && now - pressedAt >= HoldMs) {
    wifiRequested = !wifiRequested.load();
#if defined(GREENHOUSE_UNIT_C6L)
    showUnitC6lMain();
#elif defined(GREENHOUSE_T190_RELAY)
    wifiDiagnosticsShown = false;
#endif
    toggled = true;
  }
}

void gh::updateRelayMaintenance(const RelayMaintenanceStatus& status) {
  portENTER_CRITICAL(&snapshotLock);
  snapshot = status;
  portEXIT_CRITICAL(&snapshotLock);
}

gh::RelayMaintenanceWifi gh::relayMaintenanceWifi() {
  RelayMaintenanceWifi state;
  state.enabled = wifiEnabled.load();
  state.connected = state.enabled && WiFi.status() == WL_CONNECTED;
  state.setup = state.enabled && setupRunning.load();
  if (state.connected) strlcpy(state.ip, WiFi.localIP().toString().c_str(), sizeof(state.ip));
  else if (state.setup) strlcpy(state.ip, WiFi.softAPIP().toString().c_str(), sizeof(state.ip));
#ifdef GREENHOUSE_T190_RELAY
  if (state.connected) {
    strlcpy(state.ssid, WiFi.SSID().c_str(), sizeof(state.ssid));
    state.rssi = WiFi.RSSI();
    state.channel = WiFi.channel();
  } else if (state.setup) {
    strlcpy(state.ssid, setupName, sizeof(state.ssid));
  }
  state.disconnectReason = wifiDisconnectReason.load();
#endif
  return state;
}

#ifdef GREENHOUSE_T190_RELAY
bool gh::relayWifiDiagnosticsVisible() {
  return wifiDiagnosticsShown && millis() - wifiDiagnosticsStartedAt < WifiDiagnosticsMs;
}
#endif

const char* gh::relaySetupNetworkName() { return setupName; }

void gh::prepareRelayMaintenanceRestart() {
  resumeMarker = wifiRequested.load() && !webStopPending.load() ? ResumeMarker : 0;
}

#endif
