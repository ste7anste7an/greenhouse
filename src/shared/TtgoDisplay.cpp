#if defined(GREENHOUSE_LOCAL_PROBE) || defined(GREENHOUSE_TTGO_LORA)

#include "TtgoDisplay.h"
#ifdef GREENHOUSE_T190
#include "T190Board.h"
#endif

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
#ifdef GREENHOUSE_T190
  pinMode(t190::LcdPower, OUTPUT);
  digitalWrite(t190::LcdPower, LOW);
  delay(10);
  spi.freq_write = 10000000;
  spi.pin_sclk = t190::LcdClock;
  spi.pin_mosi = t190::LcdMosi;
  spi.pin_dc = t190::LcdCommand;
#else
  spi.freq_write = 40000000;
  spi.pin_sclk = 18;
  spi.pin_mosi = 19;
  spi.pin_dc = 16;
#endif
  spi.pin_miso = -1;
  spiBus.config(spi);
  panel.setBus(&spiBus);
  auto lcd = panel.config();
  lcd.memory_width = 240;
  lcd.memory_height = 320;
#ifdef GREENHOUSE_T190
  lcd.pin_cs = t190::LcdSelect;
  lcd.pin_rst = t190::LcdReset;
  lcd.panel_width = 170;
  lcd.panel_height = 320;
  lcd.offset_x = 35;
  lcd.offset_y = 0;
#else
  lcd.pin_cs = 5;
  lcd.pin_rst = 23;
  lcd.panel_width = 135;
  lcd.panel_height = 240;
  lcd.offset_x = 52;
  lcd.offset_y = 40;
#endif
  lcd.invert = true;
  lcd.readable = false;
  lcd.bus_shared = false;
  panel.config(lcd);
  auto light = backlight.config();
#ifdef GREENHOUSE_T190
  light.pin_bl = t190::LcdBacklight;
#else
  light.pin_bl = 4;
#endif
  backlight.config(light);
  panel.setLight(&backlight);
  display.setPanel(&panel);
  display.init();
  display.setRotation(1);
  display.setBrightness(TftDefaultBrightness);
  display.fillScreen(TFT_BLACK);
}

#endif
