#pragma once

#include <Arduino.h>
#include <driver/gpio.h>

namespace gh {
namespace t190 {

constexpr uint8_t WifiButton = 21;
constexpr gpio_num_t HeaterTx = GPIO_NUM_2;
constexpr gpio_num_t StatusLed = GPIO_NUM_0;  // Active low. Shares the BOOT strap.

constexpr int LcdPower = 7;
constexpr int LcdBacklight = 17;
constexpr int LcdClock = 38;
constexpr int LcdMosi = 48;
constexpr int LcdSelect = 39;
constexpr int LcdCommand = 47;
constexpr int LcdReset = 40;

constexpr int LoraClock = 9;
constexpr int LoraMosi = 10;
constexpr int LoraMiso = 11;
constexpr int LoraSelect = 8;
constexpr int LoraReset = 12;
constexpr int LoraInterrupt = 14;
constexpr int LoraBusy = 13;

}  // namespace t190
}  // namespace gh
