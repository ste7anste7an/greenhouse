#include <Arduino.h>
#include <DNSServer.h>
#if !defined(GREENHOUSE_ZIGBEE_SENSOR) && !defined(GREENHOUSE_LOCAL_PROBE) && \
    !defined(GREENHOUSE_ESP32_PROXY)
#define GREENHOUSE_PROXY_DISPLAY
#endif
#if defined(GREENHOUSE_CYD_PROXY) || defined(GREENHOUSE_WROVER_PROXY)
#define GREENHOUSE_TOUCH_PROXY
#endif
#ifdef GREENHOUSE_TOUCH_PROXY
#ifdef GREENHOUSE_WROVER_PROXY
#include <esp32-hal-rgb-led.h>
#else
#include <driver/gpio.h>
#include <driver/ledc.h>
#endif
#include "CydDisplay.h"
#elif defined(GREENHOUSE_PROXY_DISPLAY)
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

#include "FirmwareUpdate.h"
#include "Greenhouse.h"
#include "History.h"
#ifdef GREENHOUSE_LORA_GATEWAY
#include "GatewayLoopWatchdog.h"
#include "LoraGateway.h"
#ifdef GREENHOUSE_T190
#include <driver/ledc.h>
#include <esp_rom_gpio.h>
#include <esp_rom_sys.h>
#include <soc/gpio_sig_map.h>
#include "T190Board.h"
#include "TtgoDisplay.h"
#endif
#ifdef GREENHOUSE_TTGO_LORA
#include "TtgoLoraDisplay.h"
#endif
#endif
#include "Pages.h"
#include "WifiSelector.h"
#include "RadioSettings.h"
#include "RemoteTunnel.h"
#if !defined(GREENHOUSE_BLE_SENSOR) && !defined(GREENHOUSE_ZIGBEE_SENSOR) && \
    !defined(GREENHOUSE_LOCAL_PROBE) && !defined(GREENHOUSE_UART_ZIGBEE)
#define GREENHOUSE_ESPNOW_SENSOR
#include "PairingSetup.h"
#include "SecureRadio.h"
#endif
#include "Pushover.h"
#if !defined(GREENHOUSE_ZIGBEE_SENSOR) && !defined(GREENHOUSE_DISABLE_WEB_LOGIN)
#define GREENHOUSE_WEB_LOGIN
#endif
#if defined(GREENHOUSE_WEB_LOGIN) || (defined(GREENHOUSE_LORA_GATEWAY) && defined(GREENHOUSE_FIRMWARE_PULL))
#include "WebLogin.h"
#endif
#ifndef GREENHOUSE_WIFI_DEFAULT_CONFIG
#define GREENHOUSE_WIFI_DEFAULT_CONFIG "Esp32Wifi.local.h"
#endif
#if defined(GREENHOUSE_FIXED_WIFI) || (defined(GREENHOUSE_ESP32_PROXY) && __has_include(GREENHOUSE_WIFI_DEFAULT_CONFIG))
#include GREENHOUSE_WIFI_DEFAULT_CONFIG
#define GREENHOUSE_WIFI_DEFAULTS
#elif defined(GREENHOUSE_WROVER_PROXY) && __has_include("WroverWifi.local.h")
#include "WroverWifi.local.h"
#define GREENHOUSE_WIFI_DEFAULTS
#endif
#ifdef GREENHOUSE_BLE_SENSOR
#include "BleThermometers.h"
#ifdef GREENHOUSE_BLE_PROVISIONING
#include "BleProvisioning.h"
#endif
#elif defined(GREENHOUSE_LOCAL_PROBE)
#include "TtgoWifiSensor.h"
#elif defined(GREENHOUSE_UART_ZIGBEE)
#include <driver/uart.h>
#include "ZigbeeUart.h"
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

#if defined(GREENHOUSE_T190) && defined(GREENHOUSE_LORA_GATEWAY)
gh::GatewayLoopWatchdog loopWatchdog;
constexpr char BacklightKey[] = "backlightOnKey";
constexpr uint32_t BacklightOnMs = 30000;
constexpr uint32_t BacklightDebounceMs = 40;
constexpr char KeepAliveLedKey[] = "keepAliveLed";
// LovyanGFX drives the TFT backlight on channel 7/timer 3.
constexpr ledc_channel_t KeepAliveLedChannel = LEDC_CHANNEL_2;
constexpr ledc_timer_t KeepAliveLedTimer = LEDC_TIMER_1;
constexpr uint32_t KeepAliveLedSignal = LEDC_LS_SIG_OUT0_IDX + KeepAliveLedChannel;
constexpr uint32_t KeepAlivePhaseMs = 300;
constexpr uint32_t KeepAliveTickUs = 10000;
constexpr uint32_t KeepAliveLedDefault =
    (static_cast<uint32_t>(KeepAliveLedSettings::DefaultInterval) << 8) | KeepAliveLedSettings::DefaultBrightness;
std::atomic<uint32_t> keepAliveLedConfig{KeepAliveLedDefault};
std::atomic<KeepAliveLedMode> keepAliveLedMode{KeepAliveLedMode::Pulse};
bool keepAliveLedPwmReady;
bool bootButtonTimerRunning;
bool backlightOnKey;
bool backlightWakeActive;
bool backlightLit = true;
uint32_t backlightWokeAt;
#ifdef GREENHOUSE_FIRMWARE_PULL
bool localFirmwareUploading;
bool firmwareBacklightActive;
gh::FirmwareDownloadPhase previousFirmwarePhase = gh::FirmwareDownloadPhase::Idle;
#endif
std::atomic<bool> backlightPressPending{false};

KeepAliveLedSettings currentKeepAliveLed() {
  const uint32_t packed = keepAliveLedConfig.load();
  KeepAliveLedSettings settings;
  settings.intervalSeconds = packed >> 8;
  settings.brightness = static_cast<uint8_t>(packed);
  settings.mode = keepAliveLedMode.load();
  return settings;
}

uint8_t keepAlivePulseBrightness(uint32_t elapsedMs, uint8_t peak) {
  if (elapsedMs < KeepAlivePhaseMs) return peak * elapsedMs / KeepAlivePhaseMs;
  if (elapsedMs < 2 * KeepAlivePhaseMs) return peak;
  if (elapsedMs < 3 * KeepAlivePhaseMs) return peak * (3 * KeepAlivePhaseMs - elapsedMs) / KeepAlivePhaseMs;
  return 0;
}

void sampleBacklightButton(uint32_t now, bool pressed) {
  static bool rawPressed;
  static bool stablePressed;
  static uint32_t rawChangedAt;
  if (pressed != rawPressed) {
    rawPressed = pressed;
    rawChangedAt = now;
  }
  if (pressed != stablePressed && now - rawChangedAt >= BacklightDebounceMs) {
    stablePressed = pressed;
    if (pressed) backlightPressPending.store(true, std::memory_order_relaxed);
  }
}

void updateKeepAliveLed(void*) {
  static uint32_t lastConfig;
  static KeepAliveLedMode lastMode = KeepAliveLedMode::Pulse;
  static int64_t firstPulseAt;
  static uint8_t lastBrightness;
  const int64_t now = esp_timer_get_time();
  // GPIO0 is wired to both the active-low LED and the grounded BOOT button.
  // Sample with the open-drain pad released, even at 100% LED brightness.
  if (keepAliveLedPwmReady && lastBrightness) {
    esp_rom_gpio_connect_out_signal(gh::t190::StatusLed, SIG_GPIO_OUT_IDX, false, false);
    esp_rom_delay_us(15);
  }
  sampleBacklightButton(now / 1000, gpio_get_level(gh::t190::StatusLed) == 0);
  if (!keepAliveLedPwmReady) return;
  if (lastBrightness) {
    esp_rom_gpio_connect_out_signal(gh::t190::StatusLed, KeepAliveLedSignal, true, false);
  }
  const uint32_t packed = keepAliveLedConfig.load();
  const KeepAliveLedMode mode = keepAliveLedMode.load();
  const uint32_t intervalMs = (packed >> 8) * 1000;
  const uint8_t peak = static_cast<uint8_t>(packed);
  if (packed != lastConfig || mode != lastMode) {
    lastConfig = packed;
    lastMode = mode;
    firstPulseAt = now + static_cast<int64_t>(intervalMs) * 1000;
  }
  uint8_t brightness = 0;
  if (mode == KeepAliveLedMode::On) {
    brightness = peak;
  } else if (mode == KeepAliveLedMode::Pulse && peak && now >= firstPulseAt) {
    brightness = keepAlivePulseBrightness(((now - firstPulseAt) / 1000) % intervalMs, peak);
  }
  if (brightness != lastBrightness) {
    const uint32_t duty = brightness == UINT8_MAX ? 256 : brightness;
    ledc_set_duty(LEDC_LOW_SPEED_MODE, KeepAliveLedChannel, duty);
    ledc_update_duty(LEDC_LOW_SPEED_MODE, KeepAliveLedChannel);
    lastBrightness = brightness;
  }
}

bool configureKeepAlivePwm() {
  ledc_timer_config_t pwm{};
  pwm.speed_mode = LEDC_LOW_SPEED_MODE;
  pwm.duty_resolution = LEDC_TIMER_8_BIT;
  pwm.timer_num = KeepAliveLedTimer;
  pwm.freq_hz = 2000;
  pwm.clk_cfg = LEDC_AUTO_CLK;
  if (ledc_timer_config(&pwm) != ESP_OK) return false;

  ledc_channel_config_t led{};
  led.gpio_num = gh::t190::StatusLed;
  led.speed_mode = LEDC_LOW_SPEED_MODE;
  led.channel = KeepAliveLedChannel;
  led.timer_sel = KeepAliveLedTimer;
  // Attach at duty 0 without inversion, so setup only ever drives GPIO0 low.
  // Enable open drain before routing the inverted (active-low) PWM.
  if (ledc_channel_config(&led) != ESP_OK) return false;
  if (gpio_set_direction(gh::t190::StatusLed, GPIO_MODE_INPUT_OUTPUT_OD) != ESP_OK ||
      gpio_set_pull_mode(gh::t190::StatusLed, GPIO_PULLUP_ONLY) != ESP_OK ||
      gpio_set_level(gh::t190::StatusLed, 1) != ESP_OK) return false;
  esp_rom_gpio_connect_out_signal(gh::t190::StatusLed, KeepAliveLedSignal, true, false);
  return true;
}

