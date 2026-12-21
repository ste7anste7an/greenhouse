#include <Arduino.h>
#include <DNSServer.h>
#ifdef GREENHOUSE_CYD_PROXY
#include <driver/gpio.h>
#include <driver/ledc.h>
#include "CydDisplay.h"
#elif !defined(GREENHOUSE_ZIGBEE_SENSOR)
#include <M5Unified.h>
#endif
#include <Preferences.h>
#include <WebServer.h>
#include <WiFi.h>
#include <atomic>
#include <esp_sntp.h>
#include <esp_timer.h>
#include <esp_wifi.h>
#include <math.h>
#include <mbedtls/platform_util.h>

#include "Greenhouse.h"
#include "History.h"
#include "Pages.h"
#include "RadioSettings.h"
#if !defined(GREENHOUSE_BLE_SENSOR) && !defined(GREENHOUSE_ZIGBEE_SENSOR)
#define GREENHOUSE_ESPNOW_SENSOR
#include "PairingSetup.h"
#include "SecureRadio.h"
#endif
#include "Pushover.h"
#include "WebLogin.h"
#ifdef GREENHOUSE_BLE_SENSOR
#include "BleThermometers.h"
#elif defined(GREENHOUSE_ZIGBEE_SENSOR)
#include <ESPmDNS.h>
#include "ZigbeeThermometer.h"
#include <esp_mac.h>
#include <esp_random.h>
#include <esp_system.h>
#include <strings.h>
#endif
#ifdef GREENHOUSE_DISABLE_BROWNOUT
#include <esp_private/brownout.h>
#endif

namespace {

constexpr uint32_t ConnectTimeout = 15000;
constexpr uint32_t ReconnectDelay = 60000;
#ifndef GREENHOUSE_ESPNOW_SENSOR
constexpr wifi_ps_type_t WifiPowerSave = WIFI_PS_MIN_MODEM;
#else
constexpr wifi_ps_type_t WifiPowerSave = WIFI_PS_NONE;
#endif
constexpr uint32_t RadioSessionTimeout = 7000;
#ifndef GREENHOUSE_ZIGBEE_SENSOR
constexpr char Realm[] = "Greenhouse";
#endif
constexpr char CentralEurope[] = "CET-1CEST,M3.5.0,M10.5.0/3";

struct Settings {
  char ssid[33];
  char wifiPassword[64];
  char pushToken[31];
  char pushUser[31];
  int16_t lowerLimit;
  bool lowerAlert;
  bool offlineAlert;
  int16_t upperLimit;
  bool upperAlert;
};

constexpr size_t LegacySettingsSize = offsetof(Settings, upperLimit);
static_assert(LegacySettingsSize == 164, "Previous gateway settings layout changed");
constexpr int16_t DefaultUpperLimit = 3500;

struct Alarm {
  bool active = false;
  bool reported = false;
  uint32_t nextAttempt = 0;
};

Preferences preferences;
#ifdef GREENHOUSE_CYD_PROXY
CydDisplay proxyDisplay;
constexpr int ButtonX = 12;
constexpr int ButtonY = 201;
constexpr int ButtonWidth = 142;
constexpr int ButtonHeight = 32;
constexpr int FactoryResetPin = 0;
constexpr uint32_t FactoryResetWindow = 3000;
constexpr uint32_t FactoryResetHold = 2500;
constexpr uint32_t ScreenTimeout = 10000;
constexpr uint8_t ScreenBrightness = 128;
struct RgbChannel {
  gpio_num_t pin;
  ledc_channel_t channel;
  uint8_t shift;
};
constexpr RgbChannel RgbChannels[] = {
    {GPIO_NUM_4, LEDC_CHANNEL_0, 16},
    {GPIO_NUM_16, LEDC_CHANNEL_1, 8},
    {GPIO_NUM_17, LEDC_CHANNEL_2, 0},
};
// Keep the RGB PWM on a separate timer bank from the LCD backlight.
constexpr ledc_mode_t LedPwmMode = LEDC_LOW_SPEED_MODE;
constexpr ledc_timer_t LedPwmTimer = LEDC_TIMER_0;
constexpr uint64_t LedFlashDurationUs = 200000;
constexpr char TemperatureLedKey[] = "alarmLed";
TemperatureLedSettings temperatureLedSettings;
static_assert(sizeof(TemperatureLedSettings) == 8, "Alarm LED settings layout changed");
esp_timer_handle_t ledOffTimer;
uint32_t startupAt;
uint32_t resetPressedAt;
bool resetButtonHeld;
bool resetWindowClosed;
uint32_t lastScreenTouch;
bool screenAwake = true;
#elif !defined(GREENHOUSE_ZIGBEE_SENSOR)
auto& proxyDisplay = M5.Display;
#endif
WebServer web(80);
DNSServer setupDns;
History history;
Pushover pushover;
RadioSettings radioSettings;
#ifdef GREENHOUSE_ESPNOW_SENSOR
SecureRadio radio;
GatewayPairing pairing;
#elif defined(GREENHOUSE_BLE_SENSOR)
constexpr char BleAddressKey[] = "bleSensor";
constexpr uint32_t BleReadingTimeout = 5 * 60 * 1000;
constexpr uint8_t NoBleAddress[6]{};
uint8_t bleAddress[6]{};
uint16_t bleSequence;
uint32_t lastBleLog;
bool haveBleLog;
uint16_t bleHumidity = gh::InvalidHumidity;
#else
constexpr char ZigbeeAddressKey[] = "zigbeeSensor";
constexpr uint32_t ZigbeeLogSettleMs = 2000;
uint8_t zigbeeAddress[8]{};
gh::ZigbeeReading zigbeeReading;
uint32_t lastZigbeeLog;
uint16_t zigbeeSequence;
bool haveZigbeeLog;
bool zigbeeLogPending;
bool rebootForWifi;
uint32_t wifiChangedAt;
bool mdnsRunning;
bool zigbeeUsbOffline;
bool zigbeeUsbPairRequested;
uint32_t zigbeeUsbPairRequestedAt;
constexpr uint32_t ZigbeeUsbStartupTimeout = 30000;
#endif
Settings settings{};
char installationName[sizeof(gh::SetupWifi::ssid)];
const gh::SetupWifi& setupWifi = radioSettings.setupWifi();
#ifndef GREENHOUSE_ZIGBEE_SENSOR
String webPassword;
#endif
String csrf;
String apName;
String pushStatus = "No message sent yet.";
bool settingsStorage;
#ifdef GREENHOUSE_ESPNOW_SENSOR
bool espNowReady;
bool radioSession;
bool radioConnected;
uint32_t radioActivity;
uint16_t activeInterval = gh::Interval;
int8_t sensorRssi = gh::UnknownRssi;
#endif
bool apRunning;
#ifndef GREENHOUSE_ZIGBEE_SENSOR
bool qrVisible;
gh::SetupTarget qrTarget = gh::SetupTarget::Proxy;
#endif
bool wasConnected;
bool connecting;
bool applyWifi;
bool applySetupWifi;
uint32_t setupWifiChangedAt;
bool pushBusy;
bool pushTest;
uint8_t lastWifiChannel = gh::DefaultChannel;
uint32_t attemptStarted;
uint32_t lastAttempt;
uint32_t gatewaySession;
uint32_t pushConfigVersion;
uint32_t lastContact;
bool heardSensor;
#ifndef GREENHOUSE_ZIGBEE_SENSOR
std::atomic<bool> ntpSynchronized{false};
#endif
Alarm offline;
Alarm lowTemperature;
Alarm highTemperature;
int16_t lastValidProbe = gh::InvalidTemperature;
#ifndef GREENHOUSE_ZIGBEE_SENSOR
int8_t coreRssi = gh::UnknownRssi;
#endif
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
#ifdef GREENHOUSE_ESPNOW_SENSOR
  if (!espNowReady) {
    if (radioSettings.paired()) {
      espNowReady = radio.begin(radioSettings.pairing(), true);
      Serial.println(espNowReady ? "ESP-NOW receiver ready" : "ESP-NOW initialization failed");
    } else {
      radio.open();
    }
  }
#elif defined(GREENHOUSE_ZIGBEE_SENSOR)
  if (WiFi.status() == WL_CONNECTED && gh::zigbeeState() == gh::ZigbeeState::Idle) {
    gh::beginZigbee(zigbeeAddress, currentChannel());
  }
#endif
}

