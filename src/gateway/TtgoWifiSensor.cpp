#ifdef GREENHOUSE_LOCAL_PROBE

#include "TtgoWifiSensor.h"

#include <DallasTemperature.h>
#include <LovyanGFX.hpp>
#include <OneWire.h>

#include "Greenhouse.h"

namespace {

constexpr uint8_t ProbePin = 27;
constexpr uint8_t SetupButton = RIGHT_BUTTON;
constexpr uint8_t BatteryEnablePin = 14;
constexpr uint32_t SetupHoldMs = 2000;
constexpr uint32_t SampleWaitMs = 400;  // 11-bit DS18B20 conversion and battery ADC settling.
constexpr uint8_t ProbeRetries = 2;
OneWire oneWire(ProbePin);
DallasTemperature probe(&oneWire);
DeviceAddress address;
lgfx::Bus_SPI spiBus;
lgfx::Panel_ST7789 panel;
lgfx::Light_PWM backlight;
lgfx::LGFX_Device display;

bool startProbeConversion() {
  probe.begin();
  return probe.getAddress(address, 0) && address[0] == 0x28 &&
         probe.setResolution(address, 11) && probe.requestTemperaturesByAddress(address);
}

uint16_t batteryMillivolts() {
  constexpr unsigned Samples = 8;
  unsigned total = 0;
  for (unsigned sample = 0; sample < Samples; ++sample) {
    total += analogReadMilliVolts(VBAT);
  }
  digitalWrite(BatteryEnablePin, LOW);
  const unsigned millivolts = (2 * total + Samples / 2) / Samples;
  return millivolts >= 2500 && millivolts <= 4500 ? millivolts : 0;
}

}  // namespace

void gh::beginTtgoWifiSensor() {
  pinMode(SetupButton, INPUT);  // The T-Display pulls GPIO35 high externally.
  pinMode(BatteryEnablePin, OUTPUT);
  digitalWrite(BatteryEnablePin, LOW);
  analogSetPinAttenuation(VBAT, ADC_11db);
  probe.setWaitForConversion(false);

  auto spi = spiBus.config();
  spi.spi_host = SPI2_HOST;
  spi.freq_write = 40000000;
  spi.pin_sclk = 18;
  spi.pin_mosi = 19;
  spi.pin_miso = -1;
  spi.pin_dc = 16;
  spiBus.config(spi);
  panel.setBus(&spiBus);
  auto lcd = panel.config();
  lcd.pin_cs = 5;
  lcd.pin_rst = 23;
  lcd.memory_width = 240;
  lcd.memory_height = 320;
  lcd.panel_width = 135;
  lcd.panel_height = 240;
  lcd.offset_x = 52;
  lcd.offset_y = 40;
  lcd.invert = true;
  lcd.readable = false;
  lcd.bus_shared = false;
  panel.config(lcd);
  auto light = backlight.config();
  light.pin_bl = 4;
  backlight.config(light);
  panel.setLight(&backlight);
  display.setPanel(&panel);
  display.init();
  display.setRotation(1);
  display.setBrightness(96);
  display.fillScreen(TFT_BLACK);
  display.fillRect(0, 0, display.width(), 26, TFT_DARKGREEN);
  display.setTextDatum(lgfx::middle_left);
  display.setTextSize(2);
  display.setTextColor(TFT_WHITE);
  display.drawString("Greenhouse", 8, 13);
}

bool gh::ttgoSetupRequested() {
  static uint32_t pressedAt;
  static bool pressed;
  static bool handled;
  if (digitalRead(SetupButton) == HIGH) {
    pressed = false;
    handled = false;
    return false;
  }
  const uint32_t now = millis();
  if (!pressed) {
    pressed = true;
    pressedAt = now;
  }
  if (handled || now - pressedAt < SetupHoldMs) {
    return false;
  }
  handled = true;
  return true;
}

