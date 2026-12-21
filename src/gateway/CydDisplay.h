#pragma once

#define LGFX_USE_V1
#include <LovyanGFX.hpp>

class CydDisplay : public lgfx::LGFX_Device {
 public:
  void beginDisplay();
  bool readTap(int& x, int& y);

 private:
  lgfx::Bus_SPI bus_;
  lgfx::Panel_ILI9341 panel_;
  lgfx::Light_PWM backlight_;
  bool touchDown_ = false;
  uint32_t lastPoll_ = 0;
  uint32_t lastTap_ = 0;
};
