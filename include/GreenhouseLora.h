#pragma once

#include <Arduino.h>

namespace gh {

enum class LoraDisplayLink : uint8_t { Waiting, Failed, Connected };

constexpr uint32_t LoraReportIntervalMs = 30000;
constexpr uint32_t LoraProbeIntervalMs = 10000;
constexpr uint32_t LoraLinkTimeoutMs = 3 * LoraReportIntervalMs;
constexpr uint32_t LoraBleTimeoutMs = 300000;
constexpr uint32_t LoraReplyDelayMs = 500;

// The two ESP32 roles use the same little-endian wire format. The version
// markers also distinguish greenhouse traffic from the Core2 range test.
constexpr uint32_t LoraReportTag = 0x31524847;  // GHR1
constexpr uint32_t LoraAckTag = 0x31414847;     // GHA1
constexpr uint32_t LoraProbeTag = 0x31504847;   // GHP1
constexpr uint32_t LoraProbeAckTag = 0x314B4847; // GHK1

struct __attribute__((packed)) LoraReport {
  uint32_t tag;
  uint32_t node;
  uint32_t session;
  uint32_t sequence;
  uint32_t uptimeSeconds;
  uint32_t freeHeap;
  uint32_t transmitErrors;
  uint32_t acknowledgements;
  uint16_t bleAgeSeconds;
  int16_t temperature;
  uint16_t humidity;
  uint8_t battery;
  int8_t bleRssi;
  int16_t downlinkRssi;
  int8_t downlinkSnr;
};

struct __attribute__((packed)) LoraAck {
  uint32_t tag;
  uint32_t node;
  uint32_t session;
  uint32_t sequence;
};

static_assert(sizeof(LoraReport) == 43 && sizeof(LoraAck) == 16, "Unexpected LoRa wire format");

class Rak811 {
 public:
  static constexpr size_t MaxPayload = 48;
  enum class Result { Idle, Pending, Ok, Failed };

  explicit Rak811(HardwareSerial& uart) : uart_(uart) {}
  void begin();
  void poll();
  void queryVersion();
  void configure();
  void receiveMode();
  void sendMode();
  void send(const void* payload, size_t length);
  Result result() const { return result_; }
  size_t take(void* payload, size_t capacity, int& rssi, int& snr);

 private:
  void command(const char* text);
  void parseLine();
  HardwareSerial& uart_;
  Result result_ = Result::Idle;
  uint32_t commandAt_ = 0;
  char line_[144]{};
  size_t used_ = 0;
  bool overflow_ = false;
  uint8_t payload_[MaxPayload]{};
  size_t payloadLength_ = 0;
  int rssi_ = 0;
  int snr_ = 0;
};

}  // namespace gh
