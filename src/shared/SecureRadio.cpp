#include "SecureRadio.h"
#include <mbedtls/md.h>
#include <mbedtls/platform_util.h>

extern "C" {
#include <mbedtls/constant_time.h>
}

namespace {

constexpr int Suites[] = {MBEDTLS_TLS_ECDHE_PSK_WITH_AES_128_CBC_SHA256, 0};
constexpr mbedtls_ecp_group_id Curves[] = {MBEDTLS_ECP_DP_SECP256R1, MBEDTLS_ECP_DP_NONE};
constexpr char Identity[] = "greenhouse";
constexpr TickType_t SendTimeout = pdMS_TO_TICKS(80);
constexpr uint8_t Broadcast[6] = {255, 255, 255, 255, 255, 255};
constexpr uint8_t Empty[6]{};
constexpr uint32_t DiscoveryMagic = 0x44524847;
constexpr uint8_t DiscoverRequest = 1;
constexpr uint8_t DiscoverReply = 2;

int randomBytes(void*, unsigned char* bytes, size_t length) {
  esp_fill_random(bytes, length);
  return 0;
}

}  // namespace

SecureRadio* SecureRadio::active_;

bool SecureRadio::open() {
  if (initialized_) {
    return true;
  }
  esp_read_mac(local_, ESP_MAC_WIFI_STA);
  sent_ = xSemaphoreCreateBinary();
  pairingFrames_ = xQueueCreate(5, sizeof(gh::PairingFrame));
  if (!sent_ || !pairingFrames_ || esp_now_init() != ESP_OK) {
    end();
    return false;
  }
  initialized_ = true;
  active_ = this;
  esp_now_peer_info_t broadcast{};
  memcpy(broadcast.peer_addr, Broadcast, sizeof(Broadcast));
  broadcast.ifidx = WIFI_IF_STA;
  if (esp_now_add_peer(&broadcast) != ESP_OK || esp_now_register_recv_cb(onReceive) != ESP_OK ||
      esp_now_register_send_cb(onSend) != ESP_OK) {
    end();
    return false;
  }
  return true;
}

bool SecureRadio::begin(const Pairing& pairing, bool server) {
  if (!open()) {
    return false;
  }
  server_ = server;
  const bool automatic = memcmp(pairing.peer, Empty, sizeof(Empty)) == 0;
  memcpy(secret_, pairing.secret, sizeof(secret_));
  mbedtls_ssl_init(&ssl_);
  mbedtls_ssl_config_init(&config_);
  mbedtls_ssl_cookie_init(&cookie_);
  if (mbedtls_ssl_config_defaults(&config_, server ? MBEDTLS_SSL_IS_SERVER : MBEDTLS_SSL_IS_CLIENT,
                                 MBEDTLS_SSL_TRANSPORT_DATAGRAM, MBEDTLS_SSL_PRESET_DEFAULT) != 0 ||
      mbedtls_ssl_conf_psk(&config_, pairing.secret, sizeof(pairing.secret),
                           reinterpret_cast<const unsigned char*>(Identity), sizeof(Identity) - 1) != 0) {
    end();
    return false;
  }
  mbedtls_ssl_conf_rng(&config_, randomBytes, nullptr);
  mbedtls_ssl_conf_min_version(&config_, MBEDTLS_SSL_MAJOR_VERSION_3, MBEDTLS_SSL_MINOR_VERSION_3);
  mbedtls_ssl_conf_max_version(&config_, MBEDTLS_SSL_MAJOR_VERSION_3, MBEDTLS_SSL_MINOR_VERSION_3);
  mbedtls_ssl_conf_ciphersuites(&config_, Suites);
  mbedtls_ssl_conf_curves(&config_, Curves);
  mbedtls_ssl_conf_encrypt_then_mac(&config_, MBEDTLS_SSL_ETM_ENABLED);
  mbedtls_ssl_conf_handshake_timeout(&config_, 180, 1100);
  if (server) {
    if (mbedtls_ssl_cookie_setup(&cookie_, randomBytes, nullptr) != 0) {
      end();
      return false;
    }
    mbedtls_ssl_conf_dtls_cookies(&config_, mbedtls_ssl_cookie_write, mbedtls_ssl_cookie_check, &cookie_);
  }

  received_ = xQueueCreate(12, sizeof(Datagram));
  if (automatic) {
    discovery_ = xQueueCreate(4, sizeof(Discovery));
  }
  if (!received_ || (automatic && !discovery_) || mbedtls_ssl_setup(&ssl_, &config_) != 0 ||
      (!automatic && !setPeer(pairing.peer)) || !reset()) {
    end();
    return false;
  }
  const wifi_promiscuous_filter_t filter{WIFI_PROMIS_FILTER_MASK_MGMT};
  monitoringRssi_ = esp_wifi_set_promiscuous_filter(&filter) == ESP_OK &&
                    esp_wifi_set_promiscuous_rx_cb(onWifiFrame) == ESP_OK &&
                    esp_wifi_set_promiscuous(true) == ESP_OK;
  return true;
}

