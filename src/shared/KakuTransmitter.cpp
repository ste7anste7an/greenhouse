#include "KakuTransmitter.h"

namespace kaku {

bool Transmitter::begin(gpio_num_t pin, rmt_channel_t channel) {
  constexpr unsigned MemoryBlocks = 4;
  static_assert(Repeats * MaxSymbols < MemoryBlocks * 64, "TX needs space for a stop item");
  gpio_set_level(pin, 0);
  gpio_set_direction(pin, GPIO_MODE_OUTPUT);
  rmt_config_t config = RMT_DEFAULT_CONFIG_TX(pin, channel);
  config.mem_block_num = MemoryBlocks;
  if (rmt_config(&config) != ESP_OK || rmt_driver_install(channel, 0, 0) != ESP_OK) return false;
  channel_ = channel;
  return true;
}

bool Transmitter::busy() {
  if (active_) active_ = rmt_wait_tx_done(channel_, 0) == ESP_ERR_TIMEOUT;
  return active_;
}

esp_err_t Transmitter::send(const Frame& frame, bool wait) {
  if (channel_ == RMT_CHANNEL_MAX || busy()) return ESP_ERR_INVALID_STATE;
  Symbol symbols[MaxSymbols];
  const size_t count = encode(frame, symbols);
  if (!count) return ESP_ERR_INVALID_ARG;
  for (size_t i = 0; i < count; ++i) {
    rmt_item32_t item{};
    item.level0 = 1;
    item.duration0 = symbols[i].high;
    item.duration1 = symbols[i].low;
    for (unsigned repeat = 0; repeat < Repeats; ++repeat) items_[repeat * count + i] = item;
  }
  const esp_err_t result = rmt_write_items(channel_, items_, Repeats * count, wait);
  active_ = result == ESP_OK && !wait;
  return result;
}

}  // namespace kaku
