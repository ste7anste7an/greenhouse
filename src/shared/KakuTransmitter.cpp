#include "KakuTransmitter.h"

#ifdef GREENHOUSE_UNIT_C6L
#include <soc/soc_caps.h>
#endif

namespace kaku {

#ifdef GREENHOUSE_UNIT_C6L
bool Transmitter::begin(gpio_num_t pin) {
  // M5Unified uses the current RMT driver for the RGB LED. ESP-IDF forbids
  // linking it with the legacy RMT driver in the same firmware.
  rmt_tx_channel_config_t config{};
  config.gpio_num = pin;
  config.clk_src = RMT_CLK_SRC_DEFAULT;
  config.resolution_hz = 1000000;
  config.mem_block_symbols = SOC_RMT_MEM_WORDS_PER_CHANNEL;
  config.trans_queue_depth = 1;
  rmt_channel_handle_t channel = nullptr;
  if (rmt_new_tx_channel(&config, &channel) != ESP_OK) return false;

  rmt_copy_encoder_config_t copyConfig{};
  rmt_encoder_handle_t encoder = nullptr;
  const esp_err_t encoded = rmt_new_copy_encoder(&copyConfig, &encoder);
  if (encoded == ESP_OK && rmt_enable(channel) == ESP_OK) {
    channel_ = channel;
    encoder_ = encoder;
    return true;
  }
  if (encoded == ESP_OK) rmt_del_encoder(encoder);
  rmt_del_channel(channel);
  return false;
}
#else
bool Transmitter::begin(gpio_num_t pin, rmt_channel_t channel) {
  constexpr unsigned MemoryBlocks = 4;
#if defined(CONFIG_IDF_TARGET_ESP32)
  static_assert(Repeats * MaxSymbols < MemoryBlocks * 64, "TX needs space for a stop item");
#endif
  // The RMT driver refills the buffer on chips whose hardware cannot hold the full burst.
  gpio_set_level(pin, 0);
  gpio_set_direction(pin, GPIO_MODE_OUTPUT);
  rmt_config_t config = RMT_DEFAULT_CONFIG_TX(pin, channel);
  config.mem_block_num = MemoryBlocks;
  if (rmt_config(&config) != ESP_OK || rmt_driver_install(channel, 0, 0) != ESP_OK) return false;
  channel_ = channel;
  return true;
}
#endif

bool Transmitter::busy() {
#ifdef GREENHOUSE_UNIT_C6L
  if (active_) active_ = rmt_tx_wait_all_done(channel_, 0) == ESP_ERR_TIMEOUT;
#else
  if (active_) active_ = rmt_wait_tx_done(channel_, 0) == ESP_ERR_TIMEOUT;
#endif
  return active_;
}

esp_err_t Transmitter::send(const Frame& frame, bool wait) {
#ifdef GREENHOUSE_UNIT_C6L
  if (!channel_ || busy()) return ESP_ERR_INVALID_STATE;
#else
  if (channel_ == RMT_CHANNEL_MAX || busy()) return ESP_ERR_INVALID_STATE;
#endif
  Symbol symbols[MaxSymbols];
  const size_t count = encode(frame, symbols);
  if (!count) return ESP_ERR_INVALID_ARG;
  for (size_t i = 0; i < count; ++i) {
    Pulse item{};
    item.level0 = 1;
    item.duration0 = symbols[i].high;
    item.duration1 = symbols[i].low;
    for (unsigned repeat = 0; repeat < Repeats; ++repeat) items_[repeat * count + i] = item;
  }
#ifdef GREENHOUSE_UNIT_C6L
  rmt_transmit_config_t config{};
  const esp_err_t result = rmt_transmit(channel_, encoder_, items_, Repeats * count * sizeof(Pulse), &config);
  if (result == ESP_OK && wait) return rmt_tx_wait_all_done(channel_, -1);
#else
  const esp_err_t result = rmt_write_items(channel_, items_, Repeats * count, wait);
#endif
  active_ = result == ESP_OK && !wait;
  return result;
}

}  // namespace kaku
