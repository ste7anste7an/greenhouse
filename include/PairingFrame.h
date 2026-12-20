#pragma once

#include <stdint.h>

namespace gh {

constexpr uint32_t PairingMagic = 0x31504847;
enum class PairingMessage : uint8_t { Find = 1, Ready, Start, Reply, Confirm, Saved };

struct __attribute__((packed)) PairingFrame {
  uint32_t magic = PairingMagic;
  PairingMessage message;
  uint8_t channel;
  uint8_t sender[6];
  uint8_t target[6];
  uint8_t attempt[16];
  uint8_t data[64];
};

}  // namespace gh