void beginBootButtonAndLed() {
  keepAliveLedPwmReady = configureKeepAlivePwm();
  if (!keepAliveLedPwmReady) pinMode(gh::t190::StatusLed, INPUT_PULLUP);
  esp_timer_create_args_t task{};
  task.callback = updateKeepAliveLed;
  task.name = "boot_button_led";
  esp_timer_handle_t timer = nullptr;
  if (esp_timer_create(&task, &timer) == ESP_OK &&
      esp_timer_start_periodic(timer, KeepAliveTickUs) == ESP_OK) {
    bootButtonTimerRunning = true;
  } else {
    if (timer) esp_timer_delete(timer);
    keepAliveLedPwmReady = false;
    pinMode(gh::t190::StatusLed, INPUT_PULLUP);
  }
  if (!keepAliveLedPwmReady) Serial.println("Keep-alive LED PWM unavailable");
}

void wakeBacklight(uint32_t now) {
  backlightWokeAt = now;
  backlightWakeActive = true;
}

void serviceBacklight() {
  const uint32_t now = millis();
  if (!bootButtonTimerRunning) sampleBacklightButton(now, gpio_get_level(gh::t190::StatusLed) == 0);
  const uint32_t sinceWake = now - backlightWokeAt;
  if (sinceWake >= BacklightOnMs) backlightWakeActive = false;
  if (backlightPressPending.exchange(false, std::memory_order_relaxed) && backlightOnKey) {
    wakeBacklight(now);
  }
#ifdef GREENHOUSE_FIRMWARE_PULL
  using Phase = gh::FirmwareDownloadPhase;
  const auto phase = gh::firmwareDownloadProgress().phase;
  const bool updateActive = localFirmwareUploading || (phase != Phase::Idle && phase != Phase::Failed);
  if (updateActive || firmwareBacklightActive || (phase == Phase::Failed && previousFirmwarePhase != phase)) {
    wakeBacklight(now);
  }
  firmwareBacklightActive = updateActive;
  previousFirmwarePhase = phase;
#endif
  const bool lightOn = !backlightOnKey || backlightWakeActive;
  if (backlightLit != lightOn) {
    gh::ttgoDisplay().setBrightness(lightOn ? gh::TftDefaultBrightness : 0);
    backlightLit = lightOn;
  }
}

#ifdef GREENHOUSE_FIRMWARE_PULL
void onLocalFirmwareUpload(bool active) {
  localFirmwareUploading = active;
  serviceBacklight();
}
#endif
#endif

#if defined(GREENHOUSE_TTGO_LORA) && defined(GREENHOUSE_LORA_GATEWAY)
constexpr uint32_t ConnectTimeout = gh::TtgoLoraWifiConnectTimeoutMs;
uint32_t wifiSelectionSavedAt;
#else
constexpr uint32_t ConnectTimeout = 15000;
#endif
constexpr uint32_t ReconnectDelay = 60000;
#ifndef GREENHOUSE_ESPNOW_SENSOR
constexpr wifi_ps_type_t WifiPowerSave = WIFI_PS_MIN_MODEM;
#else
constexpr wifi_ps_type_t WifiPowerSave = WIFI_PS_NONE;
#endif
constexpr uint32_t RadioSessionTimeout = 7000;
#ifdef GREENHOUSE_WEB_LOGIN
constexpr char Realm[] = "Greenhouse";
#endif
constexpr char CentralEurope[] = "CET-1CEST,M3.5.0,M10.5.0/3";
#ifdef GREENHOUSE_LOCAL_PROBE
constexpr gh::SetupTarget GatewaySetupTarget = gh::SetupTarget::Sensor;
#else
constexpr gh::SetupTarget GatewaySetupTarget = gh::SetupTarget::Proxy;
#endif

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
#ifdef GREENHOUSE_TOUCH_PROXY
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
#ifdef GREENHOUSE_CYD_PROXY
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
esp_timer_handle_t ledOffTimer;
#else
constexpr uint8_t NeoPixelPin = 25;
#endif
constexpr uint32_t LedFlashDurationMs = 200;
constexpr char TemperatureLedKey[] = "alarmLed";
TemperatureLedSettings temperatureLedSettings;
static_assert(sizeof(TemperatureLedSettings) == 8, "Alarm LED settings layout changed");
uint32_t startupAt;
uint32_t resetPressedAt;
bool resetButtonHeld;
bool resetWindowClosed;
uint32_t lastScreenTouch;
bool screenAwake = true;
#elif defined(GREENHOUSE_PROXY_DISPLAY)
auto& proxyDisplay = M5.Display;
#endif
#if defined(GREENHOUSE_LORA_GATEWAY) && defined(GREENHOUSE_FIRMWARE_PULL)
gh::GatewayWebServer web(80);
#else
WebServer web(80);
#endif
DNSServer setupDns;
History history;
Pushover pushover;
RadioSettings radioSettings;
#ifdef GREENHOUSE_ESPNOW_SENSOR
SecureRadio radio;
GatewayPairing pairing;
#elif defined(GREENHOUSE_BLE_SENSOR)
#ifdef GREENHOUSE_LORA_GATEWAY
gh::LoraGateway loraGateway;
#else
constexpr char BleAddressKey[] = "bleSensor";
constexpr uint32_t BleReadingTimeout = 5 * 60 * 1000;
constexpr uint8_t NoBleAddress[6]{};
uint8_t bleAddress[6]{};
uint16_t bleSequence;
#endif
uint32_t lastBleLog;
bool haveBleLog;
uint16_t bleHumidity = gh::InvalidHumidity;
#elif defined(GREENHOUSE_UART_ZIGBEE)
constexpr uart_port_t FireBeetleUart = UART_NUM_1;
#ifdef GREENHOUSE_CORE2_UART_PROXY
constexpr int FireBeetleRxPin = 32;  // Core2 Port A SDA
constexpr int FireBeetleTxPin = 33;  // Core2 Port A SCL
#else
constexpr int FireBeetleRxPin = 22;
constexpr int FireBeetleTxPin = UART_PIN_NO_CHANGE;
#endif
constexpr uint32_t ZigbeeUartSettleMs = 2000;
bool fireBeetleUartReady;
bool fireBeetleHeard;
uint32_t lastFireBeetleFrame;
uint32_t lastRemoteReport;
bool remoteReportReceived;
int16_t remoteTemperature = gh::InvalidTemperature;
uint16_t remoteHumidity = UINT16_MAX;
uint32_t lastRemoteHumidity;
uint16_t remoteSequence;
bool remoteLogPending;
uint32_t remoteLogPendingAt;
bool remoteHistoryLogged;
uint32_t lastRemoteLog;
#elif defined(GREENHOUSE_LOCAL_PROBE)
bool forceSetupWifi;
uint16_t localSequence;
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
#ifdef GREENHOUSE_WEB_LOGIN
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
#if defined(GREENHOUSE_PROXY_DISPLAY)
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
#if defined(GREENHOUSE_ESPNOW_SENSOR) || (defined(GREENHOUSE_BLE_SENSOR) && !defined(GREENHOUSE_LORA_GATEWAY))
int8_t coreRssi = gh::UnknownRssi;
#endif
Reading latestLive{};
bool haveLiveReading;

#if defined(GREENHOUSE_BLE_SENSOR) || defined(GREENHOUSE_LOCAL_PROBE)
constexpr size_t PendingHistoryCapacity = 8;
constexpr uint32_t HistoryRetryMs = 2000;
Reading pendingHistory[PendingHistoryCapacity];
size_t pendingHistoryStart;
size_t pendingHistoryCount;
uint32_t lastHistoryAttempt;
uint32_t historyWriteFailures;
uint32_t droppedHistorySamples;
bool historyRetryPending;

void queueHistoryReading(Reading reading) {
  const int wifiRssi = WiFi.status() == WL_CONNECTED ? WiFi.RSSI() : gh::UnknownRssi;
#ifdef GREENHOUSE_LORA_GATEWAY
  reading.setHouseSignals(wifiRssi, loraGateway.heaterOutputs());
#else
  reading.setWifiRssi(wifiRssi);
#endif
  if (pendingHistoryCount == PendingHistoryCapacity) {
    pendingHistoryStart = (pendingHistoryStart + 1) % PendingHistoryCapacity;
    --pendingHistoryCount;
    ++droppedHistorySamples;
  }
  pendingHistory[(pendingHistoryStart + pendingHistoryCount) % PendingHistoryCapacity] = reading;
  ++pendingHistoryCount;
}

void servicePendingHistory() {
  const uint32_t now = millis();
  if (!pendingHistoryCount || (historyRetryPending && now - lastHistoryAttempt < HistoryRetryMs)) {
    return;
  }
  lastHistoryAttempt = now;
  historyRetryPending = !history.append(pendingHistory[pendingHistoryStart]);
  if (historyRetryPending) {
    ++historyWriteFailures;
    return;
  }
  pendingHistoryStart = (pendingHistoryStart + 1) % PendingHistoryCapacity;
  --pendingHistoryCount;
}
#endif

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

#ifndef GREENHOUSE_ZIGBEE_SENSOR
void formatDisplayClock(char (&clock)[16]) {
  static bool clockReported;
  const time_t seconds = gh::unixTime();
  struct tm local{};
  if (!seconds || !localtime_r(&seconds, &local)) {
    return;
  }
  strftime(clock, sizeof(clock), "%H:%M:%S", &local);
  if (ntpSynchronized.load() && !clockReported) {
    char timeWithZone[24];
    strftime(timeWithZone, sizeof(timeWithZone), "%H:%M:%S %Z", &local);
    Serial.printf("NTP synchronized: %s\r\n", timeWithZone);
    clockReported = true;
  }
}
#endif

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
#if defined(GREENHOUSE_TTGO_LORA) && defined(GREENHOUSE_LORA_GATEWAY)
  const char* key = gh::gatewaySetupPassword();
  if (!*key) return;