void SecureRadio::end() {
  listenForPairing_ = false;
  if (monitoringRssi_) {
    esp_wifi_set_promiscuous(false);
    esp_wifi_set_promiscuous_rx_cb(nullptr);
    monitoringRssi_ = false;
  }
  if (initialized_) {
    esp_now_deinit();
    initialized_ = false;
  }
  active_ = nullptr;
  if (received_) {
    vQueueDelete(received_);
    received_ = nullptr;
  }
  if (sent_) {
    vSemaphoreDelete(sent_);
    sent_ = nullptr;
  }
  if (discovery_) {
    vQueueDelete(discovery_);
    discovery_ = nullptr;
  }
  if (pairingFrames_) {
    vQueueDelete(pairingFrames_);
    pairingFrames_ = nullptr;
  }
  memset(peer_, 0, sizeof(peer_));
  peerRssi_ = gh::UnknownRssi;
  mbedtls_platform_zeroize(secret_, sizeof(secret_));
  txPending_ = false;
  mbedtls_ssl_free(&ssl_);
  mbedtls_ssl_config_free(&config_);
  mbedtls_ssl_cookie_free(&cookie_);
}

void SecureRadio::listenForPairing(bool enabled) {
  if (pairingFrames_ && enabled) {
    xQueueReset(pairingFrames_);
  }
  listenForPairing_ = enabled;
}

bool SecureRadio::receivePairing(gh::PairingFrame& frame, TickType_t wait) {
  return pairingFrames_ && xQueueReceive(pairingFrames_, &frame, wait) == pdTRUE;
}

bool SecureRadio::sendPairing(gh::PairingFrame& frame) {
  memcpy(frame.sender, local_, sizeof(local_));
  return transmit(Broadcast, reinterpret_cast<const uint8_t*>(&frame), sizeof(frame));
}

bool SecureRadio::reset(bool discardFrames) {
  if (discardFrames) {
    xQueueReset(received_);
    peerRssi_ = gh::UnknownRssi;
  }
  if (mbedtls_ssl_session_reset(&ssl_) != 0) {
    return false;
  }
  mbedtls_ssl_set_mtu(&ssl_, ESP_NOW_MAX_DATA_LEN);
  mbedtls_ssl_set_bio(&ssl_, this, send, receive, nullptr);
  mbedtls_ssl_set_timer_cb(&ssl_, &timer_, mbedtls_timing_set_delay, mbedtls_timing_get_delay);
  return !server_ || memcmp(peer_, Empty, sizeof(Empty)) == 0 ||
         mbedtls_ssl_set_client_transport_id(&ssl_, peer_, sizeof(peer_)) == 0;
}

bool SecureRadio::probe() {
  if (discovery_) {
    return discover();
  }
  constexpr uint8_t LinkProbe = 0;
  bool acknowledged = false;
  return transmit(peer_, &LinkProbe, sizeof(LinkProbe), &acknowledged) && acknowledged;
}

bool SecureRadio::setPeer(const uint8_t* mac) {
  if ((mac[0] & 1) || memcmp(mac, Empty, sizeof(Empty)) == 0) {
    return false;
  }
  if (memcmp(mac, peer_, sizeof(peer_)) == 0) {
    return true;
  }
  if (memcmp(peer_, Empty, sizeof(Empty)) != 0) {
    esp_now_del_peer(peer_);
  }
  memset(peer_, 0, sizeof(peer_));
  esp_now_peer_info_t peer{};
  memcpy(peer.peer_addr, mac, sizeof(peer.peer_addr));
  peer.ifidx = WIFI_IF_STA;
  if (esp_now_add_peer(&peer) != ESP_OK) {
    return false;
  }
  memcpy(peer_, mac, sizeof(peer_));
  return true;
}

