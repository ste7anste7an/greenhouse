#if defined(GREENHOUSE_RELAY_MAINTENANCE) && !defined(GREENHOUSE_UNIT_C6L)

#include "RelayMaintenance.h"

#include <esp_heap_caps.h>
#include <mbedtls/platform.h>
#include <mbedtls/platform_util.h>
#include <mbedtls/ssl_internal.h>

namespace {

constexpr size_t BufferSize = MBEDTLS_SSL_IN_BUFFER_LEN > MBEDTLS_SSL_OUT_BUFFER_LEN
    ? MBEDTLS_SSL_IN_BUFFER_LEN : MBEDTLS_SSL_OUT_BUFFER_LEN;
constexpr size_t MinimumRecordBuffer = 12 * 1024;
void* buffers[2]{};
bool used[2]{};
portMUX_TYPE lock = portMUX_INITIALIZER_UNLOCKED;

void* allocateTls(size_t count, size_t size) {
  if (size && count > SIZE_MAX / size) return nullptr;
  const size_t bytes = count * size;
  void* buffer = nullptr;
  if (bytes >= MinimumRecordBuffer && bytes <= BufferSize) {
    portENTER_CRITICAL(&lock);
    for (size_t i = 0; i < 2; ++i) {
      if (buffers[i] && !used[i]) {
        used[i] = true;
        buffer = buffers[i];
        break;
      }
    }
    portEXIT_CRITICAL(&lock);
  }
  if (!buffer) return heap_caps_calloc(count, size, MALLOC_CAP_8BIT);
  memset(buffer, 0, bytes);
  return buffer;
}

void freeTls(void* buffer) {
  if (!buffer) return;
  for (size_t i = 0; i < 2; ++i) {
    if (buffer != buffers[i]) continue;
    mbedtls_platform_zeroize(buffer, BufferSize);
    portENTER_CRITICAL(&lock);
    used[i] = false;
    portEXIT_CRITICAL(&lock);
    return;
  }
  heap_caps_free(buffer);
}

}  // namespace

void gh::reserveRelayTlsMemory() {
  // Reserve the two fixed-size TLS record buffers before the radio stacks fragment RAM.
  unsigned count = 0;
  for (void*& buffer : buffers) {
#ifdef GREENHOUSE_T190_RELAY
    buffer = heap_caps_malloc(BufferSize, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
#endif
    if (!buffer) buffer = heap_caps_malloc(BufferSize, MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT);
    if (buffer) ++count;
  }
  mbedtls_platform_set_calloc_free(allocateTls, freeTls);
  Serial.printf("Relay TLS reserved %u record buffers of %u bytes.\r\n", count, static_cast<unsigned>(BufferSize));
}

#endif
