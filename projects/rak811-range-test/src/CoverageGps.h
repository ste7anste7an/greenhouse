#pragma once

#include <stdint.h>

namespace coverageGps {

struct Sample {
  bool valid;
  double latitude;
  double longitude;
  uint32_t ageMs;
  char utc[26];
  int satellites;
  int cn0;
  double accuracyMeters;
};

void begin();
void poll(uint32_t now);
Sample sample(uint32_t now);

}  // namespace coverageGps