void startAccessPoint() {
  if (apRunning) {
    return;
  }
#ifdef GREENHOUSE_ZIGBEE_SENSOR
  if (gh::zigbeeState() != gh::ZigbeeState::Idle) {
    return;
  }
#endif
  const char* key = gh::validSetupWifi(setupWifi) ? setupWifi.key : gh::DefaultSetupWifiPassword;
  apRunning = WiFi.softAP(apName.c_str(), key, lastWifiChannel);
  if (apRunning) {
    setupDns.setTTL(0);
    setupDns.start(53, "*", WiFi.softAPIP());
    Serial.printf("Setup Wi-Fi: %s, http://%s/\r\n", apName.c_str(), WiFi.softAPIP().toString().c_str());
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
#ifdef GREENHOUSE_ZIGBEE_SENSOR
  if (zigbeeUsbOffline) {
    return;
  }
  if (rebootForWifi && millis() - wifiChangedAt >= 500) {
    ESP.restart();
  }
#endif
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
        setupDns.stop();
        WiFi.softAPdisconnect(true);
        apRunning = false;
      }
      esp_wifi_set_ps(WifiPowerSave);
      configTzTime(CentralEurope, "europe.pool.ntp.org", "pool.ntp.org", "time.cloudflare.com");
#ifdef GREENHOUSE_ZIGBEE_SENSOR
      if (!mdnsRunning && (mdnsRunning = MDNS.begin(installationName))) {
        MDNS.addService("http", "tcp", 80);
      }
#endif
      Serial.printf("Gateway: http://%s/ on Wi-Fi channel %u\r\n",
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

void checkTemperatureLimits() {
  const bool valid = gh::validTemperature(lastValidProbe);
  lowTemperature.active = valid && lastValidProbe < settings.lowerLimit;
  highTemperature.active = valid && lastValidProbe > settings.upperLimit;
}

const char* temperatureAlarm() {
  if (settings.lowerAlert && lowTemperature.active) {
    return "Below lower limit";
  }
  if (settings.upperAlert && highTemperature.active) {
    return "Above upper limit";
  }
  return "";
}

void updateTemperature(int16_t temperature) {
  if (lastValidProbe != temperature) {
    lastValidProbe = temperature;
    checkTemperatureLimits();
  }
}

#ifdef GREENHOUSE_ESPNOW_SENSOR
void processReading(const gh::Data& data) {
  const uint32_t now = gh::unixTime();
  const int8_t proxyRssi = radio.rssi();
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
    if (reading.isLive()) {
      latestLive = reading;
      haveLiveReading = true;
      coreRssi = proxyRssi;
      sensorRssi = gh::UnknownRssi;
      if (gh::validTemperature(reading.probe)) {
        updateTemperature(reading.probe);
      }
    }
  }

  heardSensor = true;
  lastContact = millis();
  offline.active = false;
  const gh::Ack reply{
      {gh::Magic, gh::Version, gh::AckType, gh::Node, data.header.sequence, data.header.session},
      currentChannel(), radioSettings.interval(), now};
  uint8_t response[sizeof(gh::AckWithSetupWifi) + sizeof(proxyRssi)];
  size_t replySize = sizeof(reply);
  memcpy(response, &reply, replySize);
  if (data.ageSeconds == 0 && (data.flags & gh::RequestSetupWifi) && gh::validSetupWifi(setupWifi)) {
    memcpy(response + replySize, &setupWifi, sizeof(setupWifi));
    replySize += sizeof(setupWifi);
  }
  if (data.ageSeconds == 0 && (data.flags & gh::RequestProxyRssi)) {
    memcpy(response + replySize, &proxyRssi, sizeof(proxyRssi));
    replySize += sizeof(proxyRssi);
  }
  const int written = radio.write(response, replySize);
  mbedtls_platform_zeroize(response, sizeof(response));
  if (written == static_cast<int>(replySize)) {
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
      Serial.printf("ESP-NOW RX proxy %d dBm, sensor %d dBm\n", coreRssi, sensorRssi);
    }
  } else if (length <= 0 && !SecureRadio::waiting(length)) {
    resetRadioSession(false);
  }
}

#elif defined(GREENHOUSE_BLE_SENSOR)
bool bleConfigured() {
  return memcmp(bleAddress, NoBleAddress, sizeof(bleAddress)) != 0;
}

void serviceBle() {
  if (!bleConfigured() || gh::bleScanState() != gh::BleScanState::Scanning) {
    return;
  }
  gh::BleThermometer device;
  const bool found = gh::readBleThermometer(bleAddress, device);
  const uint32_t now = millis();
  if (!found || !gh::validTemperature(device.temperature) || now - device.temperatureAt >= BleReadingTimeout) {
    offline.active = now - lastContact >= BleReadingTimeout;
    coreRssi = found && now - device.seenAt < BleReadingTimeout ? device.rssi : gh::UnknownRssi;
    if (offline.active) {
      haveLiveReading = false;
      bleHumidity = gh::InvalidHumidity;
    }
    return;
  }

  lastContact = device.temperatureAt;
  heardSensor = true;
  offline.active = false;
  coreRssi = device.rssi;
  bleHumidity = now - device.humidityAt < BleReadingTimeout ? device.humidity : gh::InvalidHumidity;
  const uint8_t humidity = bleHumidity == gh::InvalidHumidity ? 0 : (bleHumidity + 50) / 100 + 1;
  latestLive = {gatewaySession, gatewaySession, gh::unixTime(), static_cast<int32_t>(esp_timer_get_time() / 1000000),
                bleSequence, device.temperature, 0, Reading::liveFlags(device.batteryPercent), humidity};
  haveLiveReading = true;
  updateTemperature(device.temperature);
  if (!haveBleLog || now - lastBleLog >= radioSettings.interval() * 1000UL) {
    haveBleLog = true;
    lastBleLog = now;
    if (history.append(latestLive)) {
      ++bleSequence;
    }
  }
}
#else
void serviceZigbee() {
  gh::ZigbeeReading report;
  if (gh::readZigbee(report)) {
    if (memcmp(zigbeeAddress, report.ieee, sizeof(zigbeeAddress)) != 0) {
      if (!settingsStorage || preferences.putBytes(ZigbeeAddressKey, report.ieee, sizeof(report.ieee)) != sizeof(report.ieee)) {
        Serial.println("Could not save the Aqara sensor address");
        return;
      }
      memcpy(zigbeeAddress, report.ieee, sizeof(zigbeeAddress));
      gh::acceptZigbeeSensor(zigbeeAddress);
      heardSensor = false;
      haveLiveReading = false;
      zigbeeLogPending = false;
      updateTemperature(gh::InvalidTemperature);
      lastContact = millis();
      Serial.println("Aqara WSDCGQ11LM paired");
    }

    zigbeeReading = report;
    if (gh::validTemperature(report.temperature)) {
      lastContact = report.temperatureAt;
      heardSensor = true;
      updateTemperature(report.temperature);
      latestLive = {gatewaySession, gatewaySession, gh::unixTime(),
                    static_cast<int32_t>(esp_timer_get_time() / 1000000), zigbeeSequence,
                    report.temperature, report.batteryMv,
                    Reading::liveFlags(static_cast<uint8_t>(report.batteryPercent)),
                    report.humidity == gh::ZigbeeUnknownHumidity ? uint8_t{0} :
                        static_cast<uint8_t>((report.humidity + 50) / 100 + 1),
                    report.pressure, report.humidity};
      zigbeeLogPending = true;
    }
  }

  const uint32_t now = millis();
  offline.active = gh::hasZigbeeSensor(zigbeeAddress) && now - lastContact >= gh::ZigbeeReadingTimeout;
  haveLiveReading = heardSensor && !offline.active;
  if (haveLiveReading && zigbeeLogPending && now - zigbeeReading.lastReport >= ZigbeeLogSettleMs &&
      (!haveZigbeeLog || now - lastZigbeeLog >= radioSettings.interval() * 1000UL)) {
    haveZigbeeLog = true;
    lastZigbeeLog = now;
    latestLive.sequence = zigbeeSequence;
    if (history.append(latestLive)) {
      ++zigbeeSequence;
      zigbeeLogPending = false;
    }
  }
}
#endif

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

bool alarmDue(const Alarm& alarm, uint32_t now) {
  return alarm.active != alarm.reported &&
         (alarm.nextAttempt == 0 || static_cast<int32_t>(now - alarm.nextAttempt) >= 0);
}

void queueTemperatureAlarm(PushKind kind, const Alarm& alarm, int16_t limit) {
  const bool lower = kind == PushKind::BelowLimit;
  const char* change = lower ? "lower-temperature alarm" : "upper-temperature alarm";
  if (!alarm.active) {
    change = lower ? "lower-temperature alarm cleared" : "upper-temperature alarm cleared";
  }
  char message[128];
  snprintf(message, sizeof(message), "Greenhouse %s. Probe %.2f C (limit %.2f C).",
           change, lastValidProbe / 100.0, limit / 100.0);
  queuePush(kind, alarm.active, message);
}

