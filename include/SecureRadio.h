#pragma once

#include <esp_now.h>
#include <esp_wifi.h>
#include <freertos/FreeRTOS.h>
#include <freertos/semphr.h>
#include <mbedtls/ssl.h>
#include <mbedtls/ssl_cookie.h>
#include <mbedtls/timing.h>
#include <atomic>
#include "PairingFrame.h"
#include "RadioSettings.h"

// One DTLS datagram per ESP-NOW unicast frame. The Wi-Fi callbacks only handle queues.
class SecureRadio {
 public:
  bool open();
  bool begin(const Pairing& pairing, bool server);
  void end();
  bool reset(bool discardFrames = true);
  bool probe();
  void answerDiscovery(bool canSwitchPeer);
  bool pending() const;
  int handshake();
  int read(void* data, size_t capacity);
  int write(const void* data, size_t length);
  void close();
  void listenForPairing(bool enabled);
  bool receivePairing(gh::PairingFrame& frame, TickType_t wait = 0);
  bool sendPairing(gh::PairingFrame& frame);
  int8_t rssi() const { return static_cast<int8_t>(peerRssi_.load()); }
  static bool waiting(int result);

 private:
  struct Datagram {
    uint16_t length;
    uint8_t bytes[ESP_NOW_MAX_DATA_LEN];
  };

  struct __attribute__((packed)) Discovery {
    uint32_t magic;
    uint8_t type;
    uint8_t sender[6];
    uint8_t target[6];
    uint8_t nonce[12];
    uint8_t tag[32];
  };

  bool setPeer(const uint8_t* mac);
  bool signDiscovery(Discovery& frame);
  bool validDiscovery(const Discovery& frame);
  bool discover();
  bool transmit(const uint8_t* mac, const uint8_t* bytes, size_t length, bool* acknowledged = nullptr);
  static int send(void* context, const unsigned char* bytes, size_t length);
  static int receive(void* context, unsigned char* bytes, size_t capacity);
  static void onReceive(const uint8_t* mac, const uint8_t* bytes, int length);
  static void onSend(const uint8_t* mac, esp_now_send_status_t status);
  static void onWifiFrame(void* buffer, wifi_promiscuous_pkt_type_t type);

  static SecureRadio* active_;
  QueueHandle_t received_ = nullptr;
  QueueHandle_t discovery_ = nullptr;
  QueueHandle_t pairingFrames_ = nullptr;
  std::atomic<bool> listenForPairing_{false};
  std::atomic<int> peerRssi_{gh::UnknownRssi};
  SemaphoreHandle_t sent_ = nullptr;
  bool txPending_ = false;
  bool txAcknowledged_ = false;
  bool initialized_ = false;
  bool monitoringRssi_ = false;
  bool server_ = false;
  uint8_t local_[6]{};
  uint8_t peer_[6]{};
  uint8_t txMac_[6]{};
  uint8_t secret_[32]{};
  mbedtls_ssl_context ssl_{};
  mbedtls_ssl_config config_{};
  mbedtls_ssl_cookie_ctx cookie_{};
  mbedtls_timing_delay_context timer_{};
};