bool gh::sampleTtgoProbe(uint16_t interval, int16_t& temperature, uint16_t& batteryMv) {
  static uint32_t sampleStartedAt;
  static uint32_t conversionStartedAt;
  static uint8_t retriesLeft;
  static bool sampled;
  static bool pending;
  static bool converting;
  const uint32_t now = millis();
  if (!pending) {
    if (sampled && now - sampleStartedAt < interval * 1000UL) {
      return false;
    }
    sampleStartedAt = now;
    retriesLeft = ProbeRetries;
    pending = true;
    digitalWrite(BatteryEnablePin, HIGH);
    converting = startProbeConversion();
    conversionStartedAt = millis();
    return false;
  }
  if (now - conversionStartedAt < SampleWaitMs) {
    return false;
  }
  const float value = converting ? probe.getTempC(address, 2) : DEVICE_DISCONNECTED_C;
  const bool valid = value >= -55.0f && value <= 125.0f;
  if (!valid && retriesLeft) {
    --retriesLeft;
    converting = startProbeConversion();
    conversionStartedAt = millis();
    return false;
  }
  pending = false;
  sampled = true;
  temperature = valid ? static_cast<int16_t>(lroundf(value * 100)) : InvalidTemperature;
  batteryMv = batteryMillivolts();
  return true;
}

void gh::showTtgoStatus(const char* clock, const char* ip, const char* network, bool setup,
                       int16_t temperature, uint16_t batteryMv, int32_t wifiRssi) {
  static char previousClock[16]{};
  if (strcmp(clock, previousClock) != 0) {
    constexpr int ClockLeft = 132;
    display.fillRect(ClockLeft, 0, display.width() - ClockLeft, 26, TFT_DARKGREEN);
    display.setTextDatum(lgfx::middle_right);
    display.setTextSize(strlen(clock) == 8 ? 2 : 1);
    display.drawString(clock, display.width() - 8, 13);
    display.setTextDatum(lgfx::middle_left);
    strlcpy(previousClock, clock, sizeof(previousClock));
  }

  constexpr int RowY[] = {39, 57, 78, 101, 121};
  constexpr int BatteryRow = 3;
  constexpr int SignalLeft = 100;
  static char previous[5][40]{};
  static char previousSignal[12]{};
  char lines[5][40]{};
  strlcpy(lines[0], *ip ? ip : "Connecting to Wi-Fi", sizeof(lines[0]));
  strlcpy(lines[1], network, sizeof(lines[1]));
  if (validTemperature(temperature)) {
    snprintf(lines[2], sizeof(lines[2]), "%.2f C", temperature / 100.0);
  } else {
    strlcpy(lines[2], "Probe unavailable", sizeof(lines[2]));
  }
  if (batteryMv) {
    snprintf(lines[BatteryRow], sizeof(lines[BatteryRow]), "Battery %.2f V", batteryMv / 1000.0);
  }
  char signal[12]{};
  if (validRssi(wifiRssi)) {
    snprintf(signal, sizeof(signal), "%ld dBm", static_cast<long>(wifiRssi));
  }
  if (strcmp(signal, previousSignal) != 0) {
    const int y = RowY[BatteryRow];
    display.fillRect(SignalLeft, y - 9, display.width() - SignalLeft, 18, TFT_BLACK);
    if (*signal) {
      display.setTextSize(1);
      display.drawString("Wi-Fi", SignalLeft, y);
      display.setTextSize(2);
      display.setTextDatum(lgfx::middle_right);
      display.drawString(signal, display.width() - 8, y);
      display.setTextDatum(lgfx::middle_left);
    }
    strlcpy(previousSignal, signal, sizeof(previousSignal));
  }
  strlcpy(lines[4], setup ? "Join setup Wi-Fi, then open the IP" : "Hold right button for Wi-Fi setup",
          sizeof(lines[4]));
  for (size_t row = 0; row < 5; ++row) {
    if (strcmp(lines[row], previous[row]) == 0) {
      continue;
    }
    display.setTextSize(row == 2 ? 2 : 1);
    const int rowWidth = row == BatteryRow ? SignalLeft : display.width();
    display.fillRect(0, RowY[row] - 9, rowWidth, 18, TFT_BLACK);
    display.drawString(lines[row], 8, RowY[row]);
    strlcpy(previous[row], lines[row], sizeof(previous[row]));
  }
}

#endif