void servicePushover() {
  const uint32_t now = millis();
#ifdef GREENHOUSE_ESPNOW_SENSOR
  if (radioSettings.paired() && now - lastContact >= 3000UL * activeInterval) {
    offline.active = true;
  }
#endif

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
        Alarm& alarm = result.kind == PushKind::Offline ? offline :
                       result.kind == PushKind::BelowLimit ? lowTemperature : highTemperature;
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

  if (settings.offlineAlert && alarmDue(offline, now)) {
    queuePush(PushKind::Offline, offline.active,
#ifdef GREENHOUSE_BLE_SENSOR
              offline.active ? "No greenhouse Bluetooth temperature received in five minutes."
#elif defined(GREENHOUSE_ZIGBEE_SENSOR)
              offline.active ? "No greenhouse Zigbee temperature received in three hours."
#else
              offline.active ? "No greenhouse readings received in three sampling intervals."
#endif
                             : "The greenhouse sensor is back online.");
  } else if (settings.lowerAlert && alarmDue(lowTemperature, now)) {
    queueTemperatureAlarm(PushKind::BelowLimit, lowTemperature, settings.lowerLimit);
  } else if (settings.upperAlert && alarmDue(highTemperature, now)) {
    queueTemperatureAlarm(PushKind::AboveLimit, highTemperature, settings.upperLimit);
  }
}

bool viaSetupWifi() {
  return apRunning && WiFi.status() != WL_CONNECTED && web.client().localIP() == WiFi.softAPIP();
}

bool authorize(bool post = false) {
#ifdef GREENHOUSE_ZIGBEE_SENSOR
  web.sendHeader("Cache-Control", "no-store");
  if (post && web.arg("csrf") != csrf) {
    web.send(403, "text/plain", "Open Settings again and retry.");
    return false;
  }
  return true;
#else
  const char* password = webPassword.isEmpty() ? gh::DefaultSetupLogin : webPassword.c_str();
  return gh::authorizeWeb(web, Realm, password, post ? &csrf : nullptr);
#endif
}

