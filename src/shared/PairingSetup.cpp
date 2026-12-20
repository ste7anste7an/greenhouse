#include "PairingSetup.h"

#include <WiFi.h>
#include <esp_wifi.h>
#include <sodium.h>

namespace {

using gh::PairingFrame;
using gh::PairingMessage;

constexpr uint32_t PairingWindow = 5 * 60 * 1000;
constexpr uint32_t AttemptWindow = 2800;
constexpr uint8_t MaxAttempts = 3;
constexpr uint8_t EmptyMac[6]{};
constexpr uint8_t Context[] = "greenhouse ESP-NOW enrollment v1";
constexpr char GatewayProof[] = "gateway ready";
constexpr char SensorProof[] = "sensor ready";
constexpr char SavedProof[] = "gateway saved";
constexpr char KeyContext[] = "GHpair01";

static_assert(sizeof(KeyContext) - 1 == crypto_kdf_CONTEXTBYTES);
static_assert(crypto_cpace_RESPONSEBYTES + crypto_auth_hmacsha256_BYTES <= sizeof(PairingFrame::data));

bool validPeer(const uint8_t* peer, const uint8_t* local) {
  return !(peer[0] & 1) && memcmp(peer, EmptyMac, sizeof(EmptyMac)) != 0 && memcmp(peer, local, 6) != 0;
}

bool sameAttempt(const PairingFrame& request, const PairingFrame& reply) {
  return memcmp(request.attempt, reply.attempt, sizeof(reply.attempt)) == 0;
}

PairingFrame respond(const PairingFrame& request, PairingMessage message, uint8_t channel) {
  PairingFrame reply{};
  reply.message = message;
  reply.channel = channel;
  memcpy(reply.target, request.sender, sizeof(reply.target));
  memcpy(reply.attempt, request.attempt, sizeof(reply.attempt));
  return reply;
}

void makeProof(uint8_t* out, const char* label, const uint8_t* key) {
  crypto_auth_hmacsha256(out, reinterpret_cast<const uint8_t*>(label), strlen(label), key);
}

bool checkProof(const uint8_t* proof, const char* label, const uint8_t* key) {
  return crypto_auth_hmacsha256_verify(proof, reinterpret_cast<const uint8_t*>(label), strlen(label), key) == 0;
}

bool storePairing(RadioSettings& settings, const uint8_t* peer, const crypto_cpace_shared_keys& keys, bool stage) {
  Pairing pairing{};
  memcpy(pairing.peer, peer, sizeof(pairing.peer));
  const bool saved = crypto_kdf_derive_from_key(pairing.secret, sizeof(pairing.secret), 1, KeyContext,
                                                keys.client_sk) == 0 &&
                     (stage ? settings.stagePairing(pairing) : settings.setPairing(pairing));
  sodium_memzero(&pairing, sizeof(pairing));
  return saved;
}

bool exchange(SecureRadio& radio, PairingFrame& request, PairingMessage expected, PairingFrame& reply,
              uint8_t repeats, uint32_t wait) {
  for (uint8_t index = 0; index < repeats; ++index) {
    if (!radio.sendPairing(request)) {
      continue;
    }
    const uint32_t started = millis();
    while (millis() - started < wait) {
      if (radio.receivePairing(reply, pdMS_TO_TICKS(10)) && reply.message == expected &&
          sameAttempt(request, reply) && memcmp(reply.target, request.sender, sizeof(reply.target)) == 0 &&
          validPeer(reply.sender, request.sender) &&
          (expected == PairingMessage::Ready || memcmp(reply.sender, request.target, sizeof(reply.sender)) == 0)) {
        return true;
      }
    }
  }
  return false;
}

bool findGateway(SecureRadio& radio, uint8_t preferred, PairingFrame& ready) {
  PairingFrame request{};
  request.message = PairingMessage::Find;
  esp_fill_random(request.attempt, sizeof(request.attempt));
  for (uint8_t offset = 0; offset < gh::LastChannel; ++offset) {
    const uint8_t channel = (preferred - 1 + offset) % gh::LastChannel + 1;
    if (esp_wifi_set_channel(channel, WIFI_SECOND_CHAN_NONE) == ESP_OK &&
        exchange(radio, request, PairingMessage::Ready, ready, 1, 150) &&
        ready.channel >= 1 && ready.channel <= gh::LastChannel) {
      return true;
    }
  }
  return false;
}

uint8_t enroll(SecureRadio& radio, RadioSettings& settings, const char* code, uint8_t preferred) {
  PairingFrame ready;
  if (!findGateway(radio, preferred, ready) || esp_wifi_set_channel(ready.channel, WIFI_SECOND_CHAN_NONE) != ESP_OK) {
    return 0;
  }
  PairingFrame start = respond(ready, PairingMessage::Start, ready.channel);
  crypto_cpace_state state{};
  crypto_cpace_shared_keys keys{};
  PairingFrame reply;
  const bool authenticated =
      crypto_cpace_step1(&state, start.data, code, strlen(code),
                         reinterpret_cast<const char*>(ready.target), sizeof(ready.target),
                         reinterpret_cast<const char*>(ready.sender), sizeof(ready.sender), Context, sizeof(Context)) == 0 &&
      exchange(radio, start, PairingMessage::Reply, reply, 3, 380) &&
      crypto_cpace_step3(&state, &keys, reply.data) == 0 &&
      checkProof(reply.data + crypto_cpace_RESPONSEBYTES, GatewayProof, keys.server_sk);
  sodium_memzero(&state, sizeof(state));
  const bool staged = authenticated && storePairing(settings, ready.sender, keys, true);
  if (staged) {
    PairingFrame confirm = respond(reply, PairingMessage::Confirm, ready.channel);
    makeProof(confirm.data, SensorProof, keys.client_sk);
    PairingFrame receipt;
    if (exchange(radio, confirm, PairingMessage::Saved, receipt, 4, 280) &&
        checkProof(receipt.data, SavedProof, keys.server_sk)) {
      settings.setPairing(*settings.stagedPairing());
    }
    // Keep the staged credential if the final receipt was lost. The first
    // authenticated temperature ACK also confirms the gateway saved it.
  }
  sodium_memzero(&keys, sizeof(keys));
  return staged ? ready.channel : 0;
}

}  // namespace

