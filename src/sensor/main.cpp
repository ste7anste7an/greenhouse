#include <Arduino.h>
#include <DallasTemperature.h>
#include <OneWire.h>
#include <WiFi.h>
#ifdef GREENHOUSE_CORE2_SENSOR
#include <M5Unified.h>
#elif defined(GREENHOUSE_T_DISPLAY_SENSOR)
#include <LovyanGFX.hpp>
#include <atomic>
#include <driver/gpio.h>
#include <esp_timer.h>
#endif
#include <esp_sleep.h>
#include <esp_wifi.h>
#include <mbedtls/platform_util.h>

#include "PairingSetup.h"
#include "SecureRadio.h"
#include "SetupPortal.h"

#if defined(GREENHOUSE_CORE2_SENSOR) || defined(GREENHOUSE_T_DISPLAY_SENSOR)
#define GREENHOUSE_SENSOR_DISPLAY
#endif

namespace {

#ifdef GREENHOUSE_CORE2_SENSOR
constexpr uint8_t ProbePin = 32;  // Core2 Port A, yellow wire
#elif defined(GREENHOUSE_T_DISPLAY_SENSOR)
constexpr uint8_t ProbePin = 27;
constexpr uint8_t SetupButton = RIGHT_BUTTON;  // GPIO35 has a pull-up on the T-Display.
#else
constexpr uint8_t ProbePin = 14;  // LMS-ESP32 DS18B20 data
constexpr uint8_t SetupButton = 0;  // BOOT button, sampled after reset
#endif
constexpr uint8_t BacklogSize = 24;
constexpr uint32_t ChannelSearchPeriod = 300;
constexpr uint16_t StartupRetryInterval = 20;
constexpr uint8_t StartupRetries = 2;
constexpr uint32_t SetupButtonHoldMs = 250;
#ifdef GREENHOUSE_SENSOR_DISPLAY
constexpr uint32_t ResetButtonHoldMs = 2500;
#endif
#ifdef GREENHOUSE_SIMULATED_PROBE
constexpr int16_t SimulatedTemperature = 2200;
constexpr char ProbeLabel[] = "Simulated probe";
#else
constexpr char ProbeLabel[] = "Probe";
#endif

struct BufferedReading {
  gh::Data data;
  uint32_t sampledAt;
};

struct SensorState {
  uint32_t session;
  uint32_t nextSearchAt;
  uint16_t sequence;
  uint16_t interval;
  uint8_t channel;
  uint8_t first;
  uint8_t count;
  uint8_t startupRetries;
  BufferedReading backlog[BacklogSize];
};

RTC_DATA_ATTR SensorState state{};
#ifndef GREENHOUSE_SIMULATED_PROBE
OneWire oneWire(ProbePin);
DallasTemperature probe(&oneWire);
#endif
RadioSettings radioSettings;
SecureRadio radio;

#ifdef GREENHOUSE_T_DISPLAY_SENSOR
lgfx::Bus_SPI displayBus;
lgfx::Panel_ST7789 displayPanel;
lgfx::LGFX_Device sensorDisplay;
constexpr int HeaderHeight = 28;
constexpr int StatusRows[] = {41, 61, 81, 101, 113, 125};
constexpr gpio_num_t BacklightPin = GPIO_NUM_4;
constexpr gpio_num_t ScreenButtonPin = GPIO_NUM_35;
constexpr uint8_t BatteryAdcEnable = 14;
constexpr uint8_t BatteryAdcPin = VBAT;
constexpr uint64_t ScreenDurationUs = 10000000;
uint32_t acknowledgedPolls = 0;
uint32_t missedPolls = 0;
int8_t proxySignalStrength = gh::UnknownRssi;
gh::Data latestSample{};
bool latestPaired;
bool latestDelivered;
bool displayInitialized;
bool displayAwake;
uint64_t nextSampleAt;
uint64_t displayOffAt;
esp_timer_handle_t backlightTimer;
bool backlightTimerArmed;
std::atomic<bool> backlightExpired{false};
portMUX_TYPE screenButtonMux = portMUX_INITIALIZER_UNLOCKED;
bool screenButtonPressed;
bool screenButtonWokeSensor;

void setBacklight(bool on) {
  // Set the output before releasing the held level to avoid a flash.
  gpio_set_level(BacklightPin, on);
  gpio_hold_dis(BacklightPin);
  gpio_hold_en(BacklightPin);
}

void beginTDisplay() {
  auto spi = displayBus.config();
  spi.spi_host = SPI2_HOST;
  spi.freq_write = 40000000;
  spi.pin_sclk = 18;
  spi.pin_mosi = 19;
  spi.pin_miso = -1;
  spi.pin_dc = 16;
  displayBus.config(spi);
  displayPanel.setBus(&displayBus);

  auto panel = displayPanel.config();
  panel.pin_cs = 5;
  panel.pin_rst = 23;
  panel.memory_width = 240;
  panel.memory_height = 320;
  panel.panel_width = 135;
  panel.panel_height = 240;
  panel.offset_x = 52;
  panel.offset_y = 40;
  panel.invert = true;
  panel.readable = false;
  displayPanel.config(panel);

  sensorDisplay.setPanel(&displayPanel);
  sensorDisplay.init();
  sensorDisplay.setRotation(1);
}

void prepareTDisplay() {
  if (!displayInitialized) {
    beginTDisplay();
    displayInitialized = true;
  } else if (!displayAwake) {
    sensorDisplay.wakeup();
  }
  displayAwake = true;
}

void sleepTDisplay() {
  setBacklight(false);
  if (displayAwake) {
    sensorDisplay.sleep();
    displayAwake = false;
  }
}

void expireBacklight(void*) {
  // A radio retry can still be running when the ten seconds expire.
  setBacklight(false);
  backlightExpired.store(true);
}

void IRAM_ATTR noteScreenButtonPress() {
  portENTER_CRITICAL_ISR(&screenButtonMux);
  screenButtonPressed = true;
  portEXIT_CRITICAL_ISR(&screenButtonMux);
}

uint16_t measureBatteryMillivolts() {
  constexpr unsigned Samples = 8;
  digitalWrite(BatteryAdcEnable, HIGH);
  delay(25);
  uint32_t total = 0;
  for (unsigned sample = 0; sample < Samples; ++sample) {
    total += analogReadMilliVolts(BatteryAdcPin);
  }
  digitalWrite(BatteryAdcEnable, LOW);
  // The equal resistors on the T-Display divide the battery voltage by two.
  const uint32_t millivolts = (2 * total + Samples / 2) / Samples;
  return millivolts >= 2500 && millivolts <= 4500 ? millivolts : 0;
}
#elif defined(GREENHOUSE_CORE2_SENSOR)
auto& sensorDisplay = M5.Display;
constexpr int HeaderHeight = 40;
constexpr int StatusRows[] = {67, 101, 135, 169, 215};
constexpr char SetupHint[] = "At startup: A Setup / hold C Reset";
constexpr char ResetHint[] = "A Setup / hold C for 2.5 seconds to reset";
#endif

#ifdef GREENHOUSE_SENSOR_DISPLAY
int8_t signalStrength = gh::UnknownRssi;

void startStatusScreen() {
#ifdef GREENHOUSE_T_DISPLAY_SENSOR
  prepareTDisplay();
#endif
  auto& display = sensorDisplay;
  display.fillScreen(TFT_BLACK);
  display.fillRect(0, 0, display.width(), HeaderHeight, TFT_DARKGREEN);
  display.setTextDatum(lgfx::middle_left);
  display.setTextColor(TFT_WHITE);
  display.setTextSize(2);
  display.drawString("Greenhouse sensor", 12, HeaderHeight / 2);
}

void showSetupStatus(const char* network, IPAddress address, bool defaultWifiPassword) {
  startStatusScreen();
  sensorDisplay.drawString("Setup mode", 12, StatusRows[0]);
  if (sensorDisplay.textWidth(network) > sensorDisplay.width() - 24) {
    sensorDisplay.setTextSize(1);
  }
  sensorDisplay.drawString(network, 12, StatusRows[1]);
  sensorDisplay.setTextSize(2);
  sensorDisplay.drawString("IP " + address.toString(), 12, StatusRows[2]);
  if (defaultWifiPassword) {
    sensorDisplay.drawString(String("Wi-Fi ") + gh::DefaultSetupWifiPassword, 12, StatusRows[3]);
  }
#ifdef GREENHOUSE_T_DISPLAY_SENSOR
  setBacklight(true);
#endif
}

void showStatus(bool paired, bool delivered, const gh::Data& data, uint16_t interval) {
  startStatusScreen();
  auto& display = sensorDisplay;
  display.drawString(delivered ? "Proxy connected" : paired ? "Proxy unavailable" : "Sensor unpaired",
                     12, StatusRows[0]);
  char line[48];
#ifdef GREENHOUSE_T_DISPLAY_SENSOR
  constexpr char ReceiveLabel[] = "Sensor RX";
#else
  constexpr char ReceiveLabel[] = "ESP-NOW RX";
#endif
  if (gh::validRssi(signalStrength)) {
    snprintf(line, sizeof(line), "%s %d dBm", ReceiveLabel, signalStrength);
  } else {
    snprintf(line, sizeof(line), "%s --", ReceiveLabel);
  }
#ifdef GREENHOUSE_T_DISPLAY_SENSOR
  display.setTextSize(1);
  display.drawString(line, 12, StatusRows[1]);
  if (gh::validRssi(proxySignalStrength)) {
    snprintf(line, sizeof(line), "Proxy RX %d dBm", proxySignalStrength);
  } else {
    strlcpy(line, "Proxy RX --", sizeof(line));
  }
  display.setTextDatum(lgfx::middle_right);
  display.drawString(line, display.width() - 12, StatusRows[1]);
  display.setTextDatum(lgfx::middle_left);
  display.setTextSize(2);
  if (data.batteryMv) {
    snprintf(line, sizeof(line), "Battery %.2f V", data.batteryMv / 1000.0);
  } else {
    strlcpy(line, "Battery -- V", sizeof(line));
  }
#else
  display.drawString(line, 12, StatusRows[1]);
  snprintf(line, sizeof(line), "Poll interval %u s", interval);
#endif
  display.drawString(line, 12, StatusRows[2]);
#ifdef GREENHOUSE_SIMULATED_PROBE
  snprintf(line, sizeof(line), "Simulated %.2f C", data.probe / 100.0);
#elif defined(GREENHOUSE_T_DISPLAY_SENSOR)
  if (gh::validTemperature(data.probe)) {
    snprintf(line, sizeof(line), "Local %.2f C", data.probe / 100.0);
  } else {
    strlcpy(line, "Probe unavailable", sizeof(line));
  }
#else
  strlcpy(line, gh::validTemperature(data.probe) ? "Probe ready" : "Probe unavailable", sizeof(line));
#endif
  display.drawString(line, 12, StatusRows[3]);
  display.setTextSize(1);
#ifdef GREENHOUSE_T_DISPLAY_SENSOR
  snprintf(line, sizeof(line), "Poll interval %u s", interval);
  display.drawString(line, 12, StatusRows[4]);
  if (radioSettings.setupPassword() == gh::DefaultSetupWifiPassword) {
    display.setTextDatum(lgfx::middle_right);
    display.drawString(String("Wi-Fi ") + gh::DefaultSetupWifiPassword, display.width() - 12, StatusRows[4]);
    display.setTextDatum(lgfx::middle_left);
  }
  snprintf(line, sizeof(line), "Sent %lu  Missed %lu  Q %u",
           static_cast<unsigned long>(acknowledgedPolls), static_cast<unsigned long>(missedPolls), state.count);
  display.drawString(line, 12, StatusRows[5]);
#else
  display.drawString(SetupHint, 12, StatusRows[4]);
#endif
}
#endif

bool setupButtonPressed() {
#ifdef GREENHOUSE_CORE2_SENSOR
  M5.update();
  return M5.BtnA.isPressed();
#else
  return digitalRead(SetupButton) == LOW;
#endif
}

bool connectOnChannel(uint8_t channel) {
  if (esp_wifi_set_channel(channel, WIFI_SECOND_CHAN_NONE) != ESP_OK ||
      !radio.probe() || !radio.reset()) {
    return false;
  }
  const uint32_t started = millis();
  while (millis() - started < 2700) {
    const int result = radio.handshake();
    if (result == 0) {
      return true;
    }
    if (!SecureRadio::waiting(result)) {
      Serial.printf("DTLS handshake failed: -0x%x\n", -result);
      return false;
    }
    delay(2);
  }
  return false;
}

uint8_t findGateway(uint32_t now) {
  if (connectOnChannel(state.channel)) {
    return state.channel;
  }
  if (state.nextSearchAt != 0 && now < state.nextSearchAt) {
    return 0;
  }
  state.nextSearchAt = now + ChannelSearchPeriod;
  for (uint8_t channel = 1; channel <= gh::LastChannel; ++channel) {
    if (channel != state.channel && connectOnChannel(channel)) {
      return channel;
    }
  }
  return 0;
}

bool sendReading(const gh::Data& data) {
  for (unsigned attempt = 0; attempt < 3; ++attempt) {
    const int written = radio.write(&data, sizeof(data));
    if (written != sizeof(data) && !SecureRadio::waiting(written)) {
      return false;
    }
    const uint32_t started = millis();
    while (millis() - started < 420) {
      constexpr int AckSize = sizeof(gh::Ack);
      constexpr int SetupAckSize = sizeof(gh::AckWithSetupWifi);
      uint8_t bytes[SetupAckSize + 2];
      const int length = radio.read(bytes, sizeof(bytes));
      const bool hasProxyRssi = data.ageSeconds == 0 && (data.flags & gh::RequestProxyRssi) &&
                                (length == AckSize + 1 || length == SetupAckSize + 1);
      const int payloadSize = length - hasProxyRssi;
      if (payloadSize == AckSize || payloadSize == SetupAckSize) {
        gh::Ack reply;
        memcpy(&reply, bytes, sizeof(reply));
        if (gh::validHeader(reply.header, gh::AckType) &&
            reply.header.sequence == data.header.sequence &&
            reply.header.session == data.header.session &&
            reply.channel >= 1 && reply.channel <= gh::LastChannel) {
          // A nearby gateway can be heard one channel away. Trust the channel
          // reported in its authenticated ACK and use it on the next wake.
          state.channel = reply.channel;
          if (data.ageSeconds == 0) {
            radioSettings.rememberChannel(state.channel);
          }
          state.nextSearchAt = 0;
          if (gh::validInterval(reply.intervalSeconds)) {
            state.interval = reply.intervalSeconds;
          }
#ifdef GREENHOUSE_T_DISPLAY_SENSOR
          if (hasProxyRssi) {
            memcpy(&proxySignalStrength, bytes + payloadSize, sizeof(proxySignalStrength));
          }
#endif
          if (payloadSize == SetupAckSize && (data.flags & gh::RequestSetupWifi)) {
            gh::SetupWifi setup;
            memcpy(&setup, bytes + sizeof(reply), sizeof(setup));
            radioSettings.setSetupWifi(setup);
            mbedtls_platform_zeroize(&setup, sizeof(setup));
            mbedtls_platform_zeroize(bytes, sizeof(bytes));
          }
          const int8_t sensorRssi = radio.rssi();
#ifdef GREENHOUSE_SENSOR_DISPLAY
          if (data.ageSeconds == 0) {
            signalStrength = sensorRssi;
          }
#endif
          if (data.ageSeconds == 0 && gh::validRssi(sensorRssi)) {
            gh::LinkSignal signal{data.header, sensorRssi};
            signal.header.type = gh::SignalType;
            radio.write(&signal, sizeof(signal));
          }
          return true;
        }
      } else if (length <= 0 && !SecureRadio::waiting(length)) {
        return false;
      }
      delay(2);
    }
  }
  return false;
}

void storeReading(const gh::Data& data, uint32_t now) {
  if (state.count == BacklogSize) {
    state.first = (state.first + 1) % BacklogSize;
    --state.count;
  }
  state.backlog[(state.first + state.count) % BacklogSize] = {data, now};
  ++state.count;
}

void sendBacklog(uint32_t now) {
  while (state.count != 0) {
    const BufferedReading& entry = state.backlog[state.first];
    gh::Data data = entry.data;
    data.ageSeconds = now > entry.sampledAt ? now - entry.sampledAt : 1;
    if (state.count > 1) {
      data.flags |= gh::MoreBacklog;
    } else {
      data.flags &= ~gh::MoreBacklog;
    }
    if (!sendReading(data)) {
      return;
    }
    state.first = (state.first + 1) % BacklogSize;
    --state.count;
  }
}

bool deliverTo(const Pairing& pairing, const gh::Data& data, uint32_t now) {
  if (!radio.begin(pairing, false)) {
    return false;
  }
  const uint8_t channel = findGateway(now);
  const bool delivered = channel && sendReading(data);
  if (delivered) {
    sendBacklog(now);
  }
  if (channel) {
    radio.close();
  }
  radio.end();
  return delivered;
}

int16_t readProbe() {
#ifdef GREENHOUSE_SIMULATED_PROBE
  return SimulatedTemperature;
#else
  probe.begin();
  DeviceAddress address;
  if (!probe.getAddress(address, 0)) {
    const bool idleHigh = digitalRead(ProbePin) == HIGH;
    const bool present = oneWire.reset();
    Serial.printf("1-Wire GPIO%u: idle %s, presence %s, no valid address\n",
                  ProbePin, idleHigh ? "high" : "low", present ? "detected" : "missing");
    return gh::InvalidTemperature;
  }
  if (address[0] != 0x28) {
    Serial.printf("1-Wire GPIO%u: expected DS18B20, found family 0x%02X\n", ProbePin, address[0]);
    return gh::InvalidTemperature;
  }
  probe.setResolution(address, 11);
  probe.setWaitForConversion(true);
  // Wait the full conversion time for the temperature register to update.
  probe.setCheckForConversion(false);
  if (!probe.requestTemperaturesByAddress(address)) {
    Serial.println("DS18B20 conversion could not start");
    return gh::InvalidTemperature;
  }
  const float temperature = probe.getTempC(address, 2);
  if (!(temperature >= -55.0f && temperature <= 125.0f)) {
    Serial.println("DS18B20 returned no valid temperature");
    return gh::InvalidTemperature;
  }
  return static_cast<int16_t>(lroundf(temperature * 100));
#endif
}

bool startSensor() {
  const auto wakeCause = esp_sleep_get_wakeup_cause();
  const bool cold = wakeCause == ESP_SLEEP_WAKEUP_UNDEFINED || state.channel == 0;
  if (cold) {
    state = {};
    state.session = esp_random();
    state.startupRetries = StartupRetries;
  }

  Serial.begin(115200);
#ifdef GREENHOUSE_CORE2_SENSOR
  auto config = M5.config();
  config.internal_imu = false;
  config.internal_rtc = false;
  config.internal_mic = false;
  config.internal_spk = false;
  config.external_display_value = 0;
  config.output_power = true;
  M5.begin(config);
#elif defined(GREENHOUSE_T_DISPLAY_SENSOR)
  gpio_set_direction(BacklightPin, GPIO_MODE_OUTPUT);
  setBacklight(false);
  pinMode(SetupButton, INPUT);
  pinMode(BatteryAdcEnable, OUTPUT);
  digitalWrite(BatteryAdcEnable, LOW);
  analogSetPinAttenuation(BatteryAdcPin, ADC_11db);
#endif
#ifdef GREENHOUSE_SENSOR_DISPLAY
#ifndef GREENHOUSE_SIMULATED_PROBE
  oneWire.begin(ProbePin);
#endif
#ifdef GREENHOUSE_CORE2_SENSOR
  sensorDisplay.setRotation(1);
  sensorDisplay.setBrightness(48);
  startStatusScreen();
  sensorDisplay.drawString("Starting sensor", 12, StatusRows[0]);
  sensorDisplay.setTextSize(1);
  sensorDisplay.drawString(ResetHint, 12, StatusRows[1]);
#endif
#endif
  radioSettings.begin("Sensor");
  if (cold) {
    state.channel = radioSettings.lastChannel();
#ifdef GREENHOUSE_SENSOR_DISPLAY
    bool released = true;
#else
    pinMode(SetupButton, INPUT_PULLUP);
    bool released = false;
#endif
    bool setup = false;
    uint32_t pressedAt = 0;
    const uint32_t started = millis();
    while (millis() - started < 3500 && !radioSettings.pollSerial()) {
      if (!setupButtonPressed()) {
        released = true;
        pressedAt = 0;
      } else if (released && !setup) {
        const uint32_t now = millis();
        if (pressedAt == 0) {
          pressedAt = now;
        }
        setup = now - pressedAt >= SetupButtonHoldMs;
      }
#ifdef GREENHOUSE_CORE2_SENSOR
      const bool restoreDefaults = M5.BtnC.pressedFor(ResetButtonHoldMs);
#elif defined(GREENHOUSE_T_DISPLAY_SENSOR)
      const bool restoreDefaults = pressedAt && millis() - pressedAt >= ResetButtonHoldMs;
#endif
#ifdef GREENHOUSE_SENSOR_DISPLAY
      if (restoreDefaults) {
        if (radioSettings.resetToDefaults()) {
          state.channel = radioSettings.lastChannel();
          Serial.println("Sensor settings restored to defaults");
        } else {
          Serial.println("Could not restore the sensor settings");
        }
        break;
      }
#endif
      delay(5);
    }
    char code[MaxPairingCodeLength + 1]{};
    if (radioSettings.takePairingCode(code)) {
      const uint8_t channel = pairSensor(radio, radioSettings, code, state.channel);
      mbedtls_platform_zeroize(code, sizeof(code));
      Serial.println(channel ? "Sensor pairing confirmed" : "Sensor pairing failed");
      if (channel) {
        state.channel = channel;
      }
    } else if (setup || radioSettings.setupRequested() || (!radioSettings.paired() && !radioSettings.stagedPairing())) {
#ifdef GREENHOUSE_SENSOR_DISPLAY
      runSensorSetup(radioSettings, radio, state.channel, showSetupStatus);
#else
      runSensorSetup(radioSettings, radio, state.channel);
#endif
    }
    state.interval = radioSettings.interval();
  }
  if (!gh::validInterval(state.interval)) {
    state.interval = radioSettings.interval();
  }
  return cold;
}

uint64_t sample(bool cold) {
  const uint64_t wakeStarted = esp_timer_get_time();
#ifdef GREENHOUSE_SENSOR_DISPLAY
  signalStrength = gh::UnknownRssi;
#endif
#ifdef GREENHOUSE_T_DISPLAY_SENSOR
  proxySignalStrength = gh::UnknownRssi;
#endif

  // The ESP32's system clock advances using its RTC during deep sleep.
  const uint32_t now = static_cast<uint32_t>(time(nullptr));
  gh::Data data{};
  data.header = {gh::Magic, gh::Version, gh::DataType, gh::Node, state.sequence++, state.session};
  data.probe = readProbe();
#ifdef GREENHOUSE_T_DISPLAY_SENSOR
  data.batteryMv = measureBatteryMillivolts();
#endif
  data.flags = (gh::validTemperature(data.probe) ? gh::ProbeOk : 0) |
               (cold ? gh::ColdBoot : 0) | (state.count ? gh::MoreBacklog : 0);
#ifdef GREENHOUSE_T_DISPLAY_SENSOR
  data.flags |= gh::RequestProxyRssi;
#endif
  data.flags |= gh::RequestSetupWifi;

  const bool pairedHere = radioSettings.paired() || radioSettings.stagedPairing();
  bool delivered = false;
  if (pairedHere) {
    WiFi.persistent(false);
    if (WiFi.mode(WIFI_STA)) {
      esp_wifi_set_country_code("NL", false);
      esp_wifi_set_ps(WIFI_PS_NONE);
      if (const Pairing* pending = radioSettings.stagedPairing()) {
        const uint32_t searchTime = state.nextSearchAt;
        state.nextSearchAt = 0;
        delivered = deliverTo(*pending, data, now);
        if (delivered) {
          radioSettings.setPairing(*pending);
        } else {
          state.nextSearchAt = searchTime;
        }
      }
      if (!delivered && radioSettings.paired()) {
        delivered = deliverTo(radioSettings.pairing(), data, now);
        if (delivered) {
          radioSettings.clearStagedPairing();
        }
      }
      WiFi.mode(WIFI_OFF);
    }
    if (!delivered) {
      storeReading(data, now);
    }
  }

  const char* status = delivered ? "Sent" : (pairedHere ? "Offline" : "Unpaired");
  Serial.printf("%s %.2f C, %s, channel %u, %u queued\n",
                ProbeLabel, data.probe / 100.0, status, state.channel, state.count);
  Serial.printf("Sample interval: %u s\n", state.interval);
#ifdef GREENHOUSE_T_DISPLAY_SENSOR
  if (pairedHere) {
    if (delivered) {
      ++acknowledgedPolls;
    } else {
      ++missedPolls;
    }
  }
  Serial.printf("Battery %u mV, sent %lu, missed %lu\n", data.batteryMv,
                static_cast<unsigned long>(acknowledgedPolls), static_cast<unsigned long>(missedPolls));
  if (delivered && gh::validRssi(proxySignalStrength) && gh::validRssi(signalStrength)) {
    Serial.printf("ESP-NOW RX proxy %d dBm, sensor %d dBm\n", proxySignalStrength, signalStrength);
  }
  latestSample = data;
  latestPaired = pairedHere;
  latestDelivered = delivered;
#elif defined(GREENHOUSE_CORE2_SENSOR)
  showStatus(pairedHere, delivered, data, state.interval);
#endif
  uint16_t sleepInterval = state.interval;
  if (delivered) {
    state.startupRetries = 0;
  } else if (pairedHere && state.startupRetries > 0) {
    --state.startupRetries;
    state.nextSearchAt = 0;
    sleepInterval = min(state.interval, StartupRetryInterval);
  }
  const uint64_t intervalUs = static_cast<uint64_t>(sleepInterval) * 1000000;
  const uint64_t finished = esp_timer_get_time();
  const uint64_t next = wakeStarted + intervalUs;
  return next > finished ? next : finished + 1000000;
}

#ifdef GREENHOUSE_T_DISPLAY_SENSOR
void sampleTDisplay(bool cold) {
  // Use an edge interrupt while awake and a GPIO level trigger during sleep.
  gpio_wakeup_disable(ScreenButtonPin);
  gpio_set_intr_type(ScreenButtonPin, GPIO_INTR_NEGEDGE);
  gpio_intr_enable(ScreenButtonPin);
  nextSampleAt = sample(cold);
  gpio_intr_disable(ScreenButtonPin);
}

void runTDisplay() {
  const uint64_t now = esp_timer_get_time();
  if (displayOffAt && (backlightExpired.load() || (!backlightTimerArmed && now >= displayOffAt))) {
    sleepTDisplay();
    displayOffAt = 0;
    Serial.println("Display off");
  }

  portENTER_CRITICAL(&screenButtonMux);
  const bool pressed = screenButtonPressed || screenButtonWokeSensor;
  screenButtonPressed = false;
  portEXIT_CRITICAL(&screenButtonMux);
  screenButtonWokeSensor = false;
  if (pressed && !displayOffAt) {
    showStatus(latestPaired, latestDelivered, latestSample, state.interval);
    backlightExpired.store(false);
    setBacklight(true);
    displayOffAt = esp_timer_get_time() + ScreenDurationUs;
    backlightTimerArmed = backlightTimer && esp_timer_start_once(backlightTimer, ScreenDurationUs) == ESP_OK;
    Serial.println("Display on for 10 s");
  }

  const uint64_t current = esp_timer_get_time();
  if (current >= nextSampleAt) {
    sampleTDisplay(false);
    if (displayOffAt && esp_timer_get_time() < displayOffAt) {
      showStatus(latestPaired, latestDelivered, latestSample, state.interval);
    }
    return;
  }

  const uint64_t wakeAt = displayOffAt ? min(nextSampleAt, displayOffAt) : nextSampleAt;
  if (wakeAt <= current) {
    delay(1);
    return;
  }
  const bool waitForPress = !setupButtonPressed();
  // A held button wakes on release next, so it cannot keep the sensor awake.
  gpio_wakeup_enable(ScreenButtonPin, waitForPress ? GPIO_INTR_LOW_LEVEL : GPIO_INTR_HIGH_LEVEL);
  esp_sleep_enable_timer_wakeup(wakeAt - current);
  if (esp_light_sleep_start() == ESP_OK) {
    screenButtonWokeSensor =
        waitForPress && (esp_sleep_get_wakeup_cause() == ESP_SLEEP_WAKEUP_GPIO || setupButtonPressed());
  } else {
    screenButtonWokeSensor = waitForPress && setupButtonPressed();
    delay(1);
  }
}
#else
void sampleAndSleep(bool cold) {
  const uint64_t next = sample(cold);
  const uint64_t now = esp_timer_get_time();
  const uint64_t sleepUs = next > now ? next - now : 1000000;
  esp_sleep_enable_timer_wakeup(sleepUs);
#ifdef GREENHOUSE_SENSOR_DISPLAY
  if (esp_light_sleep_start() != ESP_OK) {
    delay(sleepUs / 1000);
  }
#else
  esp_deep_sleep_start();
#endif
}
#endif

}  // namespace

void setup() {
#ifdef GREENHOUSE_T_DISPLAY_SENSOR
  const bool cold = startSensor();
  sleepTDisplay();
  esp_timer_create_args_t timerArgs{};
  timerArgs.callback = expireBacklight;
  timerArgs.name = "backlight";
  esp_timer_create(&timerArgs, &backlightTimer);
  attachInterrupt(SetupButton, noteScreenButtonPress, FALLING);
  esp_sleep_enable_gpio_wakeup();
  sampleTDisplay(cold);
#else
  sampleAndSleep(startSensor());
#endif
}

void loop() {
#ifdef GREENHOUSE_T_DISPLAY_SENSOR
  runTDisplay();
#elif defined(GREENHOUSE_CORE2_SENSOR)
  sampleAndSleep(false);
#endif
}