#ifndef GREENHOUSE_ZIGBEE_SENSOR
void saveWebPassword() {
  if (!authorize(true)) {
    return;
  }
  const String password = web.arg("newPassword");
  if (!gh::validWebPassword(password)) {
    web.send(400, "text/plain", "Use 8 to 64 printable characters, or admin to restore the default web login.");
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
#endif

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

void saveSetupWifiPassword() {
  if (!authorize(true)) {
    return;
  }
  const String password = web.arg("setupPassword");
  if (password.length() != strlen(password.c_str()) || !gh::validSetupWifiPassword(password.c_str())) {
    web.send(400, "text/plain", "Use 8 to 32 printable characters for setup Wi-Fi.");
    return;
  }
  gh::SetupWifi updated{};
  strlcpy(updated.ssid, gh::validSetupWifi(setupWifi) ? setupWifi.ssid : installationName, sizeof(updated.ssid));
  strlcpy(updated.key, password.c_str(), sizeof(updated.key));
  const bool changed = strcmp(setupWifi.key, updated.key) != 0;
  if (!radioSettings.setSetupWifi(updated)) {
    web.send(500, "text/plain", "Could not save the setup Wi-Fi password.");
    return;
  }
  if (changed) {
    applySetupWifi = true;
    setupWifiChangedAt = millis();
  }
  if (changed && viaSetupWifi()) {
    web.send(200, "text/plain", "Saved. Reconnect to setup Wi-Fi with the new password and open http://192.168.4.1/.");
  } else {
    returnToSettings();
  }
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
#ifdef GREENHOUSE_ZIGBEE_SENSOR
    if (viaSetupWifi() && settings.ssid[0]) {
      web.send(200, "text/plain", String("Wi-Fi saved. Join your home Wi-Fi and open http://") +
                                  installationName + ".local/ . If needed, find the FireBeetle IP in your router.");
    } else {
      returnToSettings();
    }
    // The setup access point and the coordinator run at different stages.
    if (gh::zigbeeState() != gh::ZigbeeState::Idle) {
      wifiChangedAt = millis();
      rebootForWifi = true;
      return;
    }
#else
    returnToSettings();
#endif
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
  updated.offlineAlert = web.hasArg("offlineAlert");
  if (saveSettings(updated)) {
    ++pushConfigVersion;
    pushTest = false;
    pushStatus = "Pushover settings saved.";
    offline.reported = lowTemperature.reported = highTemperature.reported = false;
    offline.nextAttempt = lowTemperature.nextAttempt = highTemperature.nextAttempt = 0;
    returnToSettings();
  }
}

bool readTemperatureLimit(const String& text, int16_t& limit) {
  const char* begin = text.c_str();
  char* end = nullptr;
  const double value = strtod(begin, &end);
  if (end == begin || end != begin + text.length() || !isfinite(value) || value < -55.0 || value > 125.0) {
    return false;
  }
  limit = lround(value * 100);
  return true;
}

void saveTemperatureLimits() {
  if (!authorize(true)) {
    return;
  }
  Settings updated = settings;
  if (!readTemperatureLimit(web.arg("lowerLimit"), updated.lowerLimit) ||
      !readTemperatureLimit(web.arg("upperLimit"), updated.upperLimit) ||
      updated.lowerLimit >= updated.upperLimit) {
    web.send(400, "text/plain", "Enter limits from -55 to 125 C with the lower limit below the upper limit.");
    return;
  }
  updated.lowerAlert = web.hasArg("lowerAlert");
  updated.upperAlert = web.hasArg("upperAlert");
  if (saveSettings(updated)) {
    ++pushConfigVersion;
    lowTemperature = {};
    highTemperature = {};
    checkTemperatureLimits();
    returnToSettings();
  }
}

#ifdef GREENHOUSE_CYD_PROXY
bool validTemperatureLedSettings(const TemperatureLedSettings& led) {
  return led.enabled <= 1 && led.color <= 0xffffff &&
         led.brightness >= 1 && led.brightness <= MaxTemperatureLedBrightness &&
         led.periodSeconds >= 1 && led.periodSeconds <= MaxTemperatureLedPeriod;
}

unsigned long readLedNumber(const String& text) {
  return strspn(text.c_str(), "0123456789") == text.length() ? strtoul(text.c_str(), nullptr, 10) : 0;
}

void saveTemperatureLedSettings() {
  if (!authorize(true)) {
    return;
  }
  const String color = web.arg("ledColor");
  const unsigned long brightness = readLedNumber(web.arg("ledBrightness"));
  const unsigned long period = readLedNumber(web.arg("ledPeriod"));
  if (color.length() != 7 || color[0] != '#' || strspn(color.c_str() + 1, "0123456789abcdefABCDEF") != 6 ||
      brightness < 1 || brightness > MaxTemperatureLedBrightness || period < 1 || period > MaxTemperatureLedPeriod) {
    web.send(400, "text/plain", "Choose an RGB color, brightness from 1 to 100%, and a period from 1 to 3600 seconds.");
    return;
  }
  TemperatureLedSettings updated;
  updated.color = strtoul(color.c_str() + 1, nullptr, 16);
  updated.periodSeconds = period;
  updated.brightness = brightness;
  updated.enabled = web.hasArg("ledEnabled");
  if (!settingsStorage || preferences.putBytes(TemperatureLedKey, &updated, sizeof(updated)) != sizeof(updated)) {
    web.send(500, "text/plain", "Could not save the LED settings.");
    return;
  }
  temperatureLedSettings = updated;
  returnToSettings();
}
#endif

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

#ifdef GREENHOUSE_ESPNOW_SENSOR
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
#elif defined(GREENHOUSE_BLE_SENSOR)
void formatBleAddress(const uint8_t* address, char (&text)[18]) {
  snprintf(text, sizeof(text), "%02X:%02X:%02X:%02X:%02X:%02X",
           address[0], address[1], address[2], address[3], address[4], address[5]);
}

String bluetoothSettings() {
  String page = F("<section id=\"bluetooth-sensor\"><h2>Bluetooth sensor</h2>"
                  "<p>Select your MJ_HT_V1 (LYWSDCGQ) monitor from the devices in range.</p>"
                  "<form method=\"post\" action=\"/settings/bluetooth\"><input type=\"hidden\" name=\"csrf\" value=\"");
  page += csrf;
  page += F("\"><label for=\"bleAddress\">Monitor</label><select name=\"bleAddress\" id=\"bleAddress\">"
            "<option value=\"\">None</option>");
  gh::BleThermometer devices[gh::BleDiscoveryCapacity];
  gh::nearbyBleThermometers(devices);
  const uint32_t now = millis();
  bool selectedListed = false;
  size_t nearby = 0;
  for (const auto& device : devices) {
    if (!device.detected || now - device.seenAt >= BleReadingTimeout) {
      continue;
    }
    ++nearby;
    const bool selected = memcmp(bleAddress, device.address, sizeof(bleAddress)) == 0;
    selectedListed |= selected;
    char address[18];
    formatBleAddress(device.address, address);
    page += F("<option value=\"");
    page += address;
    page += F("\"");
    if (selected) {
      page += F(" selected");
    } else if (device.encrypted) {
      page += F(" disabled");
    }
    page += F(">MJ_HT_V1 ");
    page += address;
    if (gh::validRssi(device.rssi)) {
      page += F(" · ");
      page += String(static_cast<int>(device.rssi));
      page += F(" dBm");
    }
    if (device.encrypted) {
      page += F(" · Encrypted");
    }
    page += F("</option>");
  }
  if (bleConfigured() && !selectedListed) {
    char address[18];
    formatBleAddress(bleAddress, address);
    page += F("<option selected value=\"");
    page += address;
    page += F("\">");
    page += address;
    page += F(" · Out of range</option>");
  }
  page += F("</select><button>Use this monitor</button></form>");
  if (gh::bleScanState() == gh::BleScanState::Failed) {
    page += F("<p>Bluetooth scanning failed.</p>");
  } else if (nearby == 0) {
    page += F("<p>No monitors seen yet. Keep the monitor near the CYD and refresh after a few seconds.</p>");
  }
  page += F("<form method=\"get\" action=\"/settings#bluetooth-sensor\">"
            "<button>Refresh Bluetooth list</button></form></section>");
  return page;
}

void saveBluetoothSensor() {
  if (!authorize(true)) {
    return;
  }
  const String value = web.arg("bleAddress");
  char current[18];
  formatBleAddress(bleAddress, current);
  if (value == current || (value.isEmpty() && !bleConfigured())) {
    returnToSettings();
    return;
  }
  uint8_t updated[6]{};
  if (!value.isEmpty()) {
    gh::BleThermometer devices[gh::BleDiscoveryCapacity];
    gh::nearbyBleThermometers(devices);
    const uint32_t now = millis();
    for (const auto& device : devices) {
      if (device.detected && !device.encrypted && now - device.seenAt < BleReadingTimeout) {
        char address[18];
        formatBleAddress(device.address, address);
        if (value == address) {
          memcpy(updated, device.address, sizeof(updated));
          break;
        }
      }
    }
    if (memcmp(updated, NoBleAddress, sizeof(updated)) == 0) {
      web.send(400, "text/plain", "Refresh Settings and choose a monitor that is in range.");
      return;
    }
  }
  if (!settingsStorage || preferences.putBytes(BleAddressKey, updated, sizeof(updated)) != sizeof(updated)) {
    web.send(500, "text/plain", "Could not save the Bluetooth monitor.");
    return;
  }
  memcpy(bleAddress, updated, sizeof(updated));
  gh::followBleThermometer(bleAddress);
  heardSensor = haveLiveReading = haveBleLog = false;
  bleHumidity = gh::InvalidHumidity;
  lastValidProbe = gh::InvalidTemperature;
  coreRssi = gh::UnknownRssi;
  offline = lowTemperature = highTemperature = {};
  ++pushConfigVersion;
  lastContact = millis();
  returnToSettings();
}
#else
void startZigbeePairing() {
  if (!authorize(true)) {
    return;
  }
  if (!gh::openZigbeePairing()) {
    web.send(503, "text/plain", "Zigbee is unavailable. Connect the FireBeetle to home Wi-Fi and retry.");
    return;
  }
  returnToSettings();
}
#endif

const char* sensorStatus() {
#ifdef GREENHOUSE_BLE_SENSOR
  return gh::bleScanState() == gh::BleScanState::Failed ? "Bluetooth unavailable" :
         !bleConfigured() ? "Select Bluetooth sensor" :
         offline.active ? "Bluetooth sensor offline" :
         heardSensor ? "Bluetooth sensor online" : "Waiting for Bluetooth readings";
#elif defined(GREENHOUSE_ZIGBEE_SENSOR)
  switch (gh::zigbeeState()) {
    case gh::ZigbeeState::Idle: return "Connect to home Wi-Fi or start Zigbee over USB";
    case gh::ZigbeeState::Starting: return "Starting Zigbee coordinator";
    case gh::ZigbeeState::Failed: return "Zigbee coordinator unavailable";
    case gh::ZigbeeState::Ready: break;
  }
  return gh::zigbeePairingOpen() ? (gh::zigbeeDeviceAnnounced() ? "Zigbee device joined, checking model" :
                                   "Zigbee pairing is open, waiting for the Aqara") :
         !gh::hasZigbeeSensor(zigbeeAddress) ? "Pair an Aqara sensor in Settings" :
         offline.active ? "Aqara sensor offline" :
         heardSensor ? "Aqara sensor online" : "Paired, waiting for an Aqara temperature report";
#else
  return !radioSettings.paired() ? "Sensor is unpaired" :
         !espNowReady ? "ESP-NOW unavailable" :
         offline.active ? "Sensor offline" :
         heardSensor ? "Sensor online" : "Waiting for sensor";
#endif
}

#ifndef GREENHOUSE_ZIGBEE_SENSOR
constexpr int HeaderHeight = 50;

#ifdef GREENHOUSE_CYD_PROXY
bool latestTemperatureOutsideLimits() {
  return haveLiveReading && gh::validTemperature(latestLive.probe) &&
         (latestLive.probe < settings.lowerLimit || latestLive.probe > settings.upperLimit);
}

void setTemperatureLed(uint32_t color, uint8_t brightness) {
  for (const auto& channel : RgbChannels) {
    const uint32_t component = (color >> channel.shift) & 0xff;
    const uint32_t duty = (component * brightness + 50) / 100;
    ledc_set_duty_and_update(LedPwmMode, channel.channel, duty, 0);
  }
}

void beginTemperatureLed() {
  for (const auto& channel : RgbChannels) {
    gpio_set_level(channel.pin, 1);
    gpio_set_direction(channel.pin, GPIO_MODE_OUTPUT);
  }
  ledc_timer_config_t pwm{};
  pwm.speed_mode = LedPwmMode;
  pwm.timer_num = LedPwmTimer;
  pwm.duty_resolution = LEDC_TIMER_8_BIT;
  pwm.freq_hz = 2000;
  pwm.clk_cfg = LEDC_AUTO_CLK;
  if (ledc_timer_config(&pwm) != ESP_OK) {
    Serial.println("Could not start the RGB LED PWM timer");
    return;
  }
  for (const auto& channel : RgbChannels) {
    ledc_channel_config_t output{};
    output.gpio_num = channel.pin;
    output.speed_mode = LedPwmMode;
    output.channel = channel.channel;
    output.timer_sel = LedPwmTimer;
    output.flags.output_invert = 1;  // The CYD LED has a common anode.
    if (ledc_channel_config(&output) != ESP_OK) {
      Serial.println("Could not start an RGB LED output");
      return;
    }
  }
  // ESP-IDF 4 requires the fade service for ledc_set_duty_and_update().
  const esp_err_t fadeStatus = ledc_fade_func_install(0);
  if (fadeStatus != ESP_OK && fadeStatus != ESP_ERR_INVALID_STATE) {
    Serial.printf("Could not initialize RGB LED duty updates: %s\n", esp_err_to_name(fadeStatus));
    return;
  }
  esp_timer_create_args_t offTimer{};
  offTimer.callback = [](void*) { setTemperatureLed(0, 0); };
  offTimer.name = "temperature-led";
  if (esp_timer_create(&offTimer, &ledOffTimer) != ESP_OK) {
    Serial.println("Could not start the RGB LED flash timer");
  }
}

void serviceTemperatureLed() {
  if (!ledOffTimer) {
    return;
  }
  static bool alarmLedActive;
  static uint32_t lastFlash;
  const bool shouldFlash = temperatureLedSettings.enabled && heardSensor && !offline.active &&
                           latestLive.gatewaySession == gatewaySession && latestTemperatureOutsideLimits();
  if (!shouldFlash && alarmLedActive) {
    esp_timer_stop(ledOffTimer);
    setTemperatureLed(0, 0);
  }
  const uint32_t now = millis();
  if (shouldFlash && (!alarmLedActive || now - lastFlash >= temperatureLedSettings.periodSeconds * 1000UL)) {
    setTemperatureLed(temperatureLedSettings.color, temperatureLedSettings.brightness);
    if (esp_timer_start_once(ledOffTimer, LedFlashDurationUs) != ESP_OK) {
      setTemperatureLed(0, 0);
    }
    lastFlash = now;
  }
  alarmLedActive = shouldFlash;
}

void drawTouchButton(int x, int width, const char* label) {
  proxyDisplay.fillRoundRect(x, ButtonY, width, ButtonHeight, 5, TFT_DARKGREEN);
  proxyDisplay.setTextColor(TFT_WHITE);
  proxyDisplay.setTextSize(2);
  proxyDisplay.setTextDatum(lgfx::middle_center);
  proxyDisplay.drawString(label, x + width / 2, ButtonY + ButtonHeight / 2);
  proxyDisplay.setTextDatum(lgfx::middle_left);
}

void updateHeaderTemperature(uint32_t now, bool redraw) {
  static char previousTemperature[16]{};
  static bool wasOutOfRange;
  static bool previousRed;
  static uint32_t blinkStarted;

  const bool valid = haveLiveReading && gh::validTemperature(latestLive.probe);
  const bool outOfRange = latestTemperatureOutsideLimits();
  if (outOfRange && !wasOutOfRange) {
    blinkStarted = now;
  }
  wasOutOfRange = outOfRange;
  const bool red = outOfRange && ((now - blinkStarted) / 1000) % 2 == 0;

  char temperature[16];
  if (valid) {
    snprintf(temperature, sizeof(temperature), "%.2f C", latestLive.probe / 100.0);
  } else {
    strlcpy(temperature, haveLiveReading ? "No probe" : "No reading", sizeof(temperature));
  }
  if (!redraw && red == previousRed && strcmp(temperature, previousTemperature) == 0) {
    return;
  }

  auto& display = proxyDisplay;
  const int left = display.width() / 2;
  display.fillRect(left, 0, display.width() - left, HeaderHeight, red ? TFT_RED : TFT_DARKGREEN);
  display.setTextSize(valid ? 3 : 2);
  display.setTextColor(TFT_WHITE);
  display.setTextDatum(lgfx::middle_right);
  display.drawString(temperature, display.width() - 12, HeaderHeight / 2);
  display.setTextDatum(lgfx::middle_left);
  strlcpy(previousTemperature, temperature, sizeof(previousTemperature));
  previousRed = red;
}
#endif

void drawStatusHeader() {
  auto& display = proxyDisplay;
  display.fillScreen(TFT_BLACK);
  display.fillRect(0, 0, display.width(), HeaderHeight, TFT_DARKGREEN);
  display.setTextDatum(lgfx::middle_left);
  display.setTextSize(2);
  display.setTextColor(TFT_WHITE);
  display.drawString("Greenhouse", 12, 13);
#ifdef GREENHOUSE_CYD_PROXY
#ifdef GREENHOUSE_BLE_SENSOR
  drawTouchButton(ButtonX, display.width() - 2 * ButtonX, "Proxy QR");
#else
  drawTouchButton(ButtonX, ButtonWidth, "Proxy QR");
  drawTouchButton(display.width() - ButtonX - ButtonWidth, ButtonWidth, "Sensor QR");
#endif
#endif
}

void drawSetupQr() {
  auto& display = proxyDisplay;
  const String qr = gh::setupWifiQr(setupWifi, qrTarget);
  const String network = gh::setupNetworkName(setupWifi.ssid, qrTarget);
#ifdef GREENHOUSE_CYD_PROXY
  constexpr int Size = 152;
#else
  constexpr int Size = 174;
#endif
  display.fillScreen(TFT_BLACK);
  display.setTextColor(TFT_WHITE);
  display.setTextSize(2);
  display.setTextDatum(lgfx::middle_center);
  display.drawString(qrTarget == gh::SetupTarget::Proxy ? "Proxy setup Wi-Fi" : "Sensor setup Wi-Fi",
                     display.width() / 2, 16);
#ifdef GREENHOUSE_CYD_PROXY
  const int left = (display.width() - Size) / 2;
  constexpr int QuietZone = 12;
  display.fillRect(left, 32, Size, Size, TFT_WHITE);
  display.qrcode(qr.c_str(), left + QuietZone, 32 + QuietZone, Size - 2 * QuietZone, 4);
#else
  display.qrcode(qr.c_str(), (display.width() - Size) / 2, 32, Size, 4, true);
#endif
  display.setTextSize(1);
#ifdef GREENHOUSE_CYD_PROXY
  display.setTextDatum(lgfx::middle_left);
  display.drawString(network, ButtonX, 191);
  display.setTextDatum(lgfx::middle_right);
  display.drawString(gh::SetupUrl, display.width() - ButtonX, 191);
  drawTouchButton(ButtonX, display.width() - 2 * ButtonX, "Back");
#else
  display.drawString(network, display.width() / 2, 214);
  display.setTextDatum(lgfx::middle_left);
  display.drawString(gh::SetupUrl, 12, 229);
  display.setTextDatum(m5gfx::middle_right);
  display.drawString("A  Back   B  Switch", display.width() - 12, 229);
  display.setTextDatum(m5gfx::middle_left);
#endif
}

void updateDisplay(bool redraw = false) {
  static uint32_t lastRefresh;
  const uint32_t now = millis();
  if (!redraw && now - lastRefresh < 500) {
    return;
  }
  lastRefresh = now;

  auto& display = proxyDisplay;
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
  if (redraw) {
    drawStatusHeader();
  }
  if (redraw || strcmp(clock, previousClock) != 0) {
#ifdef GREENHOUSE_CYD_PROXY
    const int clockWidth = display.width() / 2;
#else
    const int clockWidth = display.width();
#endif
    display.fillRect(0, 26, clockWidth, HeaderHeight - 26, TFT_DARKGREEN);
    display.setTextSize(2);
    display.setTextColor(TFT_WHITE);
    display.setTextDatum(lgfx::middle_left);
    display.drawString(clock, 12, 38);
    strlcpy(previousClock, clock, sizeof(previousClock));
  }
#ifdef GREENHOUSE_CYD_PROXY
  updateHeaderTemperature(now, redraw);
#endif

#ifdef GREENHOUSE_CYD_PROXY
  // Setup instructions and storage errors sit below the regular status rows.
  constexpr int top[] = {52, 77, 171, 98, 120, 137, 188, 153};
  constexpr int height[] = {22, 18, 16, 20, 16, 16, 12, 17};
#else
  constexpr int top[] = {52, 73, 94, 132, 155, 178, 204};
  constexpr int height[] = {20, 20, 36, 22, 22, 22, 24};
  constexpr int TemperatureSize = 4;
#endif
  constexpr size_t RowCount = sizeof(top) / sizeof(top[0]);
  static char previous[RowCount][40]{};
  char lines[RowCount][40]{};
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
#ifdef GREENHOUSE_CYD_PROXY
  if (!gh::validSetupWifi(setupWifi) || strcmp(setupWifi.key, gh::DefaultSetupWifiPassword) == 0) {
    snprintf(lines[2], sizeof(lines[2]), "Setup Wi-Fi %s", gh::DefaultSetupWifiPassword);
  } else if (apRunning) {
    strlcpy(lines[2], "Scan setup QR", sizeof(lines[2]));
  }
#else
  if (apRunning) {
    if (!gh::validSetupWifi(setupWifi) || strcmp(setupWifi.key, gh::DefaultSetupWifiPassword) == 0) {
      snprintf(lines[2], sizeof(lines[2]), "Wi-Fi key %s", gh::DefaultSetupWifiPassword);
    } else {
      strlcpy(lines[2], "Scan setup QR", sizeof(lines[2]));
    }
  } else if (haveLiveReading && gh::validTemperature(latestLive.probe)) {
    snprintf(lines[2], sizeof(lines[2]), "%.2f C", latestLive.probe / 100.0);
  } else {
    strlcpy(lines[2], haveLiveReading ? "No probe" : "No reading", sizeof(lines[2]));
  }
#endif
  const char* alarm = temperatureAlarm();
  if (*alarm) {
    snprintf(lines[3], sizeof(lines[3]), "%s / %s", sensorStatus(), alarm);
  } else {
    strlcpy(lines[3], sensorStatus(), sizeof(lines[3]));
  }
#ifdef GREENHOUSE_BLE_SENSOR
  if (gh::validRssi(coreRssi)) {
    snprintf(lines[4], sizeof(lines[4]), "Bluetooth RSSI %d dBm", coreRssi);
  } else {
    strlcpy(lines[4], "Bluetooth RSSI --", sizeof(lines[4]));
  }
  if (bleHumidity != gh::InvalidHumidity) {
    snprintf(lines[5], sizeof(lines[5]), "Humidity %.1f%% RH", bleHumidity / 100.0);
  } else {
    strlcpy(lines[5], "Humidity --", sizeof(lines[5]));
  }
#else
  if (!offline.active && gh::validRssi(coreRssi)) {
    snprintf(lines[4], sizeof(lines[4]), "ESP-NOW Proxy RX %d dBm", coreRssi);
  } else {
    strlcpy(lines[4], "ESP-NOW Proxy RX --", sizeof(lines[4]));
  }
  if (!offline.active && gh::validRssi(sensorRssi)) {
    snprintf(lines[5], sizeof(lines[5]), "ESP-NOW Sensor RX %d dBm", sensorRssi);
  } else {
    strlcpy(lines[5], "ESP-NOW Sensor RX --", sizeof(lines[5]));
  }
#endif
  if (!history.writable()) {
    strlcpy(lines[6], "History storage unavailable", sizeof(lines[6]));
  }
#ifdef GREENHOUSE_CYD_PROXY
#ifdef GREENHOUSE_BLE_SENSOR
  const int batteryPercent = latestLive.batteryPercent();
  if (haveLiveReading && batteryPercent >= 0) {
    snprintf(lines[7], sizeof(lines[7]), "Sensor battery %d%%", batteryPercent);
  } else {
    strlcpy(lines[7], "Sensor battery --", sizeof(lines[7]));
  }
#else
  if (haveLiveReading && latestLive.batteryMv) {
    snprintf(lines[7], sizeof(lines[7]), "Sensor battery %.2f V", latestLive.batteryMv / 1000.0);
  } else {
    strlcpy(lines[7], "Sensor battery -- V", sizeof(lines[7]));
  }
#endif
#else
  else {
    snprintf(lines[6], sizeof(lines[6]), "%u readings saved", static_cast<unsigned>(history.size()));
  }
#endif

  for (size_t index = 0; index < RowCount; ++index) {
    if (!redraw && strcmp(lines[index], previous[index]) == 0) {
      continue;
    }
    const bool secondary = index == 1 || (index >= 4 && index <= 6);
#ifdef GREENHOUSE_CYD_PROXY
    const bool smallText = secondary && (index != 1 || wasConnected);
    display.setTextSize(smallText ? 1 : 2);
#else
    display.setTextSize(index == 2 ? TemperatureSize : 2);
#endif
    if (display.textWidth(lines[index]) > display.width() - 24) {
      display.setTextSize(1);
    }
    display.setTextColor(index == 3 && *alarm ? TFT_RED : secondary ? TFT_LIGHTGREY : TFT_WHITE);
    display.fillRect(0, top[index], display.width(), height[index], TFT_BLACK);
    display.drawString(lines[index], 12, top[index] + height[index] / 2);
#ifndef GREENHOUSE_CYD_PROXY
    if (index == 6 && gh::validSetupWifi(setupWifi)) {
      display.setTextSize(1);
      display.setTextDatum(m5gfx::middle_right);
      display.drawString("A  Setup QR", display.width() - 12, top[index] + height[index] / 2);
      display.setTextDatum(m5gfx::middle_left);
    }
#endif
    strlcpy(previous[index], lines[index], sizeof(previous[index]));
  }
}

#ifdef GREENHOUSE_CYD_PROXY
bool restoreFactorySettings(bool requested) {
  Preferences reset;
  if (!settingsStorage || !reset.begin("ghreset", false, "ghsettings")) {
    return false;
  }
  const bool pending = reset.isKey("pending");
  if (!pending && !requested) {
    return true;
  }
  if (!pending && !reset.putBool("pending", true)) {
    return false;
  }
  return radioSettings.resetToDefaults() && preferences.clear() && reset.remove("pending");
}

void serviceFactoryReset() {
  if (resetWindowClosed) {
    return;
  }
  const uint32_t now = millis();
  if (digitalRead(FactoryResetPin) == HIGH) {
    resetButtonHeld = false;
  } else if (!resetButtonHeld && now - startupAt < FactoryResetWindow) {
    resetButtonHeld = true;
    resetPressedAt = now;
  }
  if (!resetButtonHeld) {
    resetWindowClosed = now - startupAt >= FactoryResetWindow;
    return;
  }
  if (now - resetPressedAt >= FactoryResetHold) {
    resetWindowClosed = true;
    if (restoreFactorySettings(true)) {
      Serial.println("Proxy settings restored to defaults");
      Serial.flush();
      ESP.restart();
    } else {
      Serial.println("Could not complete the proxy settings reset");
    }
  }
}

void serviceDisplay() {
  const uint32_t now = millis();
  int x, y;
  if (proxyDisplay.readTap(x, y)) {
    lastScreenTouch = now;
    if (!screenAwake) {
      screenAwake = true;
      if (qrVisible) {
        drawSetupQr();
      } else {
        updateDisplay(true);
      }
      proxyDisplay.setBrightness(ScreenBrightness);
    } else if (qrVisible && y >= ButtonY) {
      // The Back button spans the QR footer, including the bottom margin.
      qrVisible = false;
      updateDisplay(true);
    } else if (!qrVisible && y >= ButtonY && y < ButtonY + ButtonHeight && gh::validSetupWifi(setupWifi)) {
#ifdef GREENHOUSE_BLE_SENSOR
      if (x >= ButtonX && x < proxyDisplay.width() - ButtonX) {
        qrVisible = true;
        drawSetupQr();
      }
#else
      const int right = proxyDisplay.width() - ButtonX - ButtonWidth;
      const bool proxy = x >= ButtonX && x < ButtonX + ButtonWidth;
      const bool sensor = x >= right && x < right + ButtonWidth;
      if (proxy || sensor) {
        qrTarget = proxy ? gh::SetupTarget::Proxy : gh::SetupTarget::Sensor;
        qrVisible = true;
        drawSetupQr();
        Serial.println(proxy ? "Proxy setup QR selected" : "Sensor setup QR selected");
      }
#endif
    }
  }
  if (screenAwake && now - lastScreenTouch >= ScreenTimeout) {
    proxyDisplay.setBrightness(0);
    screenAwake = false;
  }
  if (screenAwake && !qrVisible) {
    updateDisplay();
  }
}
#endif

#endif  // Display-equipped gateways

#ifdef GREENHOUSE_ZIGBEE_SENSOR
constexpr size_t ReadingStatusSize = 480;
#else
constexpr size_t ReadingStatusSize = 320;
#endif

void formatReadingStatus(char (&status)[ReadingStatusSize], bool withHistory) {
  char latest[12] = "null";
  if (haveLiveReading) {
    snprintf(latest, sizeof(latest), "%d", latestLive.probe);
  }
#ifdef GREENHOUSE_BLE_SENSOR
  char humidity[8] = "null";
  char battery[8] = "null";
  if (bleHumidity != gh::InvalidHumidity) {
    snprintf(humidity, sizeof(humidity), "%u", bleHumidity);
  }
  const int batteryPercent = latestLive.batteryPercent();
  if (haveLiveReading && batteryPercent >= 0) {
    snprintf(battery, sizeof(battery), "%d", batteryPercent);
  }
  char sensorFields[72];
  snprintf(sensorFields, sizeof(sensorFields), ",\"bluetooth\":true,\"humidity\":%s,\"batteryPercent\":%s",
           humidity, battery);
#elif defined(GREENHOUSE_ZIGBEE_SENSOR)
  char sensorFields[168];
  const bool received = zigbeeReading.lastReport != 0;
  const uint32_t age = received ? (millis() - zigbeeReading.lastReport) / 1000 : 0;
  snprintf(sensorFields, sizeof(sensorFields),
           ",\"zigbee\":true,\"humidity\":%d,\"batteryPercent\":%d,\"pressure\":%u,"
           "\"reportAge\":%ld,\"lqi\":%d",
           received && zigbeeReading.humidity != gh::ZigbeeUnknownHumidity ? zigbeeReading.humidity : -1,
           zigbeeReading.batteryPercent, zigbeeReading.pressure, received ? static_cast<long>(age) : -1L,
           received ? static_cast<int>(zigbeeReading.lqi) : -1);
#else
  const char* sensorFields = "";
#endif
  snprintf(status, sizeof(status),
           "{\"sensor\":\"%s\",\"alarm\":\"%s\",\"storage\":%s,\"clock\":%s,\"latest\":%s,"
           "\"batteryMv\":%u,\"interval\":%u,\"historyVersion\":\"%08lx-%08lx\"%s%s",
           sensorStatus(), temperatureAlarm(), history.writable() ? "true" : "false", gh::unixTime() ? "true" : "false",
           latest, static_cast<unsigned>(
#ifdef GREENHOUSE_ZIGBEE_SENSOR
               zigbeeReading.batteryMv
#else
               haveLiveReading ? latestLive.batteryMv : 0
#endif
           ), radioSettings.interval(),
           static_cast<unsigned long>(gatewaySession), static_cast<unsigned long>(history.revision()),
           sensorFields, withHistory ? ",\"rows\":[" : "}");
}

#ifdef GREENHOUSE_ZIGBEE_SENSOR
bool startZigbeeUsbOffline() {
  uint8_t wifiChannel = 0;
  if (!zigbeeUsbOffline) {
    if (WiFi.status() == WL_CONNECTED) {
      wifiChannel = currentChannel();
    }
    if (!WiFi.mode(WIFI_OFF)) {
      Serial.println("Could not turn off Wi-Fi");
      return false;
    }
    if (apRunning) {
      setupDns.stop();
      apRunning = false;
    }
    if (mdnsRunning) {
      MDNS.end();
      mdnsRunning = false;
    }
    zigbeeUsbOffline = true;
    wasConnected = connecting = applyWifi = rebootForWifi = false;
    Serial.println("Wi-Fi is off. Type ZIGBEE ONLINE to restore it.");
  }
  if (gh::zigbeeState() == gh::ZigbeeState::Idle) {
    gh::beginZigbee(zigbeeAddress, wifiChannel);
  }
  if (gh::zigbeeState() == gh::ZigbeeState::Failed) {
    Serial.println("Zigbee failed to start. Reset the FireBeetle before retrying.");
    return false;
  }
  return true;
}

void serviceZigbeeUsbPairing() {
  if (!zigbeeUsbPairRequested) {
    return;
  }
  if (gh::zigbeeState() == gh::ZigbeeState::Ready) {
    zigbeeUsbPairRequested = false;
    Serial.println(gh::openZigbeePairing()
                       ? "Zigbee joining is open for two minutes. Pair the Aqara now."
                       : "Could not open Zigbee joining. Try ZIGBEE PAIR again.");
  } else if (gh::zigbeeState() == gh::ZigbeeState::Failed ||
             millis() - zigbeeUsbPairRequestedAt >= ZigbeeUsbStartupTimeout) {
    zigbeeUsbPairRequested = false;
    Serial.println("The Zigbee coordinator did not become ready. See ZIGBEE STATUS.");
  }
}

void printZigbeeUsbStatus() {
  Serial.printf("Wi-Fi %s, Zigbee channel %u, joining %s\r\n",
                zigbeeUsbOffline ? "off" : WiFi.status() == WL_CONNECTED ? "connected" : "disconnected",
                gh::zigbeeChannel(), gh::zigbeePairingOpen() ? "open" : "closed");
  const esp_reset_reason_t resetReason = esp_reset_reason();
  Serial.printf("Reset reason %d%s\r\n", static_cast<int>(resetReason),
                resetReason == ESP_RST_BROWNOUT ? " (brownout)" : "");
  char status[ReadingStatusSize];
  formatReadingStatus(status, false);
  Serial.println(status);
}

bool handleZigbeeUsbCommand(const char* line) {
  if (strcasecmp(line, "STATUS") == 0) {
    printZigbeeUsbStatus();
    return true;
  }
  if (strcasecmp(line, "HELP") == 0 || strcasecmp(line, "ZIGBEE") == 0 ||
      strcasecmp(line, "ZIGBEE HELP") == 0) {
    Serial.println("ZIGBEE PAIR       Turn Wi-Fi off and open joining for two minutes");
    Serial.println("ZIGBEE CANCEL     Close joining");
    Serial.println("ZIGBEE STATUS     Show coordinator and measurement status");
    Serial.println("ZIGBEE TRACE ON   Log Zigbee frame payloads in hex and show attributes");
    Serial.println("ZIGBEE TRACE OFF  Stop detailed Zigbee logging");
    Serial.println("ZIGBEE OFFLINE    Turn Wi-Fi off and start the coordinator");
    Serial.println("ZIGBEE ONLINE     Restore Wi-Fi and the dashboard");
  } else if (strcasecmp(line, "ZIGBEE STATUS") == 0) {
    printZigbeeUsbStatus();
  } else if (strcasecmp(line, "ZIGBEE OFFLINE") == 0) {
    if (startZigbeeUsbOffline()) {
      printZigbeeUsbStatus();
    }
  } else if (strcasecmp(line, "ZIGBEE PAIR") == 0) {
    if (startZigbeeUsbOffline()) {
      zigbeeUsbPairRequested = true;
      zigbeeUsbPairRequestedAt = millis();
      serviceZigbeeUsbPairing();
      if (zigbeeUsbPairRequested) {
        Serial.println("Starting Zigbee. Wait for the joining message.");
      }
    }
  } else if (strcasecmp(line, "ZIGBEE CANCEL") == 0) {
    zigbeeUsbPairRequested = false;
    Serial.println(gh::closeZigbeePairing() ? "Zigbee joining is closed" : "Could not close Zigbee joining");
  } else if (strcasecmp(line, "ZIGBEE TRACE ON") == 0 || strcasecmp(line, "ZIGBEE TRACE OFF") == 0) {
    const bool enabled = strcasecmp(line, "ZIGBEE TRACE ON") == 0;
    gh::setZigbeeTrace(enabled);
    Serial.println(enabled ? "Zigbee trace is on" : "Zigbee trace is off");
  } else if (strcasecmp(line, "ZIGBEE ONLINE") == 0) {
    zigbeeUsbPairRequested = false;
    if (zigbeeUsbOffline) {
      zigbeeUsbOffline = false;
      if (!settings.ssid[0]) {
        Serial.println("Restarting to open setup Wi-Fi");
        Serial.flush();
        ESP.restart();
      }
      Serial.println("Connecting to home Wi-Fi");
      connectWifi();
    } else {
      printZigbeeUsbStatus();
    }
  } else if (strncasecmp(line, "ZIGBEE ", 7) == 0) {
    Serial.println("Unknown Zigbee command. Type ZIGBEE HELP.");
  } else {
    return false;
  }
  return true;
}
#endif

void sendReadingStatus() {
  if (!authorize()) {
    return;
  }
  char status[ReadingStatusSize];
  formatReadingStatus(status, false);
  web.send(200, "application/json", status);
}

void sendHistory() {
  if (!authorize()) {
    return;
  }
  char status[ReadingStatusSize];
  formatReadingStatus(status, true);
  web.sendHeader("X-CSRF-Token", csrf);
  web.setContentLength(CONTENT_LENGTH_UNKNOWN);
  web.send(200, "application/json", "");
  web.sendContent(status);
  String chunk;
  chunk.reserve(768);
  for (size_t index = 0; index < history.size() && web.client().connected(); ++index) {
    const Reading& reading = history.at(index);
    char row[80];
#ifdef GREENHOUSE_ZIGBEE_SENSOR
    snprintf(row, sizeof(row), "%s[%lu,%d,%u,%d,%d,%u,%d]", index ? "," : "",
             static_cast<unsigned long>(readingTime(reading)), reading.probe, reading.batteryMv,
             static_cast<int>(reading.humidityPlusOne) - 1, reading.batteryPercent(), reading.pressure,
             reading.humidityHundredths == gh::ZigbeeUnknownHumidity ? -1 : reading.humidityHundredths);
#elif defined(GREENHOUSE_BLE_SENSOR)
    snprintf(row, sizeof(row), "%s[%lu,%d,%u,%d,%d]", index ? "," : "",
             static_cast<unsigned long>(readingTime(reading)), reading.probe, reading.batteryMv,
             static_cast<int>(reading.humidityPlusOne) - 1, reading.batteryPercent());
#else
    snprintf(row, sizeof(row), "%s[%lu,%d,%u]", index ? "," : "",
             static_cast<unsigned long>(readingTime(reading)), reading.probe, reading.batteryMv);
#endif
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

void clearHistory() {
  if (!authorize(true)) {
    return;
  }
  if (!history.clear()) {
    web.send(500, "text/plain", "Could not finish clearing history. Check history storage and try again.");
    return;
  }
  web.sendHeader("Location", "/history");
  web.send(303);
}

void showDashboard() {
  if (authorize()) {
    sendDashboard(web);
  }
}

void startWeb() {
  web.on("/", HTTP_GET, [] {
    if (viaSetupWifi()) {
      gh::sendSetupHome(web, "Greenhouse proxy setup");
    } else {
      showDashboard();
    }
  });
  web.on("/history", HTTP_GET, showDashboard);
  web.onNotFound([] {
    if (viaSetupWifi() && (web.method() == HTTP_GET || web.method() == HTTP_HEAD)) {
      gh::redirectToSetup(web);
    } else {
      web.send(404, "text/plain", "Page not found.");
    }
  });
  web.on("/api/status", HTTP_GET, sendReadingStatus);
  web.on("/api/history", HTTP_GET, sendHistory);
  web.on("/history/clear", HTTP_POST, clearHistory);
  web.on("/settings", HTTP_GET, [] {
    if (authorize()) {
#ifdef GREENHOUSE_CYD_PROXY
      const auto* led = &temperatureLedSettings;
#else
      const TemperatureLedSettings* led = nullptr;
#endif
      web.send(200, "text/html; charset=utf-8",
               settingsPage(csrf, settings.ssid, settings.wifiPassword[0] != 0, settings.pushToken,
                            settings.pushUser, settings.lowerLimit, settings.upperLimit, settings.lowerAlert,
                            settings.upperAlert, settings.offlineAlert, pushStatus, radioSettings.interval(),
#ifdef GREENHOUSE_BLE_SENSOR
                            false, "", led, bluetoothSettings()));
#elif defined(GREENHOUSE_ZIGBEE_SENSOR)
                            gh::hasZigbeeSensor(zigbeeAddress), sensorStatus(), led));
#else
                            radioSettings.paired(), pairing.status(), led));
#endif
    }
  });
  web.on("/settings/wifi", HTTP_POST, saveWifi);
  web.on("/settings/setup-wifi", HTTP_POST, saveSetupWifiPassword);
#ifndef GREENHOUSE_ZIGBEE_SENSOR
  web.on("/settings/password", HTTP_POST, saveWebPassword);
#endif
  web.on("/settings/pushover", HTTP_POST, savePush);
  web.on("/settings/temperature", HTTP_POST, saveTemperatureLimits);
#ifdef GREENHOUSE_CYD_PROXY
  web.on("/settings/alarm-led", HTTP_POST, saveTemperatureLedSettings);
#endif
  web.on("/settings/test", HTTP_POST, testPush);
  web.on("/settings/sampling", HTTP_POST, saveSampling);
#ifdef GREENHOUSE_BLE_SENSOR
  web.on("/settings/bluetooth", HTTP_POST, saveBluetoothSensor);
#elif defined(GREENHOUSE_ZIGBEE_SENSOR)
  web.on("/settings/zigbee", HTTP_POST, startZigbeePairing);
#else
  web.on("/settings/radio", HTTP_POST, saveRadioPassword);
#endif
  web.begin();
}

}  // namespace

