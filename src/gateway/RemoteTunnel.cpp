#include "RemoteTunnel.h"
#include <WebServer.h>

#ifdef GREENHOUSE_RELAY_MAINTENANCE
#define GREENHOUSE_TUNNEL_CONFIG "Esp32RelayTunnel.local.h"
#else
#define GREENHOUSE_TUNNEL_CONFIG "Esp32Tunnel.local.h"
#endif

#if defined(GREENHOUSE_REMOTE_TUNNEL) && !defined(GREENHOUSE_UNIT_C6L)
#include <esp_heap_caps.h>

extern "C" void* __real_esp_mbedtls_mem_calloc(size_t count, size_t size);

extern "C" void* __wrap_esp_mbedtls_mem_calloc(size_t count, size_t size) {
#if __has_include(GREENHOUSE_TUNNEL_CONFIG)
  // The Arduino ESP32 SDK allocates 16 KiB TLS records from internal RAM.
  // Leave that RAM available for Wi-Fi and Bluetooth on these PSRAM boards.
  if (void* memory = heap_caps_calloc(count, size, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT)) {
    return memory;
  }
#endif
  return __real_esp_mbedtls_mem_calloc(count, size);
}
#endif

#if defined(GREENHOUSE_REMOTE_TUNNEL) && __has_include(GREENHOUSE_TUNNEL_CONFIG)
#include <Arduino.h>
#include <WiFi.h>
#include <atomic>
#include <cerrno>
#include <esp_websocket_client.h>
#include <memory>
#include <new>
#include <sys/socket.h>
#include <time.h>

#include GREENHOUSE_TUNNEL_CONFIG
#include "TunnelTrust.h"

