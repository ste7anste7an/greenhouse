#if defined(GREENHOUSE_RELAY_MAINTENANCE) || defined(GREENHOUSE_LORA_GATEWAY)

#include "HeaterLora.h"
#include <mbedtls/ccm.h>

#if __has_include("HeaterLora.local.h")
#include "HeaterLora.local.h"
#endif

namespace gh {

bool heaterLinkConfigured() {
#if __has_include("HeaterLora.local.h")
  return true;
#else
  return false;
#endif
}

namespace {

bool cryptHeaterPacket(HeaterPacket& packet, bool seal) {
#if __has_include("HeaterLora.local.h")
  static_assert(sizeof(HeaterLoraKey) == 16, "Use a dedicated 128-bit key for the heater link");
  uint8_t nonce[13];
  // The relay supplies a new boot session and slot. The kind separates the two directions.
  memcpy(nonce, &packet, 12);
  nonce[12] = static_cast<uint8_t>(packet.kind);
  constexpr size_t HeaderBytes = offsetof(HeaterPacket, data);
  const auto* header = reinterpret_cast<const uint8_t*>(&packet);
  auto* data = reinterpret_cast<uint8_t*>(&packet.data);
  uint8_t output[sizeof(packet.data)];
  mbedtls_ccm_context ctx;
  mbedtls_ccm_init(&ctx);
  int result = mbedtls_ccm_setkey(&ctx, MBEDTLS_CIPHER_ID_AES, HeaterLoraKey, 128);
  if (!result) {
    if (seal) {
      result = mbedtls_ccm_encrypt_and_tag(&ctx, sizeof(output), nonce, sizeof(nonce), header, HeaderBytes,
                                           data, output, packet.authenticator, sizeof(packet.authenticator));
    } else {
      result = mbedtls_ccm_auth_decrypt(&ctx, sizeof(output), nonce, sizeof(nonce), header, HeaderBytes,
                                        data, output, packet.authenticator, sizeof(packet.authenticator));
    }
  }
  mbedtls_ccm_free(&ctx);
  if (result) return false;
  memcpy(data, output, sizeof(output));
  return true;
#else
  (void)packet;
  (void)seal;
  return false;
#endif
}

}  // namespace

bool sealHeaterPacket(HeaterPacket& packet) { return cryptHeaterPacket(packet, true); }
bool openHeaterPacket(HeaterPacket& packet) { return cryptHeaterPacket(packet, false); }

HeaterWireConfig packHeaterConfig(const HeaterConfig& config) {
  HeaterWireConfig wire{};
  for (unsigned i = 0; i < HeaterActionCount; ++i) {
    wire.codes[i] = config.codes[i].value;
    if (config.codes[i].bits) wire.formats |= (config.codes[i].bits == 12 ? 1U : 2U) << (2 * i);
  }
  for (unsigned i = 0; i < HeaterTriggerCount; ++i) {
    wire.temperature[i] = config.triggers[i].temperature;
    wire.actions[i] = config.triggers[i].falling | (config.triggers[i].rising << 3);
  }
  wire.burst = config.intervalMinutes << 2;
  return wire;
}

bool unpackHeaterConfig(const HeaterWireConfig& wire, HeaterConfig& config) {
  if (wire.burst >> 2) config.intervalMinutes = wire.burst >> 2;
  for (unsigned i = 0; i < HeaterActionCount; ++i) {
    const uint8_t format = (wire.formats >> (2 * i)) & 3;
    if (format == 3) return false;
    config.codes[i].bits = format == 0 ? 0 : format == 1 ? 12 : 32;
    config.codes[i].value = wire.codes[i];
  }
  for (unsigned i = 0; i < HeaterTriggerCount; ++i) {
    if (wire.actions[i] & 0xc0) return false;
    config.triggers[i].temperature = wire.temperature[i];
    config.triggers[i].falling = wire.actions[i] & 7;
    config.triggers[i].rising = wire.actions[i] >> 3;
  }
  return validHeaterConfig(config);
}

}  // namespace gh

#endif
