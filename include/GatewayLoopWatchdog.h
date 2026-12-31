#pragma once

#include <Arduino.h>
#include <atomic>
#include <esp_system.h>
#include <esp_timer.h>

namespace gh {

class GatewayLoopWatchdog {
 public:
  void begin(uint32_t timeoutMs) {
    timeoutMs_ = timeoutMs;
    heartbeat();
    esp_timer_create_args_t config{};
    config.callback = [](void* context) {
      const auto& watchdog = *static_cast<GatewayLoopWatchdog*>(context);
      const auto lastHeartbeat = watchdog.lastHeartbeat_.load();
      if (millis() - lastHeartbeat >= watchdog.timeoutMs_ &&
          lastHeartbeat == watchdog.lastHeartbeat_.load()) esp_restart();
    };
    config.arg = this;
    config.name = "gateway-loop";
    esp_timer_handle_t timer = nullptr;
    if (esp_timer_create(&config, &timer) == ESP_OK && esp_timer_start_periodic(timer, 1000000) == ESP_OK) return;
    if (timer) esp_timer_delete(timer);
    Serial.println("Could not start the gateway loop watchdog.");
  }

  void heartbeat() { lastHeartbeat_.store(millis()); }

 private:
  std::atomic<uint32_t> lastHeartbeat_{0};
  uint32_t timeoutMs_ = 0;
};

}  // namespace gh