#elif defined(GREENHOUSE_FIXED_WIFI)
  const char* key = gh::DefaultSetupWifiPassword;
#else
  const char* key = gh::validSetupWifi(setupWifi) ? setupWifi.key : gh::DefaultSetupWifiPassword;
#endif
  apRunning = WiFi.softAP(apName.c_str(), key, lastWifiChannel);
  if (apRunning) {
    setupDns.setTTL(0);
    setupDns.start(53, "*", WiFi.softAPIP());
    Serial.printf("Setup Wi-Fi: %s, http://%s/\r\n", apName.c_str(), WiFi.softAPIP().toString().c_str());
  } else {
    Serial.println("Could not start setup Wi-Fi");
  }
}

#ifdef GREENHOUSE_FIXED_WIFI
int64_t wifiRssiLogStartsAt;

bool wifiRssiLogReady() {
  return wifiRssiLogStartsAt && esp_timer_get_time() >= wifiRssiLogStartsAt;
}

int32_t scanForWifi(uint8_t (&selectedBssid)[6]) {
  Serial.println("Scanning for nearby 2.4 GHz Wi-Fi networks...");
  const int16_t count = WiFi.scanNetworks(false, true);
  int32_t selectedChannel = 0;
  int32_t strongestRssi = INT32_MIN;
  if (count < 0) {
    Serial.printf("Wi-Fi scan failed (%d)\r\n", count);
  } else {
    Serial.printf("Wi-Fi networks found: %d\r\n", count);
    for (int16_t index = 0; index < count; ++index) {
      const String ssid = WiFi.SSID(index);
      const String bssidText = WiFi.BSSIDstr(index);
      const int32_t channel = WiFi.channel(index);
      const int32_t rssi = WiFi.RSSI(index);
      Serial.printf("  %s | %s | ch %ld | %ld dBm\r\n",
                    ssid.isEmpty() ? "(hidden)" : ssid.c_str(), bssidText.c_str(),
                    static_cast<long>(channel), static_cast<long>(rssi));
      const uint8_t* bssid = WiFi.BSSID(index);
      if (ssid == settings.ssid && bssid && rssi > strongestRssi) {
        memcpy(selectedBssid, bssid, sizeof(selectedBssid));
        selectedChannel = channel;
        strongestRssi = rssi;
      }
    }
  }
  WiFi.scanDelete();
  if (selectedChannel) {
    Serial.printf("Selected %s at %02X:%02X:%02X:%02X:%02X:%02X | ch %ld | %ld dBm\r\n",
                  settings.ssid, selectedBssid[0], selectedBssid[1], selectedBssid[2],
                  selectedBssid[3], selectedBssid[4], selectedBssid[5],
                  static_cast<long>(selectedChannel), static_cast<long>(strongestRssi));
  } else {
    Serial.printf("No access point found for %s\r\n", settings.ssid);
  }
  if (!wifiRssiLogStartsAt) {
    constexpr int64_t StartupRssiDelayUs = 15LL * 1000000;
    wifiRssiLogStartsAt = esp_timer_get_time() + StartupRssiDelayUs;
  }
  return selectedChannel;
}

void formatSerialTimestamp(char (&timestamp)[40], bool clockReady) {
  const time_t seconds = gh::unixTime();
  struct tm local{};
  if (clockReady && seconds && localtime_r(&seconds, &local)) {
    strftime(timestamp, sizeof(timestamp), "%Y-%m-%d %H:%M:%S %Z", &local);
  }
  if (!timestamp[0]) {
    snprintf(timestamp, sizeof(timestamp), "uptime %lld s",
             static_cast<long long>(esp_timer_get_time() / 1000000));
  }
}

void logConnectedAccessPoint(uint32_t now) {
  constexpr uint32_t LogInterval = 5000;
  static uint32_t lastLog;
  if (!wifiRssiLogReady() || (wasConnected && now - lastLog < LogInterval)) {
    return;
  }
  lastLog = now;

  char timestamp[40]{};
  formatSerialTimestamp(timestamp, ntpSynchronized.load());
  Serial.printf("[%s] Wi-Fi AP %s | RSSI %ld dBm\r\n",
                timestamp, WiFi.BSSIDstr().c_str(), static_cast<long>(WiFi.RSSI()));
}
#endif

