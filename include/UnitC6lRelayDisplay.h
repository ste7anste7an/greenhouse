#pragma once

#include "GreenhouseLora.h"

namespace gh {

void beginUnitC6lRelayDisplay();
bool unitC6lButtonPressed();
void cycleUnitC6lScreen();
void showUnitC6lMain();
void showUnitC6lRelay(const LoraReport& sample, LoraDisplayLink link, uint8_t heaterOnMask,
                     uint32_t node, bool hasSignal, int rssi, int snr);

}  // namespace gh
