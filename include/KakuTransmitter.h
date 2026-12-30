#pragma once

#ifdef GREENHOUSE_UNIT_C6L
#include <driver/rmt_tx.h>
#else
#include <driver/rmt.h>
#endif

#include "KakuProtocol.h"

namespace kaku {

class Transmitter {
 public:
  static constexpr unsigned Repeats = 3;
#ifdef GREENHOUSE_UNIT_C6L
  bool begin(gpio_num_t pin);
#else
  bool begin(gpio_num_t pin, rmt_channel_t channel = RMT_CHANNEL_0);
#endif
  esp_err_t send(const Frame& frame, bool wait);
  bool busy();

 private:
#ifdef GREENHOUSE_UNIT_C6L
  using Pulse = rmt_symbol_word_t;
  rmt_channel_handle_t channel_ = nullptr;
  rmt_encoder_handle_t encoder_ = nullptr;
#else
  using Pulse = rmt_item32_t;
  rmt_channel_t channel_ = RMT_CHANNEL_MAX;
#endif
  bool active_ = false;
  Pulse items_[Repeats * MaxSymbols];
};

}  // namespace kaku
