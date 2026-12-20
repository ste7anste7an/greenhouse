#include <Arduino.h>
#include <M5Unified.h>
#include <Preferences.h>
#include <WebServer.h>
#include <WiFi.h>
#include <atomic>
#include <esp_sntp.h>
#include <esp_wifi.h>
#include <math.h>

#include "Greenhouse.h"
#include "History.h"
#include "Pages.h"
#include "PairingSetup.h"
#include "Pushover.h"
#include "SecureRadio.h"
#include "WebLogin.h"

namespace {

constexpr uint32_t ConnectTimeout = 15000;
constexpr uint32_t ReconnectDelay = 60000;
constexpr uint32_t RadioSessionTimeout = 7000;
constexpr char Realm[] = "Greenhouse";
constexpr char CentralEurope[] = "CET-1CEST,M3.5.0,M10.5.0/3";

struct Settings {
  char ssid[33];
  char wifiPassword[64];
  char pushToken[31];
  char pushUser[31];
  int16_t frostThreshold;
  bool frostAlert;
  bool offlineAlert;
};

struct Alarm {
  bool active = false;
  bool reported = false;
  uint32_t nextAttempt = 0;
};

Preferences preferences;
WebServer web(80);
History history;
Pushover pushover;
RadioSettings radioSettings;
SecureRadio radio;
GatewayPairing pairing;
Settings settings{};
String setupWifiPassword;
String webPassword;
String csrf;
String apName;
String pushStatus = "No message sent yet.";
bool settingsStorage;
bool espNowReady;
bool radioSession;
bool radioConnected;
bool apRunning;
bool wasConnected;
bool connecting;
bool applyWifi;
bool pushBusy;
bool pushTest;
uint8_t lastWifiChannel = gh::DefaultChannel;
uint32_t attemptStarted;
uint32_t lastAttempt;
uint32_t gatewaySession;
uint32_t pushConfigVersion;
uint32_t lastContact;
uint32_t radioActivity;
uint16_t activeInterval = gh::Interval;
bool heardSensor;
std::atomic<bool> ntpSynchronized{false};
Alarm offline;
Alarm frost;
int16_t lastValidProbe = gh::InvalidTemperature;
int8_t coreRssi = gh::UnknownRssi;
int8_t sensorRssi = gh::UnknownRssi;
Reading latestLive{};
bool haveLiveReading;

String randomHex(unsigned bytes) {
  String result;
  const char hex[] = "0123456789abcdef";
  for (unsigned index = 0; index < bytes; ++index) {
    const uint8_t value = static_cast<uint8_t>(esp_random());
    result += hex[value >> 4];
    result += hex[value & 15];
  }
  return result;
}

uint8_t currentChannel() {
  uint8_t channel = 0;
  wifi_second_chan_t secondary;
  return esp_wifi_get_channel(&channel, &secondary) == ESP_OK ? channel : 0;
}

void startRadio() {
  if (!espNowReady) {
    if (radioSettings.paired()) {
      espNowReady = radio.begin(radioSettings.pairing(), true);
      Serial.println(espNowReady ? "ESP-NOW receiver ready" : "ESP-NOW initialization failed");
    } else {
      radio.open();
    }
  }
}

void startAccessPoint() {
  if (apRunning || setupWifiPassword.isEmpty()) {
    return;
  }
  apRunning = WiFi.softAP(apName.c_str(), setupWifiPassword.c_str(), lastWifiChannel);
  if (apRunning) {
    Serial.printf("Setup Wi-Fi: %s, http://%s/\n", apName.c_str(), WiFi.softAPIP().toString().c_str());
  } else {
    Serial.println("Could not start setup Wi-Fi");
  }
}

void connectWifi() {
  WiFi.disconnect();
  attemptStarted = lastAttempt = millis();
  connecting = settings.ssid[0];
  if (connecting) {
    WiFi.begin(settings.ssid, settings.wifiPassword);
  } else {
    startAccessPoint();
    startRadio();
  }
}

void serviceWifi() {
  if (applyWifi) {
    applyWifi = false;
    wasConnected = false;
    connectWifi();
  }
  const bool connected = WiFi.status() == WL_CONNECTED;
  const uint32_t now = millis();
  if (connected) {
    connecting = false;
    if (!wasConnected) {
      if (apRunning) {
        WiFi.softAPdisconnect(true);
        apRunning = false;
      }
      esp_wifi_set_ps(WIFI_PS_NONE);
      configTzTime(CentralEurope, "europe.pool.ntp.org", "pool.ntp.org", "time.cloudflare.com");
      Serial.printf("Gateway: http://%s/ on Wi-Fi channel %u\n",
                    WiFi.localIP().toString().c_str(), currentChannel());
      startRadio();
    }
    lastWifiChannel = currentChannel();
  } else {
    if (connecting && now - attemptStarted >= ConnectTimeout) {
      WiFi.disconnect();
      connecting = false;
    }
    if (wasConnected) {
      lastAttempt = now;
    }
    if (!connecting) {
      startAccessPoint();
      startRadio();
      if (settings.ssid[0] && now - lastAttempt >= ReconnectDelay) {
        connectWifi();
      }
    }
  }
  wasConnected = connected;
}

uint32_t readingTime(const Reading& reading) {
  if (reading.timestamp) {
    return reading.timestamp;
  }
  const uint32_t now = gh::unixTime();
  if (now && reading.gatewaySession == gatewaySession) {
    return now - esp_timer_get_time() / 1000000 + reading.sampleUptime;
  }
  return 0;
}

void processReading(const gh::Data& data) {
  const uint32_t now = gh::unixTime();
  const Reading* existing = history.find(data.header.session, data.header.sequence);
  if (!existing) {
    const Reading reading{
        data.header.session, gatewaySession, now ? now - data.ageSeconds : 0,
        static_cast<int32_t>(esp_timer_get_time() / 1000000) - static_cast<int32_t>(data.ageSeconds),
        data.header.sequence, data.probe, data.batteryMv, static_cast<uint8_t>(data.ageSeconds == 0), 0};
    if (!history.append(reading)) {
      Serial.println("History write failed; sensor will retry this reading");
      return;
    }
    if (reading.live) {
      latestLive = reading;
      haveLiveReading = true;
      coreRssi = radio.rssi();
      sensorRssi = gh::UnknownRssi;
      if (gh::validTemperature(reading.probe)) {
        lastValidProbe = reading.probe;
        // Clear only after the temperature rises 1 C above the threshold.
        frost.active = reading.probe <= settings.frostThreshold + (frost.active ? 100 : 0);
      }
    }
  }

  heardSensor = true;
  lastContact = millis();
  offline.active = false;
  gh::Ack reply{
      {gh::Magic, gh::Version, gh::AckType, gh::Node, data.header.sequence, data.header.session},
      currentChannel(), radioSettings.interval(), now};
  if (radio.write(&reply, sizeof(reply)) == sizeof(reply)) {
    activeInterval = reply.intervalSeconds;
  }
}

void resetRadioSession(bool discardFrames = true) {
  radioSession = false;
  radioConnected = false;
  if (!radio.reset(discardFrames)) {
    radio.end();
    espNowReady = false;
  }
}

void serviceRadio() {
  if (!espNowReady) {
    return;
  }
  radio.answerDiscovery(!radioSession);
  const uint32_t now = millis();
  if (radio.pending()) {
    radioActivity = now;
    radioSession = true;
  }
  if (!radioSession) {
    return;
  }
  if (now - radioActivity >= RadioSessionTimeout) {
    resetRadioSession();
    return;
  }
  if (!radioConnected) {
    const int result = radio.handshake();
    if (result == 0) {
      radioConnected = true;
    } else if (result == MBEDTLS_ERR_SSL_HELLO_VERIFY_REQUIRED) {
      resetRadioSession(false);
      return;
    } else if (!SecureRadio::waiting(result)) {
      Serial.printf("DTLS handshake failed: -0x%x\n", -result);
      resetRadioSession();
      return;
    } else {
      return;
    }
  }

  uint8_t bytes[sizeof(gh::Data) + 1];
  const int length = radio.read(bytes, sizeof(bytes));
  if (length == sizeof(gh::Data)) {
    gh::Data data;
    memcpy(&data, bytes, sizeof(data));
    if (gh::validHeader(data.header, gh::DataType) && data.ageSeconds <= gh::MaxBacklogAge &&
        ((data.flags & gh::ProbeOk) ? gh::validTemperature(data.probe)
                                   : data.probe == gh::InvalidTemperature)) {
      processReading(data);
    }
  } else if (length == sizeof(gh::LinkSignal)) {
    gh::LinkSignal signal;
    memcpy(&signal, bytes, sizeof(signal));
    if (haveLiveReading && gh::validHeader(signal.header, gh::SignalType) &&
        signal.header.session == latestLive.nodeSession && signal.header.sequence == latestLive.sequence &&
        gh::validRssi(signal.sensorRssi)) {
      sensorRssi = signal.sensorRssi;
      Serial.printf("ESP-NOW RX Core2 %d dBm, sensor %d dBm\n", coreRssi, sensorRssi);
    }
  } else if (length <= 0 && !SecureRadio::waiting(length)) {
    resetRadioSession(false);
  }
}

bool keysConfigured() {
  return settings.pushToken[0] && settings.pushUser[0];
}

bool canSendPush() {
  return pushover.ready() && WiFi.status() == WL_CONNECTED && gh::unixTime() && keysConfigured();
}

bool queuePush(PushKind kind, bool active, const char* message) {
  PushJob job{};
  strlcpy(job.token, settings.pushToken, sizeof(job.token));
  strlcpy(job.user, settings.pushUser, sizeof(job.user));
  strlcpy(job.message, message, sizeof(job.message));
  job.kind = kind;
  job.active = active;
  job.configVersion = pushConfigVersion;
  pushBusy = pushover.send(job);
  if (pushBusy) {
    pushStatus = "Sending message...";
  }
  return pushBusy;
}

void servicePushover() {
  const uint32_t now = millis();
  if (radioSettings.paired() && now - lastContact >= 3000UL * activeInterval) {
    offline.active = true;
  }

  PushResult result;
  if (pushover.poll(result)) {
    pushBusy = false;
    if (result.configVersion == pushConfigVersion) {
      const bool accepted = result.status == 200;
      if (accepted) {
        pushStatus = "Pushover accepted the message.";
      } else if (result.status > 0) {
        pushStatus = String("Pushover returned HTTP ") + result.status + ". Check the keys and quota.";
      } else {
        pushStatus = "Could not reach Pushover over HTTPS.";
      }
      if (result.kind != PushKind::Test) {
        Alarm& alarm = result.kind == PushKind::Offline ? offline : frost;
        if (accepted) {
          alarm.reported = result.active;
          alarm.nextAttempt = 0;
        } else {
          const uint32_t delayMs = result.status >= 400 && result.status < 500 ? 3600000 : 60000;
          alarm.nextAttempt = now + delayMs;
        }
      }
    }
  }
  if (pushBusy || !canSendPush()) {
    return;
  }
  if (pushTest) {
    if (queuePush(PushKind::Test, false, "Test notification from the greenhouse gateway.")) {
      pushTest = false;
    }
    return;
  }

  if (settings.offlineAlert && offline.active != offline.reported &&
      (offline.nextAttempt == 0 || static_cast<int32_t>(now - offline.nextAttempt) >= 0)) {
    queuePush(PushKind::Offline, offline.active,
              offline.active ? "No greenhouse readings received in three sampling intervals."
                             : "The greenhouse sensor is back online.");
  } else if (settings.frostAlert && frost.active != frost.reported &&
             (frost.nextAttempt == 0 || static_cast<int32_t>(now - frost.nextAttempt) >= 0)) {
    char message[128];
    snprintf(message, sizeof(message), "Greenhouse %s. Probe %.2f C (alert threshold %.2f C).",
             frost.active ? "frost alert" : "temperature recovered",
             lastValidProbe / 100.0, settings.frostThreshold / 100.0);
    queuePush(PushKind::Frost, frost.active, message);
  }
}

bool authorize(bool post = false) {
  const bool viaSetup = apRunning && WiFi.status() != WL_CONNECTED && web.client().localIP() == WiFi.softAPIP();
  const char* initialPassword = viaSetup ? gh::DefaultSetupLogin : setupWifiPassword.c_str();
  const char* password = webPassword.isEmpty() ? initialPassword : webPassword.c_str();
  return gh::authorizeWeb(web, Realm, password, post ? &csrf : nullptr);
}

void saveWebPassword() {
  if (!authorize(true)) {
    return;
  }
  const String password = web.arg("newPassword");
  if (!gh::validWebPassword(password)) {
    web.send(400, "text/plain", "Use 8 to 64 printable characters, or admin to restore the initial setup login.");
    return;
  }
  const bool useInitialLogin = password == gh::DefaultSetupLogin;
  const bool saved = settingsStorage && (useInitialLogin
      ? webPassword.isEmpty() || preferences.remove(gh::WebPasswordKey)
      : preferences.putString(gh::WebPasswordKey, password) == password.length());
  if (!saved) {
    web.send(500, "text/plain", "Could not save the login password.");
    return;
  }
  webPassword = useInitialLogin ? String() : password;
  gh::sendPasswordSaved(web, "/settings");
}

bool saveSettings(const Settings& updated) {
  if (!settingsStorage || preferences.putBytes("config", &updated, sizeof(updated)) != sizeof(updated)) {
    web.send(500, "text/plain", "Could not save settings to flash.");
    return false;
  }
  settings = updated;
  return true;
}

void returnToSettings() {
  web.sendHeader("Location", "/settings");
  web.send(303);
}

void saveWifi() {
  if (!authorize(true)) {
    return;
  }
  Settings updated = settings;
  const String ssid = web.arg("ssid");
  const String password = web.arg("wifiPassword");
  const bool open = web.hasArg("open");
  if (ssid.length() > 32 || password.length() > 63 ||
      ssid.length() != strlen(ssid.c_str()) || password.length() != strlen(password.c_str()) ||
      (!open && password.length() && password.length() < 8) ||
      (!open && !ssid.isEmpty() && password.isEmpty() &&
       (ssid != settings.ssid || !settings.wifiPassword[0]))) {
    web.send(400, "text/plain", "Use a 1-32 byte SSID and an 8-63 byte password, or select Open network.");
    return;
  }

  strlcpy(updated.ssid, ssid.c_str(), sizeof(updated.ssid));
  if (open || ssid.isEmpty()) {
    updated.wifiPassword[0] = '\0';
  } else if (!password.isEmpty()) {
    strlcpy(updated.wifiPassword, password.c_str(), sizeof(updated.wifiPassword));
  }
  if (saveSettings(updated)) {
    returnToSettings();
    applyWifi = true;
  }
}

bool validKey(const String& key) {
  if (key.length() != 30) {
    return false;
  }
  for (size_t index = 0; index < key.length(); ++index) {
    if (!isalnum(static_cast<unsigned char>(key[index]))) {
      return false;
    }
  }
  return true;
}

void savePush() {
  if (!authorize(true)) {
    return;
  }
  Settings updated = settings;
  String token = web.arg("token");
  String user = web.arg("user");
  token.trim();
  user.trim();
  if (web.hasArg("clear")) {
    updated.pushToken[0] = updated.pushUser[0] = '\0';
  } else if ((!token.isEmpty() && !validKey(token)) || (!user.isEmpty() && !validKey(user))) {
    web.send(400, "text/plain", "A Pushover key must contain 30 letters or digits.");
    return;
  } else {
    if (!token.isEmpty()) {
      strlcpy(updated.pushToken, token.c_str(), sizeof(updated.pushToken));
    }
    if (!user.isEmpty()) {
      strlcpy(updated.pushUser, user.c_str(), sizeof(updated.pushUser));
    }
  }
  const String thresholdText = web.arg("frostThreshold");
  char* end = nullptr;
  const double threshold = strtod(thresholdText.c_str(), &end);
  if (end == thresholdText.c_str() || *end != '\0' ||
      !isfinite(threshold) || threshold < -55.0 || threshold > 50.0) {
    web.send(400, "text/plain", "Enter a frost threshold between -55 and 50 C.");
    return;
  }
  updated.frostThreshold = lround(threshold * 100);
  updated.frostAlert = web.hasArg("frostAlert");
  updated.offlineAlert = web.hasArg("offlineAlert");
  if (saveSettings(updated)) {
    ++pushConfigVersion;
    pushTest = false;
    pushStatus = "Pushover settings saved.";
    offline.reported = frost.reported = false;
    offline.nextAttempt = frost.nextAttempt = 0;
    frost.active = gh::validTemperature(lastValidProbe) && lastValidProbe <= settings.frostThreshold;
    returnToSettings();
  }
}

void testPush() {
  if (!authorize(true)) {
    return;
  }
  if (!canSendPush()) {
    pushStatus = "A Wi-Fi connection, a synchronized clock, and both Pushover keys are required.";
  } else if (!pushBusy && !pushTest) {
    pushTest = true;
    pushStatus = "Test queued...";
  }
  returnToSettings();
}

void saveSampling() {
  if (!authorize(true)) {
    return;
  }
  const String value = web.arg("interval");
  uint16_t seconds;
  if (!RadioSettings::parseInterval(value.c_str(), seconds)) {
    web.send(400, "text/plain", "Enter an interval of 10 through 3600 seconds.");
    return;
  }
  if (!radioSettings.setInterval(seconds)) {
    web.send(500, "text/plain", "Could not save the interval to flash.");
    return;
  }
  returnToSettings();
}

void useNewPairing() {
  radio.end();
  espNowReady = false;
  radioSession = false;
  radioConnected = false;
  heardSensor = false;
  coreRssi = sensorRssi = gh::UnknownRssi;
  offline = {};
  lastContact = millis();
  startRadio();
  Serial.println("Sensor paired successfully");
}

void saveRadioPassword() {
  if (!authorize(true)) {
    return;
  }
  const String password = web.arg("radioPassword");
  if (password.length() != strlen(password.c_str()) || !RadioSettings::validPairingCode(password.c_str())) {
    web.send(400, "text/plain", "Enter 6 to 64 printable characters.");
    return;
  }
  if (!pairing.arm(radio, password.c_str())) {
    web.send(503, "text/plain", "Could not open the pairing window.");
    return;
  }
  returnToSettings();
}

const char* sensorStatus() {
  return !radioSettings.paired() ? "Sensor is unpaired" :
         !espNowReady ? "ESP-NOW unavailable" :
         offline.active ? "Sensor offline" :
         heardSensor ? "Sensor online" : "Waiting for sensor";
}

void updateDisplay() {
  static uint32_t lastRefresh;
  const uint32_t now = millis();
  if (now - lastRefresh < 500) {
    return;
  }
  lastRefresh = now;

  auto& display = M5.Display;
  static char previousClock[16]{};
  static bool clockReported = false;
  char clock[16] = "NTP pending";
  const time_t seconds = gh::unixTime();
  struct tm local{};
  if (seconds && localtime_r(&seconds, &local)) {
    strftime(clock, sizeof(clock), "%H:%M:%S", &local);
    if (ntpSynchronized.load() && !clockReported) {
      char timeWithZone[24];
      strftime(timeWithZone, sizeof(timeWithZone), "%H:%M:%S %Z", &local);
      Serial.printf("NTP synchronized: %s\n", timeWithZone);
      clockReported = true;
    }
  }
  if (strcmp(clock, previousClock) != 0) {
    constexpr int ClockWidth = 152;
    display.fillRect(display.width() - ClockWidth, 0, ClockWidth, 40, TFT_DARKGREEN);
    display.setTextSize(2);
    display.setTextColor(TFT_WHITE);
    display.setTextDatum(m5gfx::middle_right);
    display.drawString(clock, display.width() - 12, 20);
    display.setTextDatum(m5gfx::middle_left);
    strlcpy(previousClock, clock, sizeof(previousClock));
  }

  static char previous[7][40]{};
  char lines[7][40]{};
  if (wasConnected) {
    snprintf(lines[0], sizeof(lines[0]), "IP %s", WiFi.localIP().toString().c_str());
    snprintf(lines[1], sizeof(lines[1]), "Wi-Fi %ld dBm / ch %u",
             static_cast<long>(WiFi.RSSI()), currentChannel());
  } else if (apRunning) {
    snprintf(lines[0], sizeof(lines[0]), "IP %s", WiFi.softAPIP().toString().c_str());
    snprintf(lines[1], sizeof(lines[1]), "Setup %s", apName.c_str());
  } else {
    strlcpy(lines[0], "Connecting to Wi-Fi", sizeof(lines[0]));
  }
  if (!wasConnected && apRunning) {
    snprintf(lines[2], sizeof(lines[2]), "Wi-Fi key %s", setupWifiPassword.c_str());
  } else if (haveLiveReading && gh::validTemperature(latestLive.probe)) {
    snprintf(lines[2], sizeof(lines[2]), "%.2f C", latestLive.probe / 100.0);
  } else {
    strlcpy(lines[2], haveLiveReading ? "No probe" : "No reading", sizeof(lines[2]));
  }
  strlcpy(lines[3], sensorStatus(), sizeof(lines[3]));
  if (!offline.active && gh::validRssi(coreRssi)) {
    snprintf(lines[4], sizeof(lines[4]), "ESP-NOW Core2 RX %d dBm", coreRssi);
  } else {
    strlcpy(lines[4], "ESP-NOW Core2 RX --", sizeof(lines[4]));
  }
  if (!offline.active && gh::validRssi(sensorRssi)) {
    snprintf(lines[5], sizeof(lines[5]), "ESP-NOW Sensor RX %d dBm", sensorRssi);
  } else {
    strlcpy(lines[5], "ESP-NOW Sensor RX --", sizeof(lines[5]));
  }
  if (history.writable()) {
    snprintf(lines[6], sizeof(lines[6]), "%u readings saved", static_cast<unsigned>(history.size()));
  } else {
    strlcpy(lines[6], "History storage unavailable", sizeof(lines[6]));
  }

  constexpr int top[] = {43, 66, 88, 128, 154, 180, 210};
  constexpr int height[] = {21, 21, 38, 22, 22, 22, 22};
  for (size_t index = 0; index < sizeof(lines) / sizeof(lines[0]); ++index) {
    if (strcmp(lines[index], previous[index]) == 0) {
      continue;
    }
    display.setTextSize(index == 2 ? 4 : 2);
    if (display.textWidth(lines[index]) > display.width() - 24) {
      display.setTextSize(1);
    }
    display.setTextColor(index == 1 || index >= 4 ? TFT_LIGHTGREY : TFT_WHITE);
    display.fillRect(0, top[index], display.width(), height[index], TFT_BLACK);
    display.drawString(lines[index], 12, top[index] + height[index] / 2);
    strlcpy(previous[index], lines[index], sizeof(previous[index]));
  }
}

void sendHistory() {
  if (!authorize()) {
    return;
  }
  web.setContentLength(CONTENT_LENGTH_UNKNOWN);
  web.send(200, "application/json", "");
  char latest[12] = "null";
  if (haveLiveReading) {
    snprintf(latest, sizeof(latest), "%d", latestLive.probe);
  }
  char start[256];
  snprintf(start, sizeof(start),
           "{\"sensor\":\"%s\",\"storage\":%s,\"clock\":%s,\"latest\":%s,\"interval\":%u,\"rows\":[",
           sensorStatus(), history.writable() ? "true" : "false", gh::unixTime() ? "true" : "false",
           latest, radioSettings.interval());
  web.sendContent(start);
  String chunk;
  chunk.reserve(768);
  for (size_t index = 0; index < history.size() && web.client().connected(); ++index) {
    const Reading& reading = history.at(index);
    char row[64];
    snprintf(row, sizeof(row), "%s[%lu,%d,%u]", index ? "," : "",
             static_cast<unsigned long>(readingTime(reading)), reading.probe, reading.batteryMv);
    chunk += row;
    if (chunk.length() >= 640) {
      web.sendContent(chunk);
      chunk = "";
    }
  }
  chunk += "]}";
  web.sendContent(chunk);
  web.sendContent("");
}

void startWeb() {
  web.on("/", HTTP_GET, [] {
    if (authorize()) {
      sendDashboard(web);
    }
  });
  web.on("/api/history", HTTP_GET, sendHistory);
  web.on("/settings", HTTP_GET, [] {
    if (authorize()) {
      web.send(200, "text/html; charset=utf-8",
               settingsPage(csrf, settings.ssid, settings.wifiPassword[0] != 0, settings.pushToken,
                            settings.pushUser, settings.frostThreshold, settings.frostAlert,
                            settings.offlineAlert, pushStatus, radioSettings.interval(),
                            radioSettings.paired(), pairing.status()));
    }
  });
  web.on("/settings/wifi", HTTP_POST, saveWifi);
  web.on("/settings/password", HTTP_POST, saveWebPassword);
  web.on("/settings/pushover", HTTP_POST, savePush);
  web.on("/settings/test", HTTP_POST, testPush);
  web.on("/settings/sampling", HTTP_POST, saveSampling);
  web.on("/settings/radio", HTTP_POST, saveRadioPassword);
  web.begin();
}

}  // namespace

