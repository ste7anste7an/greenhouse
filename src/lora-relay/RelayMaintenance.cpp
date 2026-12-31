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
#include "WebLogin.h"
#if defined(GREENHOUSE_UNIT_C6L)
#include "UnitC6lBleGatt.h"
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
#ifdef GREENHOUSE_UNIT_C6L
constexpr uint32_t WifiIdleTimeoutMs = 10 * 60 * 1000UL;
uint32_t lastWebActivityAt;
#endif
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
gh::GatewayWebServer web(80);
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

#ifdef GREENHOUSE_UNIT_C6L
bool trackMaintenanceRequest(WebServer& request, Middleware::Callback next) {
  const String& path = request.uri();
  // Background status polls from an open tab do not count as interaction.
  const bool page = request.method() == HTTP_GET &&
                    (path == "/" || path == "/settings" || path == "/firmware" || path == "/firmware/online");
  const bool action = request.method() == HTTP_POST;
  const bool handled = next();
  const int status = request.responseCode();
  if (handled && (page || action) && status >= 200 && status < 400) lastWebActivityAt = millis();
  return handled;
}

void serviceWifiIdleTimeout() {
  if (!wifiRequested.load()) return;
  const uint32_t now = millis();
  if (gh::firmwareOperationBusy() || gh::wifiScanInProgress()) {
    lastWebActivityAt = now;
  } else if (now - lastWebActivityAt >= WifiIdleTimeoutMs) {
    wifiRequested = false;
    Serial.println("Relay maintenance Wi-Fi idle for 10 minutes; turning it off.");
  }
}
#endif

gh::RelayMaintenanceStatus readSnapshot() {
  portENTER_CRITICAL(&snapshotLock);
  const auto copy = snapshot;
  portEXIT_CRITICAL(&snapshotLock);
  return copy;
}

void sendStatus() {
  const auto data = readSnapshot();
  const auto wifi = gh::relayMaintenanceWifi();
#ifdef GREENHOUSE_UNIT_C6L
  char gattField[112];
  snprintf(gattField, sizeof(gattField), ",\"directBluetooth\":\"%s\"", gh::c6lBleGattStatus());
#else
  constexpr char gattField[] = "";
#endif
  char response[600];
  const String temperature = gh::validTemperature(data.temperature) ? String(data.temperature / 100.0, 2) : String("null");
  const String humidity = data.humidity <= 10000 ? String(data.humidity / 100.0, 2) : String("null");
  snprintf(response, sizeof(response),
           "{\"temperature\":%s,\"humidity\":%s,\"loraOnline\":%s,\"reports\":%lu,"
           "\"reportReplies\":%lu,\"probes\":%lu,\"probeReplies\":%lu,\"transmitErrors\":%lu,"
           "\"rssi\":%d,\"snr\":%d,\"ip\":\"%s\",\"tunnel\":%s,\"version\":\"%s\"%s}",
           temperature.c_str(), humidity.c_str(), data.loraOnline ? "true" : "false",
           static_cast<unsigned long>(data.reports), static_cast<unsigned long>(data.reportReplies),
           static_cast<unsigned long>(data.probes), static_cast<unsigned long>(data.probeReplies),
           static_cast<unsigned long>(data.transmitErrors), data.downlinkRssi, data.downlinkSnr,
           wifi.ip, gh::remoteTunnelConnected() ? "true" : "false", GREENHOUSE_WIFI_GATEWAY_VERSION, gattField);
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
<a href="firmware/online">Online update</a>
)HTML"));
#ifdef GREENHOUSE_UNIT_C6L
  if (gh::firmwareUploadOnLan(web)) {
    page.sendContent_P(PSTR("<a href=\"/firmware\">Upload local firmware</a>"));
  }