void connectWifi() {
  WiFi.disconnect();
#ifdef GREENHOUSE_FIXED_WIFI
  uint8_t selectedBssid[6]{};
  const int32_t channel = scanForWifi(selectedBssid);
#endif
  attemptStarted = lastAttempt = millis();
  connecting = settings.ssid[0];
#ifdef GREENHOUSE_FIXED_WIFI
  connecting = channel != 0;
#endif
#ifdef GREENHOUSE_LOCAL_PROBE
  connecting = connecting && !forceSetupWifi;
#endif
  if (connecting) {
#ifdef GREENHOUSE_ESP32_PROXY
    Serial.printf("Connecting to Wi-Fi: %s\r\n", settings.ssid);
#endif
#ifdef GREENHOUSE_FIXED_WIFI
    WiFi.begin(settings.ssid, settings.wifiPassword, channel, selectedBssid);
#elif defined(GREENHOUSE_TTGO_LORA) && defined(GREENHOUSE_LORA_GATEWAY)
    gh::connectToStrongestWifi(settings.ssid, settings.wifiPassword);
#else
    WiFi.begin(settings.ssid, settings.wifiPassword);
#endif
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
  if (applyWifi
#if defined(GREENHOUSE_TTGO_LORA) && defined(GREENHOUSE_LORA_GATEWAY)
      && !gh::wifiScanInProgress() && millis() - wifiSelectionSavedAt >= 1200
#endif
  ) {
    applyWifi = false;
    wasConnected = false;
    connectWifi();
  }
#ifdef GREENHOUSE_LOCAL_PROBE
  if (forceSetupWifi) {
    startAccessPoint();
    return;
  }
#endif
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
#ifdef GREENHOUSE_FIXED_WIFI
    logConnectedAccessPoint(now);
#endif
  } else {
    if (connecting && now - attemptStarted >= ConnectTimeout
#if defined(GREENHOUSE_TTGO_LORA) && defined(GREENHOUSE_LORA_GATEWAY)
        && !gh::wifiScanInProgress()
#endif
    ) {
      WiFi.disconnect();
      connecting = false;
    }
    if (wasConnected) {
      lastAttempt = now;
    }
    if (!connecting) {
      startAccessPoint();
      startRadio();
      if (settings.ssid[0] && now - lastAttempt >= ReconnectDelay
#if defined(GREENHOUSE_TTGO_LORA) && defined(GREENHOUSE_LORA_GATEWAY)
          && !gh::wifiScanInProgress()
#endif
      ) {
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

#elif defined(GREENHOUSE_LORA_GATEWAY)
void serviceLora() {
  const bool received = loraGateway.poll();
  const auto& report = loraGateway.latest();
  const uint32_t now = millis();
  if (received && gh::validTemperature(report.temperature)) {
    lastContact = now - 1000UL * report.bleAgeSeconds;
  }
  haveLiveReading = loraGateway.reportOnline() && gh::validTemperature(report.temperature) &&
                    now - lastContact < gh::LoraBleTimeoutMs;
  if (!haveLiveReading) {
    bleHumidity = gh::InvalidHumidity;
    // Allow time for the relay to boot and obtain its first BLE sample.
    offline.active = now - lastContact >= gh::LoraBleTimeoutMs;
    return;
  }
  offline.active = false;
  if (!received) return;

  heardSensor = true;
  bleHumidity = report.humidity;
  const uint8_t humidity = bleHumidity == gh::InvalidHumidity ? 0 : (bleHumidity + 50) / 100 + 1;
  latestLive = {gatewaySession, gatewaySession, gh::unixTime(),
                static_cast<int32_t>(esp_timer_get_time() / 1000000), static_cast<uint16_t>(report.sequence),
                report.temperature, Reading::encodeBleRssi(report.bleRssi),
                Reading::liveFlags(report.battery), humidity};
  updateTemperature(report.temperature);
  if (!haveBleLog || now - lastBleLog + 250 >= radioSettings.interval() * 1000UL) {
    haveBleLog = true;
    lastBleLog = now;
    queueHistoryReading(latestLive);
  }
}
#ifdef GREENHOUSE_TTGO_LORA
void serviceLoraDisplay() {
  static uint32_t refreshedAt;
  const uint32_t now = millis();
  if (now - refreshedAt < 200) return;
  refreshedAt = now;

  if (apRunning && WiFi.status() != WL_CONNECTED) {
    gh::showTtgoLoraSetupWifi(apName.c_str(), gh::gatewaySetupPassword());
    return;
  }
  const String ip = WiFi.status() == WL_CONNECTED ? WiFi.localIP().toString() : String();
  char clock[16] = "--:--:--";
  if (ntpSynchronized.load()) formatDisplayClock(clock);
  gh::showTtgoLoraGateway(ip.c_str(), clock,
                         haveLiveReading ? latestLive.probe : gh::InvalidTemperature, bleHumidity,
                         loraGateway.reportOnline() ? loraGateway.latest().battery : gh::UnknownBatteryPercent,
                         loraGateway.heaterOutputs(),
                         loraGateway.heard(), loraGateway.online(), gh::remoteTunnelConnected());
}
#endif
#elif defined(GREENHOUSE_BLE_SENSOR)
bool bleConfigured() {
  return memcmp(bleAddress, NoBleAddress, sizeof(bleAddress)) != 0;
}

#ifdef GREENHOUSE_FIXED_WIFI
void logBleUnavailable(uint32_t now) {
  constexpr uint32_t LogInterval = 60000;
  constexpr uint32_t ScanWarmup = 10000;
  static uint32_t lastCheck = ScanWarmup - LogInterval;
  if (now - lastCheck < LogInterval) {
    return;
  }
  lastCheck = now;

  const char* status = "No Bluetooth thermometer detected";
  if (gh::bleScanState() != gh::BleScanState::Scanning) {
    status = "Bluetooth scan unavailable";
  } else if (bleConfigured()) {
    status = "Selected Bluetooth thermometer not detected";
    gh::BleThermometer device;
    if (gh::readBleThermometer(bleAddress, device)) {
      const uint32_t observedAt = millis();
      if (gh::validTemperature(device.temperature) && observedAt - device.temperatureAt < BleReadingTimeout) {
        return;
      }
      if (observedAt - device.seenAt < BleReadingTimeout) {
        status = "Selected Bluetooth thermometer has no recent temperature reading";
      }
    }
  } else {
    gh::BleThermometer devices[gh::BleDiscoveryCapacity];
    gh::nearbyBleThermometers(devices);
    const uint32_t observedAt = millis();
    for (const auto& device : devices) {
      if (device.detected && observedAt - device.seenAt < BleReadingTimeout) {
        status = "No Bluetooth thermometer selected";
        break;
      }
    }
  }

  char timestamp[40]{};
  formatSerialTimestamp(timestamp, ntpSynchronized.load());
  if (wasConnected && wifiRssiLogReady()) {
    Serial.printf("[%s] %s | Wi-Fi AP %s | RSSI %ld dBm\r\n",
                  timestamp, status, WiFi.BSSIDstr().c_str(), static_cast<long>(WiFi.RSSI()));
  } else if (wasConnected) {
    Serial.printf("[%s] %s\r\n", timestamp, status);
  } else {
    Serial.printf("[%s] %s | Wi-Fi disconnected\r\n", timestamp, status);
  }
}
#else
void logWifiWithoutBle(uint32_t now) {
  constexpr uint32_t LogInterval = 60000;
  static uint32_t lastCheck = 0U - LogInterval;
  if (!wasConnected || now - lastCheck < LogInterval) {
    return;
  }
  lastCheck = now;

  gh::BleThermometer devices[gh::BleDiscoveryCapacity];
  gh::nearbyBleThermometers(devices);
  const uint32_t observedAt = millis();
  for (const auto& device : devices) {
    if (device.detected && observedAt - device.seenAt < BleReadingTimeout) {
      return;
    }
  }
  Serial.printf("No Bluetooth thermometer detected. Wi-Fi RSSI: %ld dBm\r\n",
                static_cast<long>(WiFi.RSSI()));
}
#endif

void serviceBle() {
#ifdef GREENHOUSE_FIXED_WIFI
  logBleUnavailable(millis());
#else
  logWifiWithoutBle(millis());
#endif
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
                bleSequence, device.temperature, Reading::encodeBleRssi(device.rssi),
                Reading::liveFlags(device.batteryPercent), humidity};
  haveLiveReading = true;
  updateTemperature(device.temperature);
  if (!haveBleLog || now - lastBleLog >= radioSettings.interval() * 1000UL) {
    haveBleLog = true;
    lastBleLog = now;
    queueHistoryReading(latestLive);
    ++bleSequence;
  }
}
#elif defined(GREENHOUSE_UART_ZIGBEE)
bool startFireBeetleUart() {
  uart_config_t config{};
  config.baud_rate = gh::ZigbeeUartBaud;
  config.data_bits = UART_DATA_8_BITS;
  config.parity = UART_PARITY_DISABLE;
  config.stop_bits = UART_STOP_BITS_1;
  config.flow_ctrl = UART_HW_FLOWCTRL_DISABLE;
  config.source_clk = UART_SCLK_APB;
  return uart_param_config(FireBeetleUart, &config) == ESP_OK &&
         uart_set_pin(FireBeetleUart, FireBeetleTxPin, FireBeetleRxPin,
                      UART_PIN_NO_CHANGE, UART_PIN_NO_CHANGE) == ESP_OK &&
         uart_driver_install(FireBeetleUart, 512, 0, 0, nullptr, 0) == ESP_OK;
}

void receiveFireBeetleReport(const gh::ZigbeeUartReport& report, uint32_t now) {
  fireBeetleHeard = true;
  lastFireBeetleFrame = now;
  if (report.kind == gh::ZigbeeUartKind::Heartbeat) {
    return;
  }
  if (report.kind == gh::ZigbeeUartKind::Temperature) {
    remoteTemperature = report.value;
    lastContact = now;
    heardSensor = true;
    updateTemperature(remoteTemperature);
  } else {
    remoteHumidity = report.value;
    lastRemoteHumidity = now;
  }
  remoteReportReceived = true;
  lastRemoteReport = now;
  if (!remoteLogPending) {
    remoteLogPendingAt = now;
  }
  remoteLogPending = true;
}

void serviceFireBeetleUart() {
  if (!fireBeetleUartReady) {
    return;
  }
  static char line[24];
  static size_t length;
  static bool discardLine;
  const uint32_t now = millis();
  uint8_t input[128];
  const int count = uart_read_bytes(FireBeetleUart, input, sizeof(input), 0);
  for (int i = 0; i < count; ++i) {
    const char ch = input[i];
    if (ch == '\n') {
      line[length] = '\0';
      gh::ZigbeeUartReport report;
      if (!discardLine && gh::parseZigbeeUartReport(line, report)) {
        receiveFireBeetleReport(report, now);
      }
      length = 0;
      discardLine = false;
    } else if (ch != '\r' && !discardLine) {
      if (ch >= ' ' && ch <= '~' && length < sizeof(line) - 1) {
        line[length++] = ch;
      } else {
        discardLine = true;
      }
    }
  }

  offline.active = now - lastContact >= gh::ZigbeeUartSensorTimeoutMs;
  if (remoteHumidity != UINT16_MAX && now - lastRemoteHumidity >= gh::ZigbeeUartSensorTimeoutMs) {
    remoteHumidity = UINT16_MAX;
  }
  haveLiveReading = heardSensor && !offline.active;
  latestLive.probe = haveLiveReading ? remoteTemperature : gh::InvalidTemperature;
  latestLive.gatewaySession = gatewaySession;
  if (remoteLogPending && now - remoteLogPendingAt >= ZigbeeUartSettleMs &&
      (!remoteHistoryLogged || now - lastRemoteLog >= radioSettings.interval() * 1000UL)) {
    const uint8_t humidity = remoteHumidity == UINT16_MAX ? 0 : (remoteHumidity + 50) / 100 + 1;
    const uint32_t age = now - lastRemoteReport;
    const uint32_t unixNow = gh::unixTime();
    const Reading reading{gatewaySession, gatewaySession, unixNow ? unixNow - age / 1000 : 0,
                          static_cast<int32_t>((esp_timer_get_time() / 1000 - age) / 1000), remoteSequence++,
                          latestLive.probe, 0, Reading::liveFlags(UINT8_MAX), humidity};
    history.append(reading);
    remoteHistoryLogged = true;
    lastRemoteLog = now;
    remoteLogPending = false;
  }
}
#elif defined(GREENHOUSE_LOCAL_PROBE)
void serviceLocalProbe() {
  const uint32_t now = millis();
  const uint16_t interval = radioSettings.interval();
  int16_t temperature;
  uint16_t batteryMv;
  if (gh::sampleTtgoProbe(interval, temperature, batteryMv)) {
    if (gh::validTemperature(temperature)) {
      lastContact = now;
    }
    latestLive = {gatewaySession, gatewaySession, gh::unixTime(),
                  static_cast<int32_t>(esp_timer_get_time() / 1000000), localSequence++,
                  temperature, batteryMv, Reading::liveFlags(255), 0};
    haveLiveReading = true;
    updateTemperature(temperature);
    queueHistoryReading(latestLive);
  }
  offline.active = now - lastContact >= 3000UL * interval;
}

void serviceLocalDisplay() {
  static uint32_t refreshedAt;
  const uint32_t now = millis();
  if (now - refreshedAt < 500) {
    return;
  }
  refreshedAt = now;
  const String ip = apRunning ? WiFi.softAPIP().toString() :
                    wasConnected ? WiFi.localIP().toString() : String();
  char clock[16] = "NTP pending";
  if (ntpSynchronized.load()) {
    formatDisplayClock(clock);
  }
  gh::showTtgoStatus(clock, ip.c_str(), apRunning ? apName.c_str() : settings.ssid, apRunning,
                    haveLiveReading ? latestLive.probe : gh::InvalidTemperature, latestLive.batteryMv(),
                    wasConnected ? WiFi.RSSI() : gh::UnknownRssi);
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
#ifdef GREENHOUSE_LORA_GATEWAY
              offline.active ? "No greenhouse temperature received through LoRa in five minutes."
#elif defined(GREENHOUSE_BLE_SENSOR)
              offline.active ? "No greenhouse Bluetooth temperature received in five minutes."
#elif defined(GREENHOUSE_ZIGBEE_SENSOR) || defined(GREENHOUSE_UART_ZIGBEE)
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
#if defined(GREENHOUSE_LORA_GATEWAY) && defined(GREENHOUSE_FIRMWARE_PULL)
  const String& path = web.uri();
  const bool allowSetup = path == "/settings" || path == "/settings/wifi" || path == "/api/wifi/scan";
  return gh::authorizeGatewayWeb(web, post ? &csrf : nullptr, allowSetup);
#elif defined(GREENHOUSE_WEB_LOGIN)
  const char* password = webPassword.isEmpty() ? gh::DefaultSetupLogin : webPassword.c_str();
  return gh::authorizeWeb(web, Realm, password, post ? &csrf : nullptr);
#else
  web.sendHeader("Cache-Control", "no-store");
  if (post && web.arg("csrf") != csrf) {
    web.send(403, "text/plain", "Open Settings again and retry.");
    return false;
  }
  return true;
#endif
}

#ifdef GREENHOUSE_WEB_LOGIN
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

#ifndef GREENHOUSE_FIXED_WIFI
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
#ifdef GREENHOUSE_LOCAL_PROBE
    forceSetupWifi = false;
#endif
#if defined(GREENHOUSE_LOCAL_PROBE)
    if (viaSetupWifi() && settings.ssid[0]) {
      web.send(200, "text/plain", "Wi-Fi saved. Join your home Wi-Fi and open the IP shown on the TTGO.");
    } else {
      returnToSettings();
    }
#elif defined(GREENHOUSE_ZIGBEE_SENSOR)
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
#if defined(GREENHOUSE_TTGO_LORA) && defined(GREENHOUSE_LORA_GATEWAY)
    wifiSelectionSavedAt = millis();
#endif
    applyWifi = true;
  }
}

#endif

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

#ifdef GREENHOUSE_TOUCH_PROXY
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
#if defined(GREENHOUSE_T190) && defined(GREENHOUSE_LORA_GATEWAY)
  // Use the settings form route already forwarded by the remote tunnel.
  if (web.hasArg("keepAliveMode")) {
    const String mode = web.arg("keepAliveMode");
    if (mode == "on") keepAliveLedMode.store(KeepAliveLedMode::On);
    else if (mode == "off") keepAliveLedMode.store(KeepAliveLedMode::Off);
    else if (mode == "pulse") keepAliveLedMode.store(KeepAliveLedMode::Pulse);
    else {
      web.send(400, "text/plain", "Choose LED on, LED off, or Resume pulse.");
      return;
    }
    returnToSettings();
    return;
  }
  if (web.hasArg("keepAliveInterval") || web.hasArg("keepAliveBrightness")) {
    const String intervalText = web.arg("keepAliveInterval");
    const String brightnessText = web.arg("keepAliveBrightness");
    const bool digitsOnly = intervalText.length() && brightnessText.length() &&
        strspn(intervalText.c_str(), "0123456789") == intervalText.length() &&
        strspn(brightnessText.c_str(), "0123456789") == brightnessText.length();
    const unsigned long interval = strtoul(intervalText.c_str(), nullptr, 10);
    const unsigned long brightness = strtoul(brightnessText.c_str(), nullptr, 10);
    if (!digitsOnly || interval < 1 || interval > KeepAliveLedSettings::MaxInterval || brightness > UINT8_MAX) {
      web.send(400, "text/plain", "Enter an LED interval of 1 through 3600 seconds and a brightness of 0 through 255.");
      return;
    }
    const uint32_t packed = (interval << 8) | brightness;
    if (packed != keepAliveLedConfig.load()) {
      if (!settingsStorage || !preferences.putUInt(KeepAliveLedKey, packed)) {
        web.send(500, "text/plain", "Could not save the LED settings to flash.");
        return;
      }
      keepAliveLedConfig.store(packed);
    }
    returnToSettings();
    return;
  }
  if (web.hasArg("backlightMode")) {
    const String mode = web.arg("backlightMode");
    if (mode != "always" && mode != "key") {
      web.send(400, "text/plain", "Choose Always on or On when key pressed.");
      return;
    }
    const bool onKey = mode == "key";
    if (backlightOnKey != onKey) {
      if (!settingsStorage || !preferences.putBool(BacklightKey, onKey)) {
        web.send(500, "text/plain", "Could not save the backlight setting to flash.");
        return;
      }
      backlightOnKey = onKey;
      backlightWakeActive = false;
      backlightPressPending.store(false, std::memory_order_relaxed);
      serviceBacklight();
    }
    returnToSettings();
    return;
  }
#endif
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
#elif defined(GREENHOUSE_BLE_SENSOR) && !defined(GREENHOUSE_LORA_GATEWAY)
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
#elif defined(GREENHOUSE_ZIGBEE_SENSOR)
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
#ifdef GREENHOUSE_LORA_GATEWAY
  return !loraGateway.heard() ? "Waiting for LoRa relay" :
         !loraGateway.online() ? "LoRa relay offline" :
         !haveLiveReading ? "LoRa online · waiting for remote Bluetooth temperature" :
         "LoRa relay and Bluetooth sensor online";
#elif defined(GREENHOUSE_BLE_SENSOR)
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
#elif defined(GREENHOUSE_UART_ZIGBEE)
  return !fireBeetleUartReady ? "FireBeetle UART unavailable" :
         !fireBeetleHeard ? "Waiting for FireBeetle UART" :
         millis() - lastFireBeetleFrame >= gh::ZigbeeUartLinkTimeoutMs ? "FireBeetle UART offline" :
         offline.active ? "Zigbee thermometer offline" :
         heardSensor ? "Zigbee thermometer online" : "Waiting for Zigbee thermometer";
#elif defined(GREENHOUSE_LOCAL_PROBE)
  return offline.active ? "DS18B20 probe offline" :
         !haveLiveReading ? "Waiting for DS18B20" :
         gh::validTemperature(latestLive.probe) ? "DS18B20 probe online" : "DS18B20 reading unavailable";
#else
  return !radioSettings.paired() ? "Sensor is unpaired" :
         !espNowReady ? "ESP-NOW unavailable" :
         offline.active ? "Sensor offline" :
         heardSensor ? "Sensor online" : "Waiting for sensor";
#endif
}

