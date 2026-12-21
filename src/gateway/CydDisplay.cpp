#ifdef GREENHOUSE_CYD_PROXY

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
  spi.pin_mosi = 13;
  spi.pin_miso = 12;
  spi.pin_sclk = 14;
  spi.pin_dc = 2;
  bus_.config(spi);
  panel_.setBus(&bus_);

  auto panel = panel_.config();
  panel.pin_cs = 15;
  panel.pin_rst = -1;
  panel.memory_width = panel.panel_width = 240;
  panel.memory_height = panel.panel_height = 320;
  panel.bus_shared = false;
  panel_.config(panel);

  auto light = backlight_.config();
  light.pin_bl = 27;
  backlight_.config(light);
  panel_.setLight(&backlight_);

  setPanel(&panel_);
  init();
  setRotation(3);
  setBrightness(128);
  Wire1.begin(33, 32, 100000);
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

  // Align the controller's portrait coordinates with LCD rotation 3,
  // then apply the configured X mirror with zero additional rotation.
  const int rawX = ((data[1] & 0x0F) << 8) | data[2];
  const int rawY = ((data[3] & 0x0F) << 8) | data[4];
  if (rawX >= height() || rawY >= width()) {
    return false;
  }
  x = width() - 1 - rawY;
  y = height() - 1 - rawX;
  touchDown_ = true;
  lastTap_ = now;
  return true;
}

#endif
