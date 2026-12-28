#include "KakuProtocol.h"

namespace kaku {
namespace {

constexpr uint32_t ClassicMask = 0x700;
constexpr uint32_t ClassicMarker = 0x600;
constexpr uint32_t StateBit = 0x10;

bool inRange(uint16_t pulse, uint16_t period, unsigned minTwentieths, unsigned maxTwentieths) {
  const unsigned scaled = pulse * 20U;
  return scaled >= period * minTwentieths && scaled <= period * maxTwentieths;
}

bool shortPulse(uint16_t pulse, uint16_t period) {
  return inRange(pulse, period, 9, 35);
}

bool periodValid(uint16_t period) {
  return period >= 150 && period <= 550;
}

bool decodeClassic(const uint16_t* pulses, Frame& frame) {
  const uint16_t period = pulses[0];
  if (!periodValid(period) || !shortPulse(pulses[48], period)) return false;

  uint32_t code = 0;
  for (unsigned bit = 0; bit < 12; ++bit) {
    const uint16_t* symbol = pulses + 4 * bit;
    if (!shortPulse(symbol[0], period) || !inRange(symbol[1], period, 39, 114)) return false;
    if (inRange(symbol[2], period, 39, 114) && shortPulse(symbol[3], period)) {
      code |= 1U << bit;
    } else if (!shortPulse(symbol[2], period) || !inRange(symbol[3], period, 39, 114)) {
      return false;
    }
  }
  if ((code & ClassicMask) != ClassicMarker) return false;
  frame = {code, Format::Classic, 0};
  return true;
}

bool decodeModern(const uint16_t* pulses, bool dimmer, Frame& frame) {
  const uint16_t period = pulses[0];
  const unsigned bits = dimmer ? 36 : 32;
  if (!periodValid(period) || !inRange(pulses[1], period, 128, 300) ||
      !shortPulse(pulses[2 + 4 * bits], period)) return false;

  uint32_t code = 0;
  uint8_t level = 0;
  for (unsigned bit = 0; bit < bits; ++bit) {
    const uint16_t* symbol = pulses + 2 + 4 * bit;
    if (!shortPulse(symbol[0], period) || !shortPulse(symbol[2], period)) return false;
    const bool firstShort = shortPulse(symbol[1], period);
    const bool lastShort = shortPulse(symbol[3], period);
    bool value = false;
    if (dimmer && bit == 27) {
      if (!firstShort || !lastShort) return false;
    } else if (inRange(symbol[1], period, 46, 135) && lastShort) {
      value = true;
    } else if (!firstShort || !inRange(symbol[3], period, 46, 135)) {
      return false;
    }
    if (bit < 32) code = (code << 1) | value;
    else level = (level << 1) | value;
  }
  frame = {code, dimmer ? Format::Dimmer : Format::Modern, level};
  return true;
}

}  // namespace

bool decode(const uint16_t* pulses, size_t count, Frame& frame) {
  // The receiver may produce idle noise before the actual frame. Validate only
  // complete symbols immediately before the final stop pulse.
  constexpr size_t ModernPulses = 131;
  constexpr size_t DimmerPulses = 147;
  constexpr size_t ClassicPulses = 49;
  if (count < ClassicPulses || count % 2 == 0) return false;
  if (count >= DimmerPulses && decodeModern(pulses + count - DimmerPulses, true, frame)) return true;
  if (count >= ModernPulses && decodeModern(pulses + count - ModernPulses, false, frame)) return true;
  return decodeClassic(pulses + count - ClassicPulses, frame);
}

bool valid(const Frame& frame) {
  switch (frame.format) {
    case Format::Classic:
      return frame.code <= 0xfff && (frame.code & ClassicMask) == ClassicMarker && frame.dimLevel == 0;
    case Format::Modern:
      return frame.dimLevel == 0;
    case Format::Dimmer:
      return !(frame.code & StateBit) && frame.dimLevel <= 15;
  }
  return false;
}

size_t encode(const Frame& frame, Symbol (&symbols)[MaxSymbols]) {
  if (!valid(frame)) return 0;
  size_t count = 0;
  if (frame.format == Format::Classic) {
    constexpr uint16_t Period = 300;
    constexpr uint16_t Long = 4 * Period;
    for (unsigned bit = 0; bit < 12; ++bit) {
      symbols[count++] = {Period, Long};
      symbols[count++] = (frame.code & (1U << bit)) ? Symbol{Long, Period} : Symbol{Period, Long};
    }
    symbols[count++] = {Period, 38 * Period};
    return count;
  }

  constexpr uint16_t Period = 260;
  constexpr uint16_t Long = 5 * Period;
  const bool dimmer = frame.format == Format::Dimmer;
  const auto addBit = [&](bool one) {
    symbols[count++] = {Period, one ? Long : Period};
    symbols[count++] = {Period, one ? Period : Long};
  };
  symbols[count++] = {Period, 2700};
  for (int bit = 31; bit >= 0; --bit) {
    if (dimmer && bit == 4) {
      symbols[count++] = {Period, Period};
      symbols[count++] = {Period, Period};
    } else {
      addBit(frame.code & (uint32_t{1} << bit));
    }
  }
  if (dimmer) {
    for (int bit = 3; bit >= 0; --bit) addBit(frame.dimLevel & (1U << bit));
  }
  symbols[count++] = {Period, 40 * Period};
  return count;
}

}  // namespace kaku