bool GatewayPairing::arm(SecureRadio& radio, const char* code) {
  if (!RadioSettings::validPairingCode(code) || crypto_cpace_init() < 0 || !radio.open()) {
    return false;
  }
  close(radio, "Waiting for the sensor. Pairing is open for five minutes.");
  esp_read_mac(local_, ESP_MAC_WIFI_STA);
  strlcpy(code_, code, sizeof(code_));
  opened_ = millis();
  attempts_ = 0;
  lastReady_ = opened_ - 60;
  radio.listenForPairing(true);
  return true;
}

void GatewayPairing::close(SecureRadio& radio, const char* status) {
  radio.listenForPairing(false);
  sodium_memzero(code_, sizeof(code_));
  sodium_memzero(&keys_, sizeof(keys_));
  reply_ = {};
  status_ = status;
}

bool GatewayPairing::service(SecureRadio& radio, RadioSettings& settings, uint8_t channel) {
  if (!code_[0]) {
    return false;
  }
  const uint32_t now = millis();
  if (now - opened_ >= PairingWindow) {
    close(radio, "Pairing timed out. Start a new pairing window to try again.");
    return false;
  }
  if (reply_.message == PairingMessage::Reply && now - attemptStarted_ >= AttemptWindow) {
    sodium_memzero(&keys_, sizeof(keys_));
    reply_ = {};
  }
  if (reply_.message != PairingMessage::Reply && attempts_ >= MaxAttempts) {
    close(radio, "Pairing attempts used. Start a new pairing window to try again.");
    return false;
  }

  PairingFrame request;
  if (!radio.receivePairing(request) || !validPeer(request.sender, local_) || !channel) {
    return false;
  }
  if (request.message == PairingMessage::Find && now - lastReady_ >= 50) {
    PairingFrame ready = respond(request, PairingMessage::Ready, channel);
    radio.sendPairing(ready);
    lastReady_ = now;
  }
  if (memcmp(request.target, local_, sizeof(local_)) != 0) {
    return false;
  }
  if (reply_.message == PairingMessage::Reply) {
    if (!sameAttempt(request, reply_) || memcmp(request.sender, reply_.target, sizeof(reply_.target)) != 0) {
      return false;
    }
    if (request.message == PairingMessage::Start) {
      radio.sendPairing(reply_);
    }
    if (request.message == PairingMessage::Confirm && checkProof(request.data, SensorProof, keys_.client_sk) &&
        storePairing(settings, request.sender, keys_, false)) {
      PairingFrame receipt = respond(request, PairingMessage::Saved, channel);
      makeProof(receipt.data, SavedProof, keys_.server_sk);
      for (uint8_t repeat = 0; repeat < 3; ++repeat) {
        radio.sendPairing(receipt);
      }
      close(radio, "Sensor paired successfully.");
      return true;
    }
    return false;
  }
  if (request.message == PairingMessage::Start) {
    ++attempts_;
    PairingFrame reply = respond(request, PairingMessage::Reply, channel);
    if (crypto_cpace_step2(reply.data, request.data, &keys_, code_, strlen(code_),
                           reinterpret_cast<const char*>(request.sender), sizeof(request.sender),
                           reinterpret_cast<const char*>(local_), sizeof(local_), Context, sizeof(Context)) == 0) {
      makeProof(reply.data + crypto_cpace_RESPONSEBYTES, GatewayProof, keys_.server_sk);
      reply_ = reply;
      attemptStarted_ = millis();
      radio.sendPairing(reply_);
    } else {
      sodium_memzero(&keys_, sizeof(keys_));
    }
  }
  return false;
}

uint8_t pairSensor(SecureRadio& radio, RadioSettings& settings, const char* code, uint8_t preferredChannel) {
  if (!RadioSettings::validPairingCode(code) || crypto_cpace_init() < 0 || !WiFi.mode(WIFI_STA)) {
    return 0;
  }
  esp_wifi_set_country_code("NL", false);
  esp_wifi_set_ps(WIFI_PS_NONE);
  uint8_t channel = 0;
  if (radio.open()) {
    radio.listenForPairing(true);
    channel = enroll(radio, settings, code, preferredChannel);
    radio.end();
  }
  WiFi.mode(WIFI_OFF);
  return channel;
}
