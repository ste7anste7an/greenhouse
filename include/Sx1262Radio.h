#pragma once

#include <RadioLib.h>

#include "GreenhouseLora.h"

namespace gh {

class Sx1262Radio {
 public:
  using Result = Rak811::Result;
  static constexpr size_t MaxPayload = Rak811::MaxPayload;

  Sx1262Radio();
  void begin();
  void configure();
  void poll();
  void receiveMode();
  void sendMode();
  void send(const void* payload, size_t length);
  Result result() const { return result_; }
  size_t take(void* payload, size_t capacity, int& rssi, int& snr);

 private:
  enum class Mode { Standby, Transmitting, Receiving };
  void setResult(const char* operation, int16_t status);

#ifndef GREENHOUSE_UNIT_C6L
  SPIClass spi_;
#endif
  Module module_;
  SX1262 radio_;
  Mode mode_ = Mode::Standby;
  Result result_ = Result::Idle;
  uint32_t txStartedAt_ = 0;
  uint8_t payload_[MaxPayload]{};
  size_t payloadLength_ = 0;
  int rssi_ = 0;
  int snr_ = 0;
};

}  // namespace gh
