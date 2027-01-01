#pragma once

#include <LovyanGFX.hpp>

namespace gh {

constexpr uint8_t TftDefaultBrightness = 96;

lgfx::LGFX_Device& ttgoDisplay();
void beginTtgoDisplay();

}  // namespace gh
