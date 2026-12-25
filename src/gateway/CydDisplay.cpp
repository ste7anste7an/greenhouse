#if defined(GREENHOUSE_CYD_PROXY) || defined(GREENHOUSE_WROVER_PROXY)

#include "CydDisplay.h"

#include <Wire.h>

namespace {

constexpr uint8_t TouchAddress = 0x15;
constexpr uint8_t TouchDataRegister = 0x02;

}  // namespace

void CydDisplay::beginDisplay() {
  auto spi = bus_.config();
  spi.spi_host = SPI3_HOST;
  spi.freq_write = 40000000;
  spi.freq_read = 16000000;
#ifdef GREENHOUSE_WROVER_PROXY
  spi.pin_mosi = 26;
  spi.pin_miso = -1;
  spi.pin_sclk = 15;
  spi.pin_dc = 27;
#else
  spi.pin_mosi = 13;
  spi.pin_miso = 12;
  spi.pin_sclk = 14;
  spi.pin_dc = 2;
#endif
  bus_.config(spi);
  panel_.setBus(&bus_);

  auto panel = panel_.config();
#ifdef GREENHOUSE_WROVER_PROXY
  panel.pin_cs = 14;
  panel.pin_rst = 13;
  panel.memory_width = panel.panel_width = 240;
  panel.memory_height = 320;
  panel.panel_height = 280;
  panel.offset_y = 20;
  panel.invert = true;
  panel.readable = false;
#else
  panel.pin_cs = 15;
  panel.pin_rst = -1;
  panel.memory_width = panel.panel_width = 240;
  panel.memory_height = panel.panel_height = 320;
#endif
  panel.bus_shared = false;
  panel_.config(panel);

  auto light = backlight_.config();
#ifdef GREENHOUSE_WROVER_PROXY
  light.pin_bl = 12;
#else
  light.pin_bl = 27;
#endif
  backlight_.config(light);
  panel_.setLight(&backlight_);

  setPanel(&panel_);
  init();
#ifdef GREENHOUSE_WROVER_PROXY
  setRotation(1);
  Wire1.begin(32, 33, 100000);
  Wire1.beginTransmission(TouchAddress);
  Wire1.write(0xFE);  // Keep the CST820 awake for touch-to-wake.
  Wire1.write(0xFF);
  Wire1.endTransmission();
#else
  setRotation(3);
  Wire1.begin(33, 32, 100000);
#endif
  setBrightness(128);
}

bool CydDisplay::readTap(int& x, int& y) {
  const uint32_t now = millis();
  if (now - lastPoll_ < 18) {
    return false;
  }
  lastPoll_ = now;
  Wire1.beginTransmission(TouchAddress);
  Wire1.write(TouchDataRegister);
  uint8_t data[5]{};
  if (Wire1.endTransmission() != 0 ||
      Wire1.requestFrom(TouchAddress, sizeof(data)) != sizeof(data) ||
      Wire1.readBytes(data, sizeof(data)) != sizeof(data) || (data[0] & 0x0F) == 0) {
    touchDown_ = false;
    return false;
  }
  if (touchDown_ || now - lastTap_ < 80) {
    return false;
  }

  const int rawX = ((data[1] & 0x0F) << 8) | data[2];
  const int rawY = ((data[3] & 0x0F) << 8) | data[4];
  if (rawX >= height() || rawY >= width()) {
    return false;
  }
#ifdef GREENHOUSE_WROVER_PROXY
  x = rawY;
#else
  x = width() - 1 - rawY;
#endif
  y = height() - 1 - rawX;
  touchDown_ = true;
  lastTap_ = now;
  return true;
}

#endif