bool SecureRadio::signDiscovery(Discovery& frame) {
  const auto* sha256 = mbedtls_md_info_from_type(MBEDTLS_MD_SHA256);
  return mbedtls_md_hmac(sha256, secret_, sizeof(secret_),
                         reinterpret_cast<const uint8_t*>(&frame), offsetof(Discovery, tag), frame.tag) == 0;
}

bool SecureRadio::validDiscovery(const Discovery& frame) {
  Discovery expected = frame;
  return signDiscovery(expected) && mbedtls_ct_memcmp(expected.tag, frame.tag, sizeof(frame.tag)) == 0;
}

bool SecureRadio::discover() {
  Discovery request{};
  request.magic = DiscoveryMagic;
  request.type = DiscoverRequest;
  memcpy(request.sender, local_, sizeof(local_));
  esp_fill_random(request.nonce, sizeof(request.nonce));
  xQueueReset(discovery_);
  if (!signDiscovery(request) ||
      !transmit(Broadcast, reinterpret_cast<const uint8_t*>(&request), sizeof(request))) {
    return false;
  }
  const uint32_t started = millis();
  while (millis() - started < 125) {
    Discovery reply;
    if (xQueueReceive(discovery_, &reply, pdMS_TO_TICKS(10)) == pdTRUE &&
        reply.type == DiscoverReply && memcmp(reply.target, local_, sizeof(local_)) == 0 &&
        memcmp(reply.nonce, request.nonce, sizeof(request.nonce)) == 0 && validDiscovery(reply)) {
      return setPeer(reply.sender);
    }
  }
  return false;
}

void SecureRadio::answerDiscovery(bool canSwitchPeer) {
  Discovery request;
  if (!discovery_ || xQueueReceive(discovery_, &request, 0) != pdTRUE ||
      request.type != DiscoverRequest || !validDiscovery(request)) {
    return;
  }
  if (memcmp(request.sender, peer_, sizeof(peer_)) != 0 &&
      (!canSwitchPeer || !setPeer(request.sender) || !reset())) {
    return;
  }
  Discovery reply{};
  reply.magic = DiscoveryMagic;
  reply.type = DiscoverReply;
  memcpy(reply.sender, local_, sizeof(local_));
  memcpy(reply.target, request.sender, sizeof(reply.target));
  memcpy(reply.nonce, request.nonce, sizeof(reply.nonce));
  if (signDiscovery(reply)) {
    transmit(Broadcast, reinterpret_cast<const uint8_t*>(&reply), sizeof(reply));
  }
}

bool SecureRadio::pending() const {
  return received_ && uxQueueMessagesWaiting(received_) != 0;
}

int SecureRadio::handshake() {
  const int result = mbedtls_ssl_handshake(&ssl_);
  if (result == 0 && (!ssl_.session || !ssl_.session->encrypt_then_mac)) {
    return MBEDTLS_ERR_SSL_BAD_HS_SERVER_HELLO;
  }
  return result;
}

int SecureRadio::read(void* data, size_t capacity) {
  return mbedtls_ssl_read(&ssl_, static_cast<unsigned char*>(data), capacity);
}

int SecureRadio::write(const void* data, size_t length) {
  return mbedtls_ssl_write(&ssl_, static_cast<const unsigned char*>(data), length);
}

void SecureRadio::close() {
  mbedtls_ssl_close_notify(&ssl_);
}

bool SecureRadio::waiting(int result) {
  return result == MBEDTLS_ERR_SSL_WANT_READ || result == MBEDTLS_ERR_SSL_WANT_WRITE;
}