#ifdef GREENHOUSE_UART_ZIGBEE
bool handleFireBeetleUsbCommand(const char* line) {
  if (strcasecmp(line, "ZIGBEE STATUS") != 0) {
    return false;
  }
  Serial.printf("Zigbee: %s\n", sensorStatus());
  if (remoteReportReceived) {
    Serial.printf("Last Zigbee report: %lu s ago\n",
                  static_cast<unsigned long>((millis() - lastRemoteReport) / 1000));
  }
  if (haveLiveReading) {
    Serial.printf("Zigbee temperature: %.2f C\n", remoteTemperature / 100.0);
  }
  if (remoteHumidity != UINT16_MAX) {
    Serial.printf("Zigbee humidity: %.2f%% RH\n", remoteHumidity / 100.0);
  }
  if (apRunning) {
    const bool defaultKey = !gh::validSetupWifi(setupWifi) || strcmp(setupWifi.key, gh::DefaultSetupWifiPassword) == 0;
    Serial.printf("Setup Wi-Fi: %s, %s, password %s\n", apName.c_str(), gh::SetupUrl,
                  defaultKey ? "default" : "custom");
  }
  return true;
}
#endif

#if defined(GREENHOUSE_PROXY_DISPLAY)
constexpr int HeaderHeight = 50;

#ifdef GREENHOUSE_TOUCH_PROXY
bool latestTemperatureOutsideLimits() {
  return haveLiveReading && gh::validTemperature(latestLive.probe) &&
         (latestLive.probe < settings.lowerLimit || latestLive.probe > settings.upperLimit);
}

#ifdef GREENHOUSE_CYD_PROXY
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
#else
void setTemperatureLed(uint32_t color, uint8_t brightness) {
  const auto component = [color, brightness](int shift) {
    return static_cast<uint8_t>((((color >> shift) & 0xff) * brightness + 50) / 100);
  };
  neopixelWrite(NeoPixelPin, component(16), component(8), component(0));
}

void beginTemperatureLed() {
  setTemperatureLed(0, 0);
}
#endif

