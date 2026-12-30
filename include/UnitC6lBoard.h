#pragma once

#include <Arduino.h>
#include <driver/gpio.h>

namespace gh {
namespace unitC6l {

constexpr gpio_num_t HeaterTx = GPIO_NUM_5;
constexpr int LoraClock = 20;
constexpr int LoraMosi = 21;
constexpr int LoraMiso = 22;
constexpr int LoraSelect = 23;
constexpr int LoraInterrupt = 7;
constexpr int LoraBusy = 19;
constexpr uint8_t ExpanderLna = 5;
constexpr uint8_t ExpanderAntenna = 6;
constexpr uint8_t ExpanderReset = 7;

}  // namespace unitC6l
}  // namespace gh