namespace {

constexpr size_t MaxRequest = 4096;
#if defined(GREENHOUSE_T190) && defined(GREENHOUSE_LORA_GATEWAY)
constexpr size_t ResponseBlockSize = 3072;
#else
constexpr size_t ResponseBlockSize = 1024;
#endif
constexpr uint32_t TunnelTaskStackSize = 3072 + ResponseBlockSize;
constexpr uint32_t ResponseFlushMs = 20;
constexpr uint32_t RequestTimeoutMs = 10000;
constexpr uint32_t ConnectTimeoutMs = 15000;
constexpr time_t EarliestValidTime = 1704067200;  // 2024-01-01 UTC
constexpr auto SendTimeout = pdMS_TO_TICKS(2000);

struct Request {
  size_t size;
  char data[MaxRequest];
};

QueueHandle_t requests;
std::unique_ptr<Request> incoming;
size_t received;
std::atomic<bool> connected{false};
std::atomic<bool> disconnected{false};
#ifdef GREENHOUSE_RELAY_MAINTENANCE
std::atomic<bool> pauseRequested{false};
std::atomic<bool> tunnelActive{false};
#else
constexpr bool pauseRequested = false;
#endif
void onSocketEvent(void*, esp_event_base_t, int32_t event, void* data) {
  switch (event) {
    case WEBSOCKET_EVENT_CONNECTED:
      connected = true;
      Serial.println("Remote tunnel connected");
      return;
    case WEBSOCKET_EVENT_DISCONNECTED:
    case WEBSOCKET_EVENT_CLOSED:
    case WEBSOCKET_EVENT_ERROR:
      disconnected = true;
      return;
    case WEBSOCKET_EVENT_DATA:
      break;
    default:
      return;
  }

  const auto& frame = *static_cast<esp_websocket_event_data_t*>(data);
  // Control frames are handled by the ESP-IDF WebSocket client.
  if (frame.op_code >= 8) {
    return;
  }
  if (frame.payload_len <= 0 || frame.payload_len > MaxRequest ||
      frame.payload_offset < 0 || frame.data_len <= 0 ||
      frame.payload_offset > frame.payload_len ||
      frame.data_len > frame.payload_len - frame.payload_offset) {
    disconnected = true;
    return;
  }
  if (frame.payload_offset == 0) {
    if (frame.op_code != 2 || incoming) {
      disconnected = true;
      return;
    }
    incoming.reset(new (std::nothrow) Request);
    if (!incoming) {
      disconnected = true;
      return;
    }
    incoming->size = frame.payload_len;
    received = 0;
  }
  if (!incoming || received != static_cast<size_t>(frame.payload_offset) ||
      incoming->size != static_cast<size_t>(frame.payload_len)) {
    disconnected = true;
    return;
  }
  memcpy(incoming->data + received, frame.data_ptr, frame.data_len);
  received += frame.data_len;
  if (received == incoming->size) {
    auto* request = incoming.release();
    if (xQueueSend(requests, &request, 0) != pdTRUE) {
      delete request;
      disconnected = true;
    }
  }
}

bool forwardRequest(esp_websocket_client_handle_t socket, const Request& request) {
  WiFiClient http;
#ifdef GREENHOUSE_UNIT_C6L
  const IPAddress localServer(127, 0, 0, 1);
#else
  // lwIP loops traffic addressed to the ESP's own station IP back to its HTTP server.
  const IPAddress localServer = WiFi.localIP();
#endif
  if (!http.connect(localServer, 80, 2000)) {
#ifdef GREENHOUSE_UNIT_C6L
    Serial.println("Remote tunnel could not connect to the local HTTP server.");
#endif
    return false;
  }
  if (http.write(reinterpret_cast<const uint8_t*>(request.data), request.size) != request.size) {
#ifdef GREENHOUSE_UNIT_C6L
    Serial.println("Remote tunnel could not write the local HTTP request.");
#endif
    return false;
  }

  // Collect nearby HTTP writes so short chunk headers and trailers do not
  // each require a separate WebSocket send.
  char chunk[ResponseBlockSize];
  size_t used = 0;
  uint32_t chunkStartedAt = 0;
  const auto flush = [&] {
    if (!used) return true;
    if (esp_websocket_client_send_bin(socket, chunk, used, SendTimeout) != static_cast<int>(used)) {
      Serial.println("Remote tunnel could not send the HTTP response over WebSocket.");
      return false;
    }
    used = 0;
    return true;
  };
  const uint32_t started = millis();
  while (!pauseRequested && !disconnected && millis() - started < RequestTimeoutMs) {
    const int count = recv(http.fd(), chunk + used, sizeof(chunk) - used, MSG_DONTWAIT);
    if (count == 0) {
      return flush() && esp_websocket_client_send_text(socket, "end", 3, SendTimeout) == 3;
    }
    const uint32_t now = millis();
    if (count > 0) {
      if (!used) chunkStartedAt = now;
      used += count;
    } else if (errno != EAGAIN && errno != EWOULDBLOCK && errno != EINTR) {
      Serial.printf("Remote tunnel local HTTP read failed, errno %d.\r\n", errno);
      return false;
    }
    if ((used == sizeof(chunk) || (used && now - chunkStartedAt >= ResponseFlushMs)) && !flush()) {
      return false;
    }
    if (count < 0) vTaskDelay(pdMS_TO_TICKS(10));
  }
  if (!pauseRequested && !disconnected) Serial.println("Remote tunnel timed out reading the local HTTP response.");
  return false;
}

void runTunnel(void*) {
  const String authorization = String("Authorization: Bearer ") + Esp32TunnelToken + "\r\n";
  esp_websocket_client_config_t config{};
  config.uri = Esp32TunnelUrl;
  config.headers = authorization.c_str();
#ifdef GREENHOUSE_TUNNEL_CA_PEM
  config.cert_pem = GREENHOUSE_TUNNEL_CA_PEM;
#else
  config.cert_pem = TunnelRootCa;
#endif
  config.disable_auto_reconnect = true;
  config.ping_interval_sec = 20;
  config.pingpong_timeout_sec = 15;
#ifdef GREENHOUSE_RELAY_MAINTENANCE
  // The frame handler reassembles messages across socket buffers.
  config.buffer_size = 1024;
#else
  config.buffer_size = max<size_t>(2048, ResponseBlockSize);
#endif
  config.task_stack = 6144;

  uint32_t retryDelay = 2000;
  for (;;) {
    while (pauseRequested || WiFi.status() != WL_CONNECTED || time(nullptr) < EarliestValidTime) {
      vTaskDelay(pdMS_TO_TICKS(250));
    }
#ifdef GREENHOUSE_RELAY_MAINTENANCE
    // Publish before rechecking the pause request to close the startup race.
    tunnelActive = true;
    if (pauseRequested) {
      tunnelActive = false;
      continue;
    }
    Serial.printf("Relay TLS free heap: %u bytes, largest block: %u bytes.\r\n",
                  ESP.getFreeHeap(), heap_caps_get_largest_free_block(MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT));
#endif
    connected = false;
    disconnected = false;
    auto socket = esp_websocket_client_init(&config);
    if (socket) {
      if (esp_websocket_register_events(socket, WEBSOCKET_EVENT_ANY, onSocketEvent, nullptr) == ESP_OK &&
          esp_websocket_client_start(socket) == ESP_OK) {
        const uint32_t started = millis();
        while (!pauseRequested && !disconnected && WiFi.status() == WL_CONNECTED &&
               (connected || millis() - started < ConnectTimeoutMs)) {
          Request* raw = nullptr;
          if (xQueueReceive(requests, &raw, pdMS_TO_TICKS(250)) == pdTRUE) {
            std::unique_ptr<Request> request(raw);
            if (!forwardRequest(socket, *request)) {
              break;
            }
          }
        }
      }
      disconnected = true;
      esp_websocket_client_destroy(socket);
      incoming.reset();
      Request* stale = nullptr;
      while (xQueueReceive(requests, &stale, 0) == pdTRUE) {
        delete stale;
      }
    }
#ifdef GREENHOUSE_RELAY_MAINTENANCE
    tunnelActive = false;
    if (pauseRequested) {
      retryDelay = 2000;
      continue;
    }
#endif
    if (connected) {
      retryDelay = 2000;
    }
    Serial.printf("Remote tunnel disconnected, retrying in %lu ms\r\n", static_cast<unsigned long>(retryDelay));
    vTaskDelay(pdMS_TO_TICKS(retryDelay));
    retryDelay = min<uint32_t>(retryDelay * 2, 60000);
  }
}

}  // namespace

