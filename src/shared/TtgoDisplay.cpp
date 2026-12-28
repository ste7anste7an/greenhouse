#if defined(GREENHOUSE_LOCAL_PROBE) || defined(GREENHOUSE_TTGO_LORA)

#include "TtgoDisplay.h"

namespace {

lgfx::Bus_SPI spiBus;
lgfx::Panel_ST7789 panel;
lgfx::Light_PWM backlight;
lgfx::LGFX_Device display;

}  // namespace

lgfx::LGFX_Device& gh::ttgoDisplay() {
  return display;
}

void gh::beginTtgoDisplay() {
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
}

#endif