void setup() {
#ifdef GREENHOUSE_DISABLE_BROWNOUT
  esp_brownout_disable();
#endif
  Serial.begin(115200);
#ifdef GREENHOUSE_DISABLE_BROWNOUT
  Serial.println("Brownout detection disabled for this test build");
#endif
  setenv("TZ", CentralEurope, 1);
  tzset();
#ifndef GREENHOUSE_ZIGBEE_SENSOR
  sntp_set_time_sync_notification_cb([](timeval*) { ntpSynchronized = true; });
#endif
#ifdef GREENHOUSE_CYD_PROXY
  beginTemperatureLed();
  startupAt = millis();
  pinMode(FactoryResetPin, INPUT_PULLUP);
  resetButtonHeld = digitalRead(FactoryResetPin) == LOW;
  resetPressedAt = startupAt;
  proxyDisplay.beginDisplay();
  lastScreenTouch = millis();
  Serial.printf("CYD display %d x %d, CST820 touch\n", proxyDisplay.width(), proxyDisplay.height());
#elif !defined(GREENHOUSE_ZIGBEE_SENSOR)
  auto config = M5.config();
  config.internal_imu = false;
  config.internal_rtc = false;
  config.internal_mic = false;
  config.internal_spk = false;
  config.output_power = false;
  M5.begin(config);
  M5.Display.setRotation(1);
  M5.Display.setBrightness(72);
#endif
#ifndef GREENHOUSE_ZIGBEE_SENSOR
  drawStatusHeader();
#endif

  WiFi.persistent(false);
  WiFi.mode(WIFI_STA);
  WiFi.setAutoReconnect(false);
  esp_wifi_set_country_code("NL", false);
  esp_wifi_set_ps(WifiPowerSave);
  lastContact = millis();

  uint8_t mac[6]{};
  esp_read_mac(mac, ESP_MAC_WIFI_STA);
  radioSettings.begin("Gateway", "ghsettings");
  settingsStorage = preferences.begin("greenhouse", false, "ghsettings");
#ifdef GREENHOUSE_CYD_PROXY
  if (settingsStorage && !restoreFactorySettings(false)) {
    Serial.println("Could not finish a pending proxy settings reset");
  }
#endif
#ifdef GREENHOUSE_ESPNOW_SENSOR
  activeInterval = radioSettings.interval();
  if (!radioSettings.paired()) {
    Serial.println("ESP-NOW unpaired. Open Sensor pairing in Settings.");
  }
#endif
  snprintf(installationName, sizeof(installationName), "Greenhouse-%02X%02X%02X", mac[3], mac[4], mac[5]);
#ifdef GREENHOUSE_ZIGBEE_SENSOR
  WiFi.setHostname(installationName);
#endif
  gatewaySession = esp_random();
  csrf = randomHex(16);

  settings.lowerLimit = 200;
  settings.upperLimit = DefaultUpperLimit;
  if (settingsStorage) {
    const size_t size = preferences.getType("config") == PT_BLOB ? preferences.getBytesLength("config") : 0;
    if (size == LegacySettingsSize || size == sizeof(settings)) {
      preferences.getBytes("config", &settings, size);
      if (size == LegacySettingsSize) {
        settings.upperLimit = max<int16_t>(DefaultUpperLimit, settings.lowerLimit + 100);
      }
    }
#ifndef GREENHOUSE_ZIGBEE_SENSOR
    webPassword = preferences.getString(gh::WebPasswordKey, "");
#endif
#ifdef GREENHOUSE_BLE_SENSOR
    if (preferences.getType(BleAddressKey) == PT_BLOB &&
        preferences.getBytesLength(BleAddressKey) == sizeof(bleAddress)) {
      preferences.getBytes(BleAddressKey, bleAddress, sizeof(bleAddress));
    }
#elif defined(GREENHOUSE_ZIGBEE_SENSOR)
    if (preferences.getType(ZigbeeAddressKey) == PT_BLOB &&
        preferences.getBytesLength(ZigbeeAddressKey) == sizeof(zigbeeAddress)) {
      preferences.getBytes(ZigbeeAddressKey, zigbeeAddress, sizeof(zigbeeAddress));
    }
#endif
#ifdef GREENHOUSE_CYD_PROXY
    TemperatureLedSettings savedLed;
    if (preferences.getType(TemperatureLedKey) == PT_BLOB &&
        preferences.getBytesLength(TemperatureLedKey) == sizeof(savedLed) &&
        preferences.getBytes(TemperatureLedKey, &savedLed, sizeof(savedLed)) == sizeof(savedLed) &&
        validTemperatureLedSettings(savedLed)) {
      temperatureLedSettings = savedLed;
    }
#endif
  }
  if (!gh::validSetupWifi(setupWifi)) {
    gh::SetupWifi generated{};
    strlcpy(generated.ssid, installationName, sizeof(generated.ssid));
    strlcpy(generated.key, gh::DefaultSetupWifiPassword, sizeof(generated.key));
    if (!radioSettings.setSetupWifi(generated)) {
      Serial.println("Could not store the default setup Wi-Fi profile");
    }
  }
  apName = gh::setupNetworkName(gh::validSetupWifi(setupWifi) ? setupWifi.ssid : installationName, gh::SetupTarget::Proxy);
  Serial.printf("PSRAM: %u bytes\r\n", ESP.getPsramSize());
  if (!history.begin()) {
    Serial.println("Could not open history storage");
  } else {
    Serial.printf("History loaded: %u readings\r\n", static_cast<unsigned>(history.size()));
  }
#ifdef GREENHOUSE_BLE_SENSOR
  gh::followBleThermometer(bleAddress);
  gh::startBleScan();
#elif defined(GREENHOUSE_ESPNOW_SENSOR)
  for (size_t index = history.size(); index != 0; --index) {
    if (history.at(index - 1).isLive()) {
      latestLive = history.at(index - 1);
      haveLiveReading = true;
      break;
    }
  }
#endif
  if (!pushover.begin()) {
    pushStatus = "Could not start the Pushover worker.";
  }
  startWeb();
  connectWifi();
#ifdef GREENHOUSE_ZIGBEE_SENSOR
  Serial.println("Type ZIGBEE HELP for USB commands");
#endif
}