void serviceTemperatureLed() {
#ifdef GREENHOUSE_CYD_PROXY
  if (!ledOffTimer) {
    return;
  }
#else
  static bool ledLit;
#endif
  static bool alarmLedActive;
  static uint32_t lastFlash;
  const bool shouldFlash = temperatureLedSettings.enabled && heardSensor && !offline.active &&
                           latestLive.gatewaySession == gatewaySession && latestTemperatureOutsideLimits();
  const uint32_t now = millis();
#ifdef GREENHOUSE_CYD_PROXY
  if (!shouldFlash && alarmLedActive) {
    esp_timer_stop(ledOffTimer);
    setTemperatureLed(0, 0);
  }
#else
  if (ledLit && (!shouldFlash || now - lastFlash >= LedFlashDurationMs)) {
    setTemperatureLed(0, 0);
    ledLit = false;
  }
#endif
  if (shouldFlash && (!alarmLedActive || now - lastFlash >= temperatureLedSettings.periodSeconds * 1000UL)) {
    setTemperatureLed(temperatureLedSettings.color, temperatureLedSettings.brightness);
#ifdef GREENHOUSE_CYD_PROXY
    if (esp_timer_start_once(ledOffTimer, LedFlashDurationMs * 1000UL) != ESP_OK) {
      setTemperatureLed(0, 0);
    }
#else
    ledLit = true;
#endif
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
#ifdef GREENHOUSE_TOUCH_PROXY
#if defined(GREENHOUSE_BLE_SENSOR) || defined(GREENHOUSE_UART_ZIGBEE)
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
#ifdef GREENHOUSE_TOUCH_PROXY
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
#ifdef GREENHOUSE_TOUCH_PROXY
  const int left = (display.width() - Size) / 2;
  constexpr int QuietZone = 12;
  display.fillRect(left, 32, Size, Size, TFT_WHITE);
  display.qrcode(qr.c_str(), left + QuietZone, 32 + QuietZone, Size - 2 * QuietZone, 4);
#else
  display.qrcode(qr.c_str(), (display.width() - Size) / 2, 32, Size, 4, true);
#endif
  display.setTextSize(1);
#ifdef GREENHOUSE_TOUCH_PROXY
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
#ifdef GREENHOUSE_CORE2_UART_PROXY
  display.drawString("A  Back", display.width() - 12, 229);
#else
  display.drawString("A  Back   B  Switch", display.width() - 12, 229);
#endif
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
  char clock[16] = "NTP pending";
  formatDisplayClock(clock);
  if (redraw) {
    drawStatusHeader();
  }
  if (redraw || strcmp(clock, previousClock) != 0) {
#ifdef GREENHOUSE_TOUCH_PROXY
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
#ifdef GREENHOUSE_TOUCH_PROXY
  updateHeaderTemperature(now, redraw);
#endif

#ifdef GREENHOUSE_TOUCH_PROXY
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
#ifdef GREENHOUSE_TOUCH_PROXY
  if (!gh::validSetupWifi(setupWifi) || strcmp(setupWifi.key, gh::DefaultSetupWifiPassword) == 0) {
    snprintf(lines[2], sizeof(lines[2]), "Setup Wi-Fi %s", gh::DefaultSetupWifiPassword);
  } else if (apRunning) {
    strlcpy(lines[2], "Scan setup QR", sizeof(lines[2]));
  }
#elif defined(GREENHOUSE_CORE2_UART_PROXY)
  if (haveLiveReading && gh::validTemperature(latestLive.probe)) {
    snprintf(lines[2], sizeof(lines[2]), "%.2f C", latestLive.probe / 100.0);
  } else {
    strlcpy(lines[2], "No reading", sizeof(lines[2]));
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
#elif defined(GREENHOUSE_UART_ZIGBEE)
#ifdef GREENHOUSE_CORE2_UART_PROXY
  if (apRunning) {
    if (!gh::validSetupWifi(setupWifi) || strcmp(setupWifi.key, gh::DefaultSetupWifiPassword) == 0) {
      snprintf(lines[4], sizeof(lines[4]), "Setup Wi-Fi key %s", gh::DefaultSetupWifiPassword);
    } else {
      strlcpy(lines[4], "Press A to scan setup Wi-Fi QR", sizeof(lines[4]));
    }
  }
#endif
  if (remoteHumidity != UINT16_MAX) {
    snprintf(lines[5], sizeof(lines[5]), "Humidity %.1f%% RH", remoteHumidity / 100.0);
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
#ifdef GREENHOUSE_TOUCH_PROXY
#ifdef GREENHOUSE_BLE_SENSOR
  const int batteryPercent = latestLive.batteryPercent();
  if (haveLiveReading && batteryPercent >= 0) {
    snprintf(lines[7], sizeof(lines[7]), "Sensor battery %d%%", batteryPercent);
  } else {
    strlcpy(lines[7], "Sensor battery --", sizeof(lines[7]));
  }
#else
  if (haveLiveReading && latestLive.batteryMv()) {
    snprintf(lines[7], sizeof(lines[7]), "Sensor battery %.2f V", latestLive.batteryMv() / 1000.0);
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
#ifdef GREENHOUSE_TOUCH_PROXY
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
#ifndef GREENHOUSE_TOUCH_PROXY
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

#ifdef GREENHOUSE_TOUCH_PROXY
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
#if defined(GREENHOUSE_BLE_SENSOR) || defined(GREENHOUSE_UART_ZIGBEE)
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

#if defined(GREENHOUSE_ZIGBEE_SENSOR) || defined(GREENHOUSE_BLE_SENSOR) || defined(GREENHOUSE_LOCAL_PROBE)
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
  char sensorFields[96];
#ifdef GREENHOUSE_LORA_GATEWAY
  snprintf(sensorFields, sizeof(sensorFields), ",\"bluetooth\":true,\"humidity\":%s,\"batteryPercent\":%s,\"heaterState\":%u",
           humidity, battery, loraGateway.heaterOutputs());
#else
  snprintf(sensorFields, sizeof(sensorFields), ",\"bluetooth\":true,\"humidity\":%s,\"batteryPercent\":%s",
           humidity, battery);
#endif
#elif defined(GREENHOUSE_UART_ZIGBEE)
  char sensorFields[90];
  const long age = remoteReportReceived ? static_cast<long>((millis() - lastRemoteReport) / 1000) : -1;
  snprintf(sensorFields, sizeof(sensorFields), ",\"zigbeeSerial\":true,\"humidity\":%d,\"reportAge\":%ld",
           remoteHumidity == UINT16_MAX ? -1 : static_cast<int>(remoteHumidity), age);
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
  char runtimeFields[128];
#if defined(GREENHOUSE_BLE_SENSOR) || defined(GREENHOUSE_LOCAL_PROBE)
  snprintf(runtimeFields, sizeof(runtimeFields),
           ",\"uptimeSeconds\":%lu,\"historyWriteFailures\":%lu,\"historyDroppedSamples\":%lu,\"wifiRssiHistory\":true",
           static_cast<unsigned long>(millis() / 1000), static_cast<unsigned long>(historyWriteFailures),
           static_cast<unsigned long>(droppedHistorySamples));
#else
  snprintf(runtimeFields, sizeof(runtimeFields), ",\"uptimeSeconds\":%lu",
           static_cast<unsigned long>(millis() / 1000));
#endif
  snprintf(status, sizeof(status),
           "{\"sensor\":\"%s\",\"alarm\":\"%s\",\"storage\":%s,\"clock\":%s,\"latest\":%s,"
           "\"batteryMv\":%u,\"interval\":%u,\"historyVersion\":\"%08lx-%08lx\"%s%s%s",
           sensorStatus(), temperatureAlarm(), history.writable() ? "true" : "false", gh::unixTime() ? "true" : "false",
           latest, static_cast<unsigned>(
#ifdef GREENHOUSE_ZIGBEE_SENSOR
               zigbeeReading.batteryMv
#else
               haveLiveReading ? latestLive.batteryMv() : 0
#endif
           ), radioSettings.interval(),
           static_cast<unsigned long>(gatewaySession), static_cast<unsigned long>(history.revision()),
           sensorFields, runtimeFields, withHistory ? ",\"rows\":[" : "}");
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

void sendHistory(size_t limit) {
  if (!authorize()) {
    return;
  }
#if defined(GREENHOUSE_T190) && defined(GREENHOUSE_LORA_GATEWAY)
  // The local TCP hop also carries tunnel requests. Send fewer, larger writes
  // and avoid delaying the HTTP chunk headers behind unacknowledged data.
  constexpr size_t HistoryChunkSize = 3072;
  web.client().setNoDelay(true);
#else
  constexpr size_t HistoryChunkSize = 640;
#endif
  char status[ReadingStatusSize];
  formatReadingStatus(status, true);
  web.sendHeader("X-CSRF-Token", csrf);
  web.setContentLength(CONTENT_LENGTH_UNKNOWN);
  web.send(200, "application/json", "");
  web.sendContent(status);
  String chunk;
  chunk.reserve(HistoryChunkSize + 128);
  bool first = true;
  const bool read = history.visit([&](const Reading& reading) {
    if (!web.client().connected()) {
      return false;
    }
    const char* separator = first ? "" : ",";
    first = false;
    char row[80];
#ifdef GREENHOUSE_LORA_GATEWAY
    if (reading.isHeaterEvent()) {
      snprintf(row, sizeof(row), "%s[%lu,%d,0,%d,-1,null,null,%d,null,%u,%u,%d]", separator,
               static_cast<unsigned long>(readingTime(reading)), reading.probe,
               static_cast<int>(reading.humidityPlusOne) - 1, -static_cast<int>(reading.batteryOrBleRssi & 0xff),
               (reading.flags & 3) + 1U, (reading.flags >> 2) & 3U, -static_cast<int>(reading.batteryOrBleRssi >> 8));
    } else
#endif
    {
#ifdef GREENHOUSE_ZIGBEE_SENSOR
    snprintf(row, sizeof(row), "%s[%lu,%d,%u,%d,%d,%u,%d]", separator,
             static_cast<unsigned long>(readingTime(reading)), reading.probe, reading.batteryMv(),
             static_cast<int>(reading.humidityPlusOne) - 1, reading.batteryPercent(), reading.pressure,
             reading.humidityHundredths == gh::ZigbeeUnknownHumidity ? -1 : reading.humidityHundredths);
#elif defined(GREENHOUSE_BLE_SENSOR) || defined(GREENHOUSE_LOCAL_PROBE)
    char wifiRssi[5] = "null";
    const int wifi = reading.wifiRssi();
    if (gh::validRssi(wifi)) {
      snprintf(wifiRssi, sizeof(wifiRssi), "%d", wifi);
    }
    char bleRssi[5] = "null";
#ifdef GREENHOUSE_BLE_SENSOR
    const int ble = reading.bleRssi();
    if (gh::validRssi(ble)) {
      snprintf(bleRssi, sizeof(bleRssi), "%d", ble);
    }
#endif
    char heaterState[12]{};
#ifdef GREENHOUSE_LORA_GATEWAY
    if (reading.hasHouseSignals()) {
      snprintf(heaterState, sizeof(heaterState), ",null,%u", reading.heaterOutputs());
    }
#endif
    snprintf(row, sizeof(row), "%s[%lu,%d,%u,%d,%d,null,null,%s,%s%s]", separator,
             static_cast<unsigned long>(readingTime(reading)), reading.probe, reading.batteryMv(),
             static_cast<int>(reading.humidityPlusOne) - 1, reading.batteryPercent(), bleRssi, wifiRssi, heaterState);
#elif defined(GREENHOUSE_UART_ZIGBEE)
    snprintf(row, sizeof(row), "%s[%lu,%d,%u,%d,%d]", separator,
             static_cast<unsigned long>(readingTime(reading)), reading.probe, reading.batteryMv(),
             static_cast<int>(reading.humidityPlusOne) - 1, reading.batteryPercent());
#else
    snprintf(row, sizeof(row), "%s[%lu,%d,%u]", separator,
             static_cast<unsigned long>(readingTime(reading)), reading.probe, reading.batteryMv());
#endif
    }
    chunk += row;
    if (chunk.length() >= HistoryChunkSize) {
      web.sendContent(chunk);
      chunk = "";
    }
    return true;
  }, limit);
  if (!read) {
    Serial.println("Could not read saved history.");
    web.client().stop();
    return;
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
#if defined(GREENHOUSE_BLE_SENSOR) || defined(GREENHOUSE_LOCAL_PROBE)
  pendingHistoryStart = pendingHistoryCount = 0;
  historyRetryPending = false;
#endif
  web.sendHeader("Location", "/history");
  web.send(303);
}

void showDashboard() {
  if (authorize()) {
    sendDashboard(web);
  }
}

#ifdef GREENHOUSE_LORA_GATEWAY
bool authorizeHouseHeaters(bool post = false) {
  if (!viaSetupWifi()) return authorize(post);
  web.send(403, "text/plain", "Open heater controls on the house network.");
  return false;
}
#endif

void startWeb() {
  web.on("/", HTTP_GET, [] {
#ifndef GREENHOUSE_FIXED_WIFI
    if (viaSetupWifi()) {
#if defined(GREENHOUSE_TTGO_LORA) && defined(GREENHOUSE_LORA_GATEWAY)
      gh::redirectToSetup(web, gh::SetupSettingsUrl);
#elif defined(GREENHOUSE_LOCAL_PROBE)
      gh::sendSetupHome(web, "Greenhouse sensor setup");
#else
      gh::sendSetupHome(web, "Greenhouse proxy setup");
#endif
      return;
    }
#endif
    showDashboard();
  });
  web.on("/history", HTTP_GET, showDashboard);
#ifdef GREENHOUSE_LORA_GATEWAY
  web.on("/lora", HTTP_GET, [] {
    if (authorize()) loraGateway.sendStatus(web);
  });
  web.on("/heaters", HTTP_GET, [] {
    if (authorizeHouseHeaters()) loraGateway.showHeaters(web, csrf);
  });
  web.on("/heater/status", HTTP_GET, [] {
    if (authorizeHouseHeaters()) loraGateway.heaterStatus(web);
  });
  web.on("/heater/config", HTTP_POST, [] {
    if (authorizeHouseHeaters(true)) loraGateway.saveHeaters(web);
  });
  web.on("/heater/send", HTTP_POST, [] {
    if (authorizeHouseHeaters(true)) loraGateway.switchHeater(web);
  });
#endif
  web.onNotFound([] {
    if (viaSetupWifi() && (web.method() == HTTP_GET || web.method() == HTTP_HEAD)) {
#if defined(GREENHOUSE_TTGO_LORA) && defined(GREENHOUSE_LORA_GATEWAY)
      gh::redirectToSetup(web, gh::SetupSettingsUrl);
#else
      gh::redirectToSetup(web);
#endif
    } else {
      web.send(404, "text/plain", "Page not found.");
    }
  });
#if defined(GREENHOUSE_TTGO_LORA) && defined(GREENHOUSE_LORA_GATEWAY)
  web.on("/api/wifi/scan", HTTP_POST, [] { if (authorize(true)) gh::startWifiScan(web); });
  web.on("/api/wifi/scan", HTTP_GET, [] { if (authorize()) gh::sendWifiScan(web); });
#endif
  web.on("/api/status", HTTP_GET, sendReadingStatus);
  web.on("/api/history", HTTP_GET, [] { sendHistory(SIZE_MAX); });
#ifdef GREENHOUSE_LORA_GATEWAY
  web.on("/api/history/recent", HTTP_GET, [] { sendHistory(25); });
#endif
  web.on("/history/clear", HTTP_POST, clearHistory);
  web.on("/settings", HTTP_GET, [] {
    if (authorize()) {
#ifdef GREENHOUSE_TOUCH_PROXY
      const auto* led = &temperatureLedSettings;
#else
      const TemperatureLedSettings* led = nullptr;
#endif
      web.send(200, "text/html; charset=utf-8",
               settingsPage(csrf, settings.ssid, settings.wifiPassword[0] != 0, settings.pushToken,
                            settings.pushUser, settings.lowerLimit, settings.upperLimit, settings.lowerAlert,
                            settings.upperAlert, settings.offlineAlert, pushStatus, radioSettings.interval(),
#if defined(GREENHOUSE_BLE_SENSOR) && !defined(GREENHOUSE_LORA_GATEWAY)
                            false, "", led, bluetoothSettings()));
#elif defined(GREENHOUSE_ZIGBEE_SENSOR)
                            gh::hasZigbeeSensor(zigbeeAddress), sensorStatus(), led));
#elif defined(GREENHOUSE_T190) && defined(GREENHOUSE_LORA_GATEWAY)
                            false, "", led, "", backlightOnKey, currentKeepAliveLed()));
#elif defined(GREENHOUSE_LOCAL_PROBE) || defined(GREENHOUSE_UART_ZIGBEE) || defined(GREENHOUSE_LORA_GATEWAY)
                            false, "", led));
#else
                            radioSettings.paired(), pairing.status(), led));
#endif
    }
  });
