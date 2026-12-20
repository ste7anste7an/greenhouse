#pragma once

#include "Greenhouse.h"

struct Reading {
  uint32_t nodeSession;
  uint32_t gatewaySession;
  uint32_t timestamp;
  int32_t sampleUptime;
  uint16_t sequence;
  int16_t probe;
  uint16_t batteryMv;
  uint8_t live;
  uint8_t reserved;
};

static_assert(sizeof(Reading) == 24, "On-flash history record changed");

class History {
 public:
  bool begin();
  bool append(const Reading& reading);
  const Reading& at(size_t index) const;
  const Reading* find(uint32_t nodeSession, uint16_t sequence) const;
  size_t size() const { return count_; }
  bool writable() const { return writable_; }

 private:
  static constexpr size_t Capacity = 1008;
  bool load(const char* path, size_t& records);
  void cache(const Reading& reading);

  Reading* readings_ = nullptr;
  size_t first_ = 0;
  size_t count_ = 0;
  size_t activeRecords_ = 0;
  bool mounted_ = false;
  bool writable_ = false;
};