void loop() {
#ifdef GREENHOUSE_CYD_PROXY
  serviceFactoryReset();
#endif
#ifdef GREENHOUSE_ZIGBEE_SENSOR
  const bool serialSettingsChanged = radioSettings.pollSerial(handleZigbeeUsbCommand, true);
#else
  const bool serialSettingsChanged = radioSettings.pollSerial();
#endif
  if (serialSettingsChanged) {
    Serial.flush();
    ESP.restart();
  }
  serviceWifi();
  if (applySetupWifi && millis() - setupWifiChangedAt >= 400) {
    applySetupWifi = false;
    if (apRunning) {
      setupDns.stop();
      WiFi.softAPdisconnect(true);
      apRunning = false;
      startAccessPoint();
    }
#ifndef GREENHOUSE_ZIGBEE_SENSOR
    if (qrVisible
#ifdef GREENHOUSE_CYD_PROXY
        && screenAwake
#endif
    ) {
      drawSetupQr();
    }
#endif
  }
  if (apRunning) {
    setupDns.processNextRequest();
  }
#ifdef GREENHOUSE_BLE_SENSOR
  serviceBle();
#elif defined(GREENHOUSE_ZIGBEE_SENSOR)
  serviceZigbee();
  serviceZigbeeUsbPairing();
#else
  char code[MaxPairingCodeLength + 1]{};
  if (radioSettings.takePairingCode(code)) {
    Serial.println(pairing.arm(radio, code) ? "Pairing window open" : "Could not open pairing window");
    memset(code, 0, sizeof(code));
  }
  if (pairing.service(radio, radioSettings, currentChannel())) {
    useNewPairing();
  }
  serviceRadio();
#endif
  web.handleClient();
  servicePushover();
#ifdef GREENHOUSE_CYD_PROXY
  serviceTemperatureLed();
  serviceDisplay();
#elif !defined(GREENHOUSE_ZIGBEE_SENSOR)
  M5.update();
  if (M5.BtnA.wasPressed() && gh::validSetupWifi(setupWifi)) {
    qrVisible = !qrVisible;
    if (qrVisible) {
      qrTarget = wasConnected ? gh::SetupTarget::Sensor : gh::SetupTarget::Proxy;
      drawSetupQr();
    } else {
      updateDisplay(true);
    }
  } else if (qrVisible && M5.BtnB.wasPressed()) {
    qrTarget = qrTarget == gh::SetupTarget::Proxy ? gh::SetupTarget::Sensor : gh::SetupTarget::Proxy;
    drawSetupQr();
  } else if (!qrVisible) {
    updateDisplay();
  }
#endif
  delay(2);
}