#ifndef GREENHOUSE_FIXED_WIFI
  web.on("/settings/wifi", HTTP_POST, saveWifi);
#if !defined(GREENHOUSE_TTGO_LORA) || !defined(GREENHOUSE_LORA_GATEWAY)
  web.on("/settings/setup-wifi", HTTP_POST, saveSetupWifiPassword);
#endif
#endif
#ifdef GREENHOUSE_WEB_LOGIN
  web.on("/settings/password", HTTP_POST, saveWebPassword);
#endif
  web.on("/settings/pushover", HTTP_POST, savePush);
  web.on("/settings/temperature", HTTP_POST, saveTemperatureLimits);
#ifdef GREENHOUSE_TOUCH_PROXY
  web.on("/settings/alarm-led", HTTP_POST, saveTemperatureLedSettings);
#endif
  web.on("/settings/test", HTTP_POST, testPush);
  web.on("/settings/sampling", HTTP_POST, saveSampling);
#if defined(GREENHOUSE_BLE_SENSOR) && !defined(GREENHOUSE_LORA_GATEWAY)
  web.on("/settings/bluetooth", HTTP_POST, saveBluetoothSensor);
#elif defined(GREENHOUSE_ZIGBEE_SENSOR)
  web.on("/settings/zigbee", HTTP_POST, startZigbeePairing);
#elif defined(GREENHOUSE_ESPNOW_SENSOR)
  web.on("/settings/radio", HTTP_POST, saveRadioPassword);
#endif
#ifdef GREENHOUSE_LILYGO_OTA
  gh::registerFirmwareUpdate(web, preferences, settingsStorage
#if defined(GREENHOUSE_T190) && defined(GREENHOUSE_LORA_GATEWAY) && defined(GREENHOUSE_FIRMWARE_PULL)
                             , onLocalFirmwareUpload
#endif
                             );
#ifdef GREENHOUSE_FIRMWARE_PULL
  gh::registerFirmwareDownload(web, csrf);
#endif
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
#ifdef GREENHOUSE_TOUCH_PROXY
  beginTemperatureLed();
  startupAt = millis();
  pinMode(FactoryResetPin, INPUT_PULLUP);
  resetButtonHeld = digitalRead(FactoryResetPin) == LOW;
  resetPressedAt = startupAt;
  proxyDisplay.beginDisplay();
  lastScreenTouch = millis();
#ifdef GREENHOUSE_WROVER_PROXY
  Serial.printf("ST7789 display %d x %d, CST820 touch\n", proxyDisplay.width(), proxyDisplay.height());
#else
  Serial.printf("CYD display %d x %d, CST820 touch\n", proxyDisplay.width(), proxyDisplay.height());
#endif
#elif defined(GREENHOUSE_LOCAL_PROBE)
  gh::beginTtgoWifiSensor();
#elif defined(GREENHOUSE_PROXY_DISPLAY)
  auto config = M5.config();
  config.internal_imu = false;
  config.internal_rtc = false;
  config.internal_mic = false;
  config.internal_spk = false;
#ifdef GREENHOUSE_CORE2_UART_PROXY
  config.external_display_value = 0;
#endif
  config.output_power = false;
  M5.begin(config);
  M5.Display.setRotation(1);
  M5.Display.setBrightness(72);
#endif
#if defined(GREENHOUSE_PROXY_DISPLAY)
  drawStatusHeader();
#endif

  WiFi.persistent(false);
  WiFi.mode(WIFI_STA);
  WiFi.setAutoReconnect(false);
#ifdef GREENHOUSE_ESP32_PROXY
  WiFi.onEvent([](arduino_event_id_t, arduino_event_info_t info) {
    Serial.printf("Wi-Fi station disconnected, reason %u\r\n",
                  static_cast<unsigned>(info.wifi_sta_disconnected.reason));
  }, ARDUINO_EVENT_WIFI_STA_DISCONNECTED);
#endif
  esp_wifi_set_country_code("NL", false);
  esp_wifi_set_ps(WifiPowerSave);
  lastContact = millis();

  uint8_t mac[6]{};
  esp_read_mac(mac, ESP_MAC_WIFI_STA);
  radioSettings.begin("Gateway", "ghsettings");
  settingsStorage = preferences.begin("greenhouse", false, "ghsettings");
#if defined(GREENHOUSE_T190) && defined(GREENHOUSE_LORA_GATEWAY)
  backlightOnKey = settingsStorage && preferences.getBool(BacklightKey, false);
  if (settingsStorage) {
    const uint32_t storedLed = preferences.getUInt(KeepAliveLedKey, KeepAliveLedDefault);
    const uint32_t interval = storedLed >> 8;
    if (interval >= 1 && interval <= KeepAliveLedSettings::MaxInterval) keepAliveLedConfig.store(storedLed);
  }
#endif
#if defined(GREENHOUSE_TTGO_LORA) && defined(GREENHOUSE_LORA_GATEWAY)
  if (WiFi.getMode() != WIFI_OFF) gh::beginGatewaySetupPassword(preferences, settingsStorage);
#endif
#ifdef GREENHOUSE_TOUCH_PROXY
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
#ifdef GREENHOUSE_WIFI_DEFAULTS
  bool wifiDefaultsNeeded = true;