#endif
  page.sendContent_P(PSTR(R"HTML(
</nav></header>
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
)HTML"));
#ifdef GREENHOUSE_UNIT_C6L
  page.sendContent_P(PSTR("<p class='muted'>Wi-Fi turns off after 10 minutes without web activity.</p>"));
#endif
  page.sendContent_P(PSTR(R"HTML(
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

#ifdef GREENHOUSE_UNIT_C6L
void formatThermometerAddress(const uint8_t* address, char (&text)[18]) {
  snprintf(text, sizeof(text), "%02X:%02X:%02X:%02X:%02X:%02X",
           address[0], address[1], address[2], address[3], address[4], address[5]);
}

bool recentlySeen(const gh::BleThermometer& device, uint32_t now) {
  return device.detected && now - device.seenAt < gh::LoraBleTimeoutMs;
}

void appendBluetoothSettings(String& page) {
  uint8_t selected[6];
  gh::relayBleSelection(selected);
  constexpr uint8_t automatic[6]{};
  const bool hasSelection = memcmp(selected, automatic, sizeof(selected)) != 0;
  gh::BleThermometer devices[gh::BleDiscoveryCapacity];
  gh::nearbyBleThermometers(devices);
  const uint32_t now = millis();

  page += F("<section id='bluetooth-sensor'><h2>Bluetooth thermometer</h2>"
            "<form method='post' action='settings/bluetooth'>"
            "<input type='hidden' name='csrf' value='");
  page += csrf;
  page += F("'><label for='ble-address'>Thermometer</label><select name='bleAddress' id='ble-address'>"
            "<option value=''>Automatic (one compatible thermometer)</option>");
  bool selectedListed = false;
  bool haveUsableDevice = false;
  for (const auto& device : devices) {
    if (!recentlySeen(device, now)) continue;
    const bool current = memcmp(selected, device.address, sizeof(selected)) == 0;
    const bool savedKey = device.mjwsd06mmc && gh::relayBleHasBindKey(device.address);
    selectedListed |= current;
    haveUsableDevice |= !device.encrypted || device.mjwsd06mmc;
    char address[18];
    formatThermometerAddress(device.address, address);
    page += F("<option value='");
    page += address;
    page += '\'';
    if (current) page += F(" selected");
    else if (device.encrypted && !device.mjwsd06mmc) page += F(" disabled");
    page += '>';
    if (device.mjwsd06mmc) page += F("MJWSD06MMC · ");
    page += address;
    if (gh::validRssi(device.rssi)) {
      page += F(" · ");
      page += String(static_cast<int>(device.rssi));
      page += F(" dBm");
    }
    if (gh::validTemperature(device.temperature) && now - device.temperatureAt < gh::LoraBleTimeoutMs) {
      page += F(" · ");
      page += String(device.temperature / 100.0, 1);
      page += F(" °C");
    } else if (device.mjwsd06mmc) {
      if (device.bindKeyAccepted) page += F(" · Waiting for temperature");
      else if (current && savedKey) page += F(" · Waiting for authenticated readings");
      else if (savedKey) page += F(" · Saved bind key");
      else page += F(" · Bind key required");
    } else if (device.encrypted) {
      page += F(" · Encrypted");
    }
    page += F("</option>");
  }
  uint8_t saved[gh::RelayBleBindKeyCapacity][6];
  gh::relayBleSavedAddresses(saved);
  for (const auto& address : saved) {
    if (memcmp(address, automatic, sizeof(address)) == 0) continue;
    bool listed = false;
    for (const auto& device : devices) {
      if (recentlySeen(device, now) && memcmp(address, device.address, sizeof(address)) == 0) {
        listed = true;
        break;
      }
    }
    if (listed) continue;
    const bool current = memcmp(selected, address, sizeof(address)) == 0;
    selectedListed |= current;
    char text[18];
    formatThermometerAddress(address, text);
    page += current ? F("<option selected value='") : F("<option value='");
    page += text;
    page += F("'>MJWSD06MMC · ");
    page += text;
    page += F(" · Saved bind key · Out of range</option>");
  }
  if (hasSelection && !selectedListed) {
    char address[18];
    formatThermometerAddress(selected, address);
    page += F("<option selected value='");
    page += address;
    page += F("'>");
    page += address;
    page += F(" · Out of range</option>");
  }
  page += F("</select><label for='ble-key'>Xiaomi BLE bind key</label>"
            "<input type='password' id='ble-key' name='bleKey' maxlength='32' "
            "pattern='[0-9A-Fa-f]{32}' autocomplete='new-password'>"
            "<p>Enter 32 hexadecimal characters for a new MJWSD06MMC. Leave blank to use its saved key.</p>"
            "<label for='ble-mode'>Direct Bluetooth</label><select name='bleMode' id='ble-mode'>"
            "<option value=''>Use saved setting</option>"
            "<option value='direct'>Use direct readings when available</option>"
            "<option value='broadcast'>Use broadcasts</option></select>"
            "<label for='ble-token'>Xiaomi device token</label>"
            "<input type='password' id='ble-token' name='bleToken' maxlength='24' "
            "pattern='[0-9A-Fa-f]{24}' autocomplete='new-password'>"
            "<p>Enter the 24-character TOKEN to enable direct readings. Leave blank to reuse a saved token.</p>"
            "<button>Save thermometer</button></form>");
  if (gh::relayBleHasDeviceToken(selected)) page += F("<p>A device token is saved for the selected thermometer.</p>");
  page += F("<p>Direct Bluetooth · ");
  page += gh::c6lBleGattStatus();
  page += F("</p>");
  if (gh::bleScanState() == gh::BleScanState::Failed) {
    page += F("<p>Bluetooth scanning failed.</p>");
  } else if (!haveUsableDevice) {
    page += F("<p>No compatible thermometer seen. Bring it closer and refresh the list.</p>");
  }
  page += F("<p><a href='settings#bluetooth-sensor'>Refresh Bluetooth list</a></p></section>");
}
#endif

void showWifiSettings() {
  String page;
  page.reserve(5600);
  gh::appendPageHead(page, F("Greenhouse relay settings"));
  page += F("<header><nav><strong>Greenhouse relay</strong><a href=\"./\">Dashboard</a></nav></header>"
            "<main><h1>Settings</h1><p><a href=\"firmware/online\">Online firmware update</a></p>");
#ifdef GREENHOUSE_UNIT_C6L
  if (gh::firmwareUploadOnLan(web)) {
    page += F("<p><a href=\"/firmware\">Upload local firmware</a></p>");
  }
  appendBluetoothSettings(page);
#endif
  gh::appendWifiSettings(page, F("settings/wifi"), csrf, wifiConfig.ssid, wifiConfig.password[0] != '\0');
  page += F("</main></body></html>");
  web.sendHeader("Cache-Control", "no-store");
  web.send(200, "text/html; charset=utf-8", page);
}

bool authorizeWifiChange() {
  const String& path = web.uri();
  return gh::authorizeGatewayWeb(web, &csrf, path == "/settings/wifi" || path == "/api/wifi/scan");
}

#ifdef GREENHOUSE_UNIT_C6L
int hexDigit(char digit) {
  if (digit >= '0' && digit <= '9') return digit - '0';
  if (digit >= 'a' && digit <= 'f') return digit - 'a' + 10;
  if (digit >= 'A' && digit <= 'F') return digit - 'A' + 10;
  return -1;
}

template <size_t Size>
bool parseBleSecret(const String& text, uint8_t (&key)[Size]) {
  if (text.length() != 2 * sizeof(key)) return false;
  for (size_t i = 0; i < sizeof(key); ++i) {
    const int high = hexDigit(text[2 * i]);
    const int low = hexDigit(text[2 * i + 1]);
    if (high < 0 || low < 0) return false;
    key[i] = static_cast<uint8_t>((high << 4) | low);
  }
  return true;
}

void saveBluetoothThermometer() {
  if (!authorizeWifiChange()) return;
  if (!web.hasArg("bleAddress")) {
    web.send(400, "text/plain", "Choose a Bluetooth thermometer or Automatic.");
    return;
  }
  const String value = web.arg("bleAddress");
  uint8_t address[6]{};
  bool requiresKey = false;
  bool canKeepKey = false;
  if (value.length()) {
    uint8_t selected[6];
    gh::relayBleSelection(selected);
    char text[18];
    formatThermometerAddress(selected, text);
    const bool same = value == text && value != "00:00:00:00:00:00";
    if (same) memcpy(address, selected, sizeof(address));

    gh::BleThermometer devices[gh::BleDiscoveryCapacity];
    gh::nearbyBleThermometers(devices);
    const uint32_t now = millis();
    bool found = same;
    for (const auto& device : devices) {
      if (!recentlySeen(device, now) || (device.encrypted && !device.mjwsd06mmc)) continue;
      formatThermometerAddress(device.address, text);
      if (value != text) continue;
      memcpy(address, device.address, sizeof(address));
      requiresKey = device.mjwsd06mmc;
      found = true;
      break;
    }
    if (!found) {
      uint8_t saved[gh::RelayBleBindKeyCapacity][6];
      gh::relayBleSavedAddresses(saved);
      constexpr uint8_t automatic[6]{};
      for (const auto& candidate : saved) {
        if (memcmp(candidate, automatic, sizeof(candidate)) == 0) continue;
        formatThermometerAddress(candidate, text);
        if (value != text) continue;
        memcpy(address, candidate, sizeof(address));
        found = true;
        break;
      }
    }
    if (!found) {
      web.send(400, "text/plain", "Refresh Settings and choose a listed thermometer.");
      return;
    }
    canKeepKey = gh::relayBleHasBindKey(address);
    requiresKey |= canKeepKey;
  }
  String keyText = web.arg("bleKey");
  const bool newKey = keyText.length() != 0;
  uint8_t key[16]{};
  const bool validKey = !newKey || (requiresKey && parseBleSecret(keyText, key));
  if (newKey) mbedtls_platform_zeroize(keyText.begin(), keyText.length());
  if (newKey && !requiresKey) {
    web.send(400, "text/plain", "Choose an MJWSD06MMC thermometer to save a bind key.");
    return;
  }
  if (requiresKey && !canKeepKey && !newKey) {
    web.send(400, "text/plain", "Enter the 32-character Xiaomi BLE bind key for this thermometer.");
    return;
  }
  if (!validKey) {
    mbedtls_platform_zeroize(key, sizeof(key));
    web.send(400, "text/plain", "Use exactly 32 hexadecimal characters for the Xiaomi BLE bind key.");
    return;
  }
  const String modeText = web.arg("bleMode");
  const auto mode = modeText == "direct" ? gh::RelayBleGattMode::Direct :
                    modeText == "broadcast" ? gh::RelayBleGattMode::Broadcast : gh::RelayBleGattMode::Keep;
  String tokenText = web.arg("bleToken");
  const bool newToken = tokenText.length() != 0;
  uint8_t token[gh::XiaomiDeviceTokenBytes]{};
  const bool validToken = !newToken || parseBleSecret(tokenText, token);
  if (newToken) mbedtls_platform_zeroize(tokenText.begin(), tokenText.length());
  const bool directRequested = newToken || mode == gh::RelayBleGattMode::Direct;
  if ((!modeText.isEmpty() && mode == gh::RelayBleGattMode::Keep) || !validToken || (directRequested && !requiresKey)) {
    mbedtls_platform_zeroize(key, sizeof(key));
    mbedtls_platform_zeroize(token, sizeof(token));
    web.send(400, "text/plain", "For direct readings, choose an MJWSD06MMC and use its 24-character hexadecimal Xiaomi device token.");
    return;
  }
  const auto saved = gh::saveRelayBleSelection(address, newKey ? key : nullptr, newToken ? token : nullptr, mode);
  mbedtls_platform_zeroize(key, sizeof(key));
  mbedtls_platform_zeroize(token, sizeof(token));
  if (saved == gh::RelayBleSaveResult::TokenRequired) {
    web.send(400, "text/plain", "Enter the Xiaomi device token to use direct readings for this thermometer.");
    return;
  }
  if (saved == gh::RelayBleSaveResult::KeyStoreFull) {
    web.send(409, "text/plain", "The C6L already has eight saved thermometer bind keys.");
    return;
  }
  if (saved != gh::RelayBleSaveResult::Saved) {
    web.send(503, "text/plain", "Could not save the Bluetooth thermometer. Try again.");
    return;
  }
  web.sendHeader("Location", "/settings");
  web.send(303);
}
#endif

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
  const char* password = gh::gatewaySetupPassword();
  if (*password && WiFi.softAP(setupName, password)) {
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
  if (!gh::authorizeGatewayWeb(web, &csrf)) return;
  if (!gh::firmwareUpdatePasswordMatches(web.arg("ota"))) {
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
#ifdef GREENHOUSE_UNIT_C6L
      lastWebActivityAt = millis();
#endif
      WiFi.persistent(false);
      WiFi.mode(WIFI_STA);
      if (WiFi.getMode() != WIFI_OFF) gh::beginGatewaySetupPassword(otaSettings, wifiSettingsReady);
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
#ifdef GREENHOUSE_UNIT_C6L
      serviceWifiIdleTimeout();
#endif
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
#ifdef GREENHOUSE_UNIT_C6L
  web.addMiddleware(trackMaintenanceRequest);
#endif
  web.on("/", HTTP_GET, [] {
    if (viaSetupWifi()) gh::redirectToSetup(web, gh::SetupSettingsUrl);
    else if (gh::authorizeGatewayWeb(web)) showDashboard();
  });
  web.on("/settings", HTTP_GET, [] { if (gh::authorizeGatewayWeb(web, nullptr, true)) showWifiSettings(); });
#ifdef GREENHOUSE_UNIT_C6L
  web.on("/settings/bluetooth", HTTP_POST, saveBluetoothThermometer);
#endif
  web.on("/settings/wifi", HTTP_POST, saveRelayWifi);
  web.on("/api/wifi/scan", HTTP_POST, [] { if (authorizeWifiChange()) gh::startWifiScan(web); });
  web.on("/api/wifi/scan", HTTP_GET, [] { if (gh::authorizeGatewayWeb(web, nullptr, true)) gh::sendWifiScan(web); });
  web.onNotFound([] {
    if (viaSetupWifi() && (web.method() == HTTP_GET || web.method() == HTTP_HEAD)) {
      gh::redirectToSetup(web, gh::SetupSettingsUrl);
    } else {
      web.send(404, "text/plain", "Page not found.");
    }
  });
  web.on("/api/status", HTTP_GET, [] { if (gh::authorizeGatewayWeb(web)) sendStatus(); });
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
