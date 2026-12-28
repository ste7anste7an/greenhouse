#pragma once

#include <stddef.h>
#include <stdint.h>

namespace kaku {

enum class Format : uint8_t { Classic = 1, Modern = 2, Dimmer = 3 };

struct Frame {
  uint32_t code;
  Format format;
  uint8_t dimLevel;

  bool operator==(const Frame& other) const {
    return code == other.code && format == other.format && dimLevel == other.dimLevel;
  }
};

struct Symbol {
  uint16_t high;
  uint16_t low;
};

constexpr size_t MaxSymbols = 74;

// Pulses alternate high and low, starting high. The receiver supplies the final
// idle gap separately, so the array ends with the short high stop pulse.
bool decode(const uint16_t* pulses, size_t count, Frame& frame);
bool valid(const Frame& frame);
size_t encode(const Frame& frame, Symbol (&symbols)[MaxSymbols]);

}  // namespace kaku