#endif
  if (settingsStorage) {
    const size_t size = preferences.getType("config") == PT_BLOB ? preferences.getBytesLength("config") : 0;
    if (size == LegacySettingsSize || size == sizeof(settings)) {
      preferences.getBytes("config", &settings, size);
#if defined(GREENHOUSE_WIFI_DEFAULTS) && !defined(GREENHOUSE_FIXED_WIFI)
      wifiDefaultsNeeded = false;
#endif
      if (size == LegacySettingsSize) {
        settings.upperLimit = max<int16_t>(DefaultUpperLimit, settings.lowerLimit + 100);
      }
    }
#ifdef GREENHOUSE_WEB_LOGIN
    webPassword = preferences.getString(gh::WebPasswordKey, "");
#endif
#if defined(GREENHOUSE_BLE_SENSOR) && !defined(GREENHOUSE_LORA_GATEWAY)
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
#ifdef GREENHOUSE_TOUCH_PROXY
    TemperatureLedSettings savedLed;
    if (preferences.getType(TemperatureLedKey) == PT_BLOB &&
        preferences.getBytesLength(TemperatureLedKey) == sizeof(savedLed) &&
        preferences.getBytes(TemperatureLedKey, &savedLed, sizeof(savedLed)) == sizeof(savedLed) &&
        validTemperatureLedSettings(savedLed)) {
      temperatureLedSettings = savedLed;
    }
#endif
  }
#ifdef GREENHOUSE_WIFI_DEFAULTS
#ifdef GREENHOUSE_ESP32_PROXY
  constexpr auto& defaultWifiSsid = Esp32WifiSsid;
  constexpr auto& defaultWifiPassword = Esp32WifiPassword;
#else
  constexpr auto& defaultWifiSsid = WroverWifiSsid;
  constexpr auto& defaultWifiPassword = WroverWifiPassword;
#endif
  static_assert(sizeof(defaultWifiSsid) > 1 && sizeof(defaultWifiSsid) <= sizeof(settings.ssid),
                "The default Wi-Fi SSID must contain 1 to 32 bytes");
  static_assert(sizeof(defaultWifiPassword) >= 9 && sizeof(defaultWifiPassword) <= sizeof(settings.wifiPassword),
                "The default Wi-Fi password must contain 8 to 63 bytes");
  if (wifiDefaultsNeeded) {
    strlcpy(settings.ssid, defaultWifiSsid, sizeof(settings.ssid));
    strlcpy(settings.wifiPassword, defaultWifiPassword, sizeof(settings.wifiPassword));
  }
#endif
  if (!gh::validSetupWifi(setupWifi)) {
    gh::SetupWifi generated{};
    strlcpy(generated.ssid, installationName, sizeof(generated.ssid));
    strlcpy(generated.key, gh::DefaultSetupWifiPassword, sizeof(generated.key));
    if (!radioSettings.setSetupWifi(generated)) {
      Serial.println("Could not store the default setup Wi-Fi profile");
    }
  }
#ifdef GREENHOUSE_FIXED_WIFI
  apName = gh::setupNetworkName(installationName, GatewaySetupTarget);
#else
  apName = gh::setupNetworkName(gh::validSetupWifi(setupWifi) ? setupWifi.ssid : installationName, GatewaySetupTarget);
#endif
  Serial.printf("PSRAM: %u bytes\r\n", ESP.getPsramSize());
  const bool historyReady = history.begin();
  if (!historyReady) {
    Serial.println("Could not open history storage");
  } else {
    Serial.printf("History loaded: %u readings\r\n", static_cast<unsigned>(history.size()));
  }
#ifdef GREENHOUSE_BLE_PROVISIONING
  // Confirm a new OTA image before allowing a manual provisioning reboot.
  gh::confirmFirmwareBoot(settingsStorage && historyReady);
  char provisionName[14];
  snprintf(provisionName, sizeof(provisionName), "PROV_%02X%02X%02X", mac[3], mac[4], mac[5]);
  gh::ProvisionedWifi provisioned{};
  if (settingsStorage && gh::runBleProvisioningIfRequested(provisionName, provisioned)) {
    if (provisioned.ssid[0]) {
      Settings updated = settings;
      strlcpy(updated.ssid, provisioned.ssid, sizeof(updated.ssid));
      strlcpy(updated.wifiPassword, provisioned.password, sizeof(updated.wifiPassword));
      const bool saved = preferences.putBytes("config", &updated, sizeof(updated)) == sizeof(updated);
      mbedtls_platform_zeroize(&updated, sizeof(updated));
      mbedtls_platform_zeroize(&provisioned, sizeof(provisioned));
      Serial.println(saved ? "Bluetooth Wi-Fi settings saved." : "Could not save Bluetooth Wi-Fi settings.");
    }
    Serial.flush();
    ESP.restart();
  }
#endif
#ifdef GREENHOUSE_LORA_GATEWAY
#ifdef GREENHOUSE_TTGO_LORA
  gh::beginTtgoLoraDisplay();
#ifdef GREENHOUSE_T190
  beginBootButtonAndLed();
  wakeBacklight(millis());
  serviceBacklight();
#endif
#endif
  loraGateway.begin(history, gatewaySession);
#elif defined(GREENHOUSE_BLE_SENSOR)
  gh::followBleThermometer(bleAddress);
  gh::startBleScan();
#elif defined(GREENHOUSE_UART_ZIGBEE)
  fireBeetleUartReady = startFireBeetleUart();
  if (fireBeetleUartReady) {
    Serial.printf("FireBeetle UART RX GPIO%d", FireBeetleRxPin);
    if (FireBeetleTxPin != UART_PIN_NO_CHANGE) {
      Serial.printf(", TX GPIO%d", FireBeetleTxPin);
    }
    Serial.printf(" at %u baud\n", gh::ZigbeeUartBaud);
  } else {
    Serial.println("Could not start FireBeetle UART");
  }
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
#if defined(GREENHOUSE_LILYGO_OTA) && !defined(GREENHOUSE_BLE_PROVISIONING)
  gh::confirmFirmwareBoot(settingsStorage && historyReady);
#endif
#ifdef GREENHOUSE_REMOTE_TUNNEL
  gh::startRemoteTunnel();
#endif
#if defined(GREENHOUSE_T190) && defined(GREENHOUSE_LORA_GATEWAY)
  // The house loop also handles HTTP requests and can serve full history.
  loopWatchdog.begin(45000);
#endif
#ifdef GREENHOUSE_ZIGBEE_SENSOR
  Serial.println("Type ZIGBEE HELP for USB commands");
#endif
}

void loop() {
#if defined(GREENHOUSE_T190) && defined(GREENHOUSE_LORA_GATEWAY)
  loopWatchdog.heartbeat();
  serviceBacklight();
#endif
#ifdef GREENHOUSE_TOUCH_PROXY
  serviceFactoryReset();
#endif
#ifdef GREENHOUSE_ZIGBEE_SENSOR
  const bool serialSettingsChanged = radioSettings.pollSerial(handleZigbeeUsbCommand, true);
#elif defined(GREENHOUSE_UART_ZIGBEE)
  const bool serialSettingsChanged = radioSettings.pollSerial(handleFireBeetleUsbCommand);
#elif defined(GREENHOUSE_LOCAL_PROBE)
  const bool serialSettingsChanged = false;
  if (gh::ttgoSetupRequested()) {
    forceSetupWifi = true;
    applyWifi = true;
  }
#elif defined(GREENHOUSE_LILYGO_OTA)
  const bool serialSettingsChanged = radioSettings.pollSerial([](const char* command) {
#ifdef GREENHOUSE_BLE_PROVISIONING
    if (settingsStorage && gh::handleBleProvisioningCommand(command)) {
      return true;
    }
#endif
    return gh::handleFirmwareUpdateCommand(command);
  });
#else
  const bool serialSettingsChanged = radioSettings.pollSerial();
#endif
  if (serialSettingsChanged) {
    Serial.flush();
    ESP.restart();
  }
#if defined(GREENHOUSE_TTGO_LORA) && defined(GREENHOUSE_LORA_GATEWAY)
  gh::serviceWifiScan();
#endif
  serviceWifi();
  if (applySetupWifi && millis() - setupWifiChangedAt >= 400) {
    applySetupWifi = false;
    if (apRunning) {
      setupDns.stop();
      WiFi.softAPdisconnect(true);
      apRunning = false;
      startAccessPoint();
    }
#if defined(GREENHOUSE_PROXY_DISPLAY)
    if (qrVisible
#ifdef GREENHOUSE_TOUCH_PROXY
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
#ifdef GREENHOUSE_LORA_GATEWAY
  serviceLora();
#ifdef GREENHOUSE_TTGO_LORA
  serviceLoraDisplay();
#endif
#elif defined(GREENHOUSE_BLE_SENSOR)
  serviceBle();
#elif defined(GREENHOUSE_ZIGBEE_SENSOR)
  serviceZigbee();
  serviceZigbeeUsbPairing();
#elif defined(GREENHOUSE_UART_ZIGBEE)
  serviceFireBeetleUart();
#elif defined(GREENHOUSE_LOCAL_PROBE)
  serviceLocalProbe();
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
#if defined(GREENHOUSE_BLE_SENSOR) || defined(GREENHOUSE_LOCAL_PROBE)
  servicePendingHistory();
#endif
  web.handleClient();
#ifdef GREENHOUSE_LILYGO_OTA
  gh::finishFirmwareUpdateRequest();
#endif
  servicePushover();
#ifdef GREENHOUSE_TOUCH_PROXY
  serviceTemperatureLed();
  serviceDisplay();
#elif defined(GREENHOUSE_LOCAL_PROBE)
  serviceLocalDisplay();
#elif defined(GREENHOUSE_PROXY_DISPLAY)
  M5.update();
  if (M5.BtnA.wasPressed() && gh::validSetupWifi(setupWifi)) {
    qrVisible = !qrVisible;
    if (qrVisible) {
#ifdef GREENHOUSE_CORE2_UART_PROXY
      qrTarget = gh::SetupTarget::Proxy;
#else
      qrTarget = wasConnected ? gh::SetupTarget::Sensor : gh::SetupTarget::Proxy;
#endif
      drawSetupQr();
    } else {
      updateDisplay(true);
    }
#ifndef GREENHOUSE_CORE2_UART_PROXY
  } else if (qrVisible && M5.BtnB.wasPressed()) {
    qrTarget = qrTarget == gh::SetupTarget::Proxy ? gh::SetupTarget::Sensor : gh::SetupTarget::Proxy;
    drawSetupQr();
#endif
  } else if (!qrVisible) {
    updateDisplay();
  }
#endif
  delay(2);
}