void setup() {
  Serial.begin(115200);
  setenv("TZ", CentralEurope, 1);
  tzset();
  sntp_set_time_sync_notification_cb([](timeval*) { ntpSynchronized = true; });
  auto config = M5.config();
  config.internal_imu = false;
  config.internal_rtc = false;
  config.internal_mic = false;
  config.internal_spk = false;
  config.output_power = false;
  M5.begin(config);
  M5.Display.setRotation(1);
  M5.Display.setBrightness(72);
  M5.Display.fillScreen(TFT_BLACK);
  M5.Display.fillRect(0, 0, M5.Display.width(), 40, TFT_DARKGREEN);
  M5.Display.setTextDatum(m5gfx::middle_left);
  M5.Display.setTextSize(2);
  M5.Display.setTextColor(TFT_WHITE);
  M5.Display.drawString("Greenhouse", 12, 20);

  WiFi.persistent(false);
  WiFi.mode(WIFI_STA);
  WiFi.setAutoReconnect(false);
  esp_wifi_set_country_code("NL", false);
  esp_wifi_set_ps(WIFI_PS_NONE);
  lastContact = millis();

  uint8_t mac[6]{};
  esp_read_mac(mac, ESP_MAC_WIFI_STA);
  radioSettings.begin("Gateway", "ghsettings");
  activeInterval = radioSettings.interval();
  if (!radioSettings.paired()) {
    Serial.println("ESP-NOW unpaired. Open Sensor pairing in Settings.");
  }
  char ap[24];
  snprintf(ap, sizeof(ap), "Greenhouse-%02X%02X%02X", mac[3], mac[4], mac[5]);
  apName = ap;
  gatewaySession = esp_random();
  csrf = randomHex(16);

  settingsStorage = preferences.begin("greenhouse", false, "ghsettings");
  settings.frostThreshold = 200;
  if (settingsStorage) {
    if (preferences.getBytesLength("config") == sizeof(settings)) {
      preferences.getBytes("config", &settings, sizeof(settings));
    }
    // Keep the installed recovery Wi-Fi key and the original LAN login.
    setupWifiPassword = preferences.getString("admin", "");
    if (setupWifiPassword.isEmpty()) {
      const String password = randomHex(12);
      if (preferences.putString("admin", password) == password.length()) {
        setupWifiPassword = password;
      }
    }
    webPassword = preferences.getString(gh::WebPasswordKey, "");
  }
  if (setupWifiPassword.isEmpty()) {
    Serial.println("Could not load or store the setup password");
  } else {
    Serial.printf("Setup Wi-Fi %s; Wi-Fi key %s\n", apName.c_str(), setupWifiPassword.c_str());
  }
  Serial.printf("PSRAM: %u bytes\n", ESP.getPsramSize());
  if (!history.begin()) {
    Serial.println("Could not open history storage");
  } else {
    Serial.printf("History loaded: %u readings\n", static_cast<unsigned>(history.size()));
  }
  for (size_t index = history.size(); index != 0; --index) {
    if (history.at(index - 1).live) {
      latestLive = history.at(index - 1);
      haveLiveReading = true;
      break;
    }
  }
  if (!pushover.begin()) {
    pushStatus = "Could not start the Pushover worker.";
  }
  startWeb();
  connectWifi();
}

void loop() {
  if (radioSettings.pollSerial()) {
    Serial.flush();
    ESP.restart();
  }
  serviceWifi();
  char code[MaxPairingCodeLength + 1]{};
  if (radioSettings.takePairingCode(code)) {
    Serial.println(pairing.arm(radio, code) ? "Pairing window open" : "Could not open pairing window");
    memset(code, 0, sizeof(code));
  }
  if (pairing.service(radio, radioSettings, currentChannel())) {
    useNewPairing();
  }
  serviceRadio();
  web.handleClient();
  servicePushover();
  updateDisplay();
  delay(2);
}
