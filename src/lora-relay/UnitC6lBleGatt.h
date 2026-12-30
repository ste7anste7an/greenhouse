#pragma once

#ifdef GREENHOUSE_UNIT_C6L
#include <cstdint>

class NimBLEAddress;

namespace gh {

constexpr unsigned XiaomiDeviceTokenBytes = 12;

void configureC6lBleGatt(const uint8_t* address, const uint8_t* deviceToken);
void offerC6lBleGatt(const uint8_t* address, const NimBLEAddress& peer, uint32_t scanGeneration);
const char* c6lBleGattStatus();

}  // namespace gh
#endif