bool SecureRadio::transmit(const uint8_t* mac, const uint8_t* bytes, size_t length, bool* acknowledged) {
  if (txPending_) {
    if (xSemaphoreTake(sent_, SendTimeout) != pdTRUE) {
      return false;
    }
    txPending_ = false;
  }
  memcpy(txMac_, mac, sizeof(txMac_));
  if (esp_now_send(mac, bytes, length) != ESP_OK) {
    return false;
  }
  txPending_ = xSemaphoreTake(sent_, SendTimeout) != pdTRUE;
  if (acknowledged) {
    *acknowledged = !txPending_ && txAcknowledged_;
  }
  return true;
}

int SecureRadio::send(void* context, const unsigned char* bytes, size_t length) {
  auto& link = *static_cast<SecureRadio*>(context);
  return link.transmit(link.peer_, bytes, length) ? static_cast<int>(length) : MBEDTLS_ERR_SSL_WANT_WRITE;
}

int SecureRadio::receive(void* context, unsigned char* bytes, size_t capacity) {
  auto& link = *static_cast<SecureRadio*>(context);
  Datagram datagram;
  if (xQueueReceive(link.received_, &datagram, 0) != pdTRUE) {
    return MBEDTLS_ERR_SSL_WANT_READ;
  }
  if (datagram.length > capacity) {
    return MBEDTLS_ERR_SSL_BUFFER_TOO_SMALL;
  }
  memcpy(bytes, datagram.bytes, datagram.length);
  return datagram.length;
}

void SecureRadio::onReceive(const uint8_t* mac, const uint8_t* bytes, int length) {
  SecureRadio* link = active_;
  if (!link || length < 13 || length > ESP_NOW_MAX_DATA_LEN) {
    return;
  }
  if (length == sizeof(gh::PairingFrame)) {
    gh::PairingFrame frame;
    memcpy(&frame, bytes, sizeof(frame));
    if (frame.magic == gh::PairingMagic) {
      if (link->listenForPairing_ && memcmp(mac, frame.sender, sizeof(frame.sender)) == 0) {
        xQueueSend(link->pairingFrames_, &frame, 0);
      }
      return;
    }
  }
  if (link->discovery_ && length == sizeof(Discovery)) {
    Discovery discovery;
    memcpy(&discovery, bytes, sizeof(discovery));
    if (discovery.magic == DiscoveryMagic) {
      if (memcmp(mac, discovery.sender, 6) == 0) {
        xQueueSend(link->discovery_, &discovery, 0);
      }
      return;
    }
  }
  if (!link->received_ || memcmp(mac, link->peer_, 6) != 0) {
    return;
  }
  Datagram datagram{};
  datagram.length = length;
  memcpy(datagram.bytes, bytes, length);
  xQueueSend(link->received_, &datagram, 0);
}

void SecureRadio::onSend(const uint8_t* mac, esp_now_send_status_t status) {
  SecureRadio* link = active_;
  if (link && memcmp(mac, link->txMac_, 6) == 0) {
    link->txAcknowledged_ = status == ESP_NOW_SEND_SUCCESS;
    xSemaphoreGive(link->sent_);
  }
}

void SecureRadio::onWifiFrame(void* buffer, wifi_promiscuous_pkt_type_t type) {
  SecureRadio* link = active_;
  if (!link || type != WIFI_PKT_MGMT) {
    return;
  }
  const auto* packet = static_cast<const wifi_promiscuous_pkt_t*>(buffer);
  const uint8_t* frame = packet->payload;
  // ESP-IDF 4.4 exposes RSSI here. Match the destination and source in the
  // 802.11 header and Espressif's vendor action identifiers.
  constexpr uint8_t VendorAction[] = {127, 0x18, 0xfe, 0x34};
  constexpr uint8_t EspNowElement[] = {0x18, 0xfe, 0x34, 4};
  if (packet->rx_ctrl.rx_state == 0 && packet->rx_ctrl.sig_len >= 42 && frame[0] == 0xd0 &&
      memcmp(frame + 4, link->local_, sizeof(link->local_)) == 0 &&
      memcmp(frame + 10, link->peer_, sizeof(link->peer_)) == 0 &&
      memcmp(frame + 24, VendorAction, sizeof(VendorAction)) == 0 &&
      frame[32] == 0xdd && memcmp(frame + 34, EspNowElement, sizeof(EspNowElement)) == 0 &&
      gh::validRssi(packet->rx_ctrl.rssi)) {
    link->peerRssi_ = packet->rx_ctrl.rssi;
  }
}