bool gh::remoteTunnelConnected() {
  return !pauseRequested && connected.load() && !disconnected.load() && WiFi.status() == WL_CONNECTED;
}

#if defined(GREENHOUSE_T190) && defined(GREENHOUSE_LORA_GATEWAY)
String gh::remoteDashboardOrigin() {
  const String tunnelUrl(Esp32TunnelUrl);
  if (!tunnelUrl.startsWith("wss://")) return String();
  const int endOfOrigin = tunnelUrl.indexOf('/', 6);
  return String("https://") + tunnelUrl.substring(6, endOfOrigin < 0 ? tunnelUrl.length() : endOfOrigin);
}
#endif

bool gh::trustedRemoteTunnelRequest(WebServer& web) {
  // Compare socket addresses, never HTTP headers supplied by the caller.
#ifdef GREENHOUSE_UNIT_C6L
  const IPAddress address(127, 0, 0, 1);
#else
  const auto address = WiFi.localIP();
#endif
  return remoteTunnelConnected() && web.client().localIP() == address &&
         web.client().remoteIP() == address;
}

#ifdef GREENHOUSE_RELAY_MAINTENANCE
bool gh::pauseRelayTunnel() {
  pauseRequested = true;
  const uint32_t started = millis();
  while (tunnelActive) {
    if (millis() - started >= 12000) {
      resumeRelayTunnel();
      return false;
    }
    vTaskDelay(pdMS_TO_TICKS(25));
  }
  return true;
}

void gh::resumeRelayTunnel() { pauseRequested = false; }
#endif

void gh::startRemoteTunnel() {
  if (!String(Esp32TunnelUrl).startsWith("wss://") || strlen(Esp32TunnelToken) != 64) {
    Serial.println("Remote tunnel requires a wss:// URL and a 64-character device token");
    return;
  }
  for (const char* ch = Esp32TunnelToken; *ch; ++ch) {
    if (!strchr("0123456789abcdef", *ch)) {
      Serial.println("Remote tunnel token must be lowercase hexadecimal");
      return;
    }
  }
  requests = xQueueCreate(1, sizeof(Request*));
  if (!requests ||
      xTaskCreate(runTunnel, "remote-tunnel", TunnelTaskStackSize, nullptr, 1, nullptr) != pdPASS) {
    if (requests) {
      vQueueDelete(requests);
    }
    Serial.println("Could not start remote tunnel");
    return;
  }
}
#else
void gh::startRemoteTunnel() {}
bool gh::remoteTunnelConnected() { return false; }
bool gh::trustedRemoteTunnelRequest(WebServer&) { return false; }
#if defined(GREENHOUSE_T190) && defined(GREENHOUSE_LORA_GATEWAY)
String gh::remoteDashboardOrigin() { return String(); }
#endif
#ifdef GREENHOUSE_RELAY_MAINTENANCE
bool gh::pauseRelayTunnel() { return true; }
void gh::resumeRelayTunnel() {}
#endif
#endif
