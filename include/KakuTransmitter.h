#pragma once

#include <driver/rmt.h>

#include "KakuProtocol.h"

namespace kaku {

class Transmitter {
 public:
  static constexpr unsigned Repeats = 3;
  bool begin(gpio_num_t pin, rmt_channel_t channel);
  esp_err_t send(const Frame& frame, bool wait);
  bool busy();

 private:
  rmt_channel_t channel_ = RMT_CHANNEL_MAX;
  bool active_ = false;
  rmt_item32_t items_[Repeats * MaxSymbols];
};

}  // namespace kaku
