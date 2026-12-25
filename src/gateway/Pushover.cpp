#include "Pushover.h"

#include <esp_crt_bundle.h>
#include <esp_heap_caps.h>
#include <esp_http_client.h>

namespace {

String formEncode(const char* value) {
  String result;
  constexpr char Hex[] = "0123456789ABCDEF";
  for (const uint8_t* ch = reinterpret_cast<const uint8_t*>(value); *ch; ++ch) {
    if ((*ch >= 'A' && *ch <= 'Z') || (*ch >= 'a' && *ch <= 'z') ||
        (*ch >= '0' && *ch <= '9') || strchr("-._~", *ch)) {
      result += static_cast<char>(*ch);
    } else {
      result += '%';
      result += Hex[*ch >> 4];
      result += Hex[*ch & 15];
    }
  }
  return result;
}

int post(const PushJob& job) {
  esp_http_client_config_t config{};
  config.url = "https://api.pushover.net/1/messages.json";
  config.method = HTTP_METHOD_POST;
  config.timeout_ms = 8000;
  config.disable_auto_redirect = true;
  config.crt_bundle_attach = esp_crt_bundle_attach;
  esp_http_client_handle_t client = esp_http_client_init(&config);
  if (!client) {
    return -1;
  }

  String form = String("token=") + formEncode(job.token) + "&user=" + formEncode(job.user) +
                "&title=Greenhouse&message=" + formEncode(job.message);
  const esp_err_t header = esp_http_client_set_header(
      client, "Content-Type", "application/x-www-form-urlencoded");
  const esp_err_t body = esp_http_client_set_post_field(client, form.c_str(), form.length());
  const unsigned freeHeap = heap_caps_get_free_size(MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT);
  const unsigned largestBlock = heap_caps_get_largest_free_block(MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT);
  esp_err_t result = header != ESP_OK ? header : body;
  if (result == ESP_OK) {
    result = esp_http_client_perform(client);
  }
  const int status = result == ESP_OK ? esp_http_client_get_status_code(client) : -1;
  esp_http_client_cleanup(client);
  if (result == ESP_OK) {
    Serial.printf("Pushover HTTP %d\n", status);
  } else {
    Serial.printf("Pushover HTTPS: %s (%u bytes free before request, largest block %u)\n",
                  esp_err_to_name(result), freeHeap, largestBlock);
  }
  return status;
}

}  // namespace

bool Pushover::begin() {
  jobs_ = xQueueCreate(1, sizeof(PushJob));
  results_ = xQueueCreate(1, sizeof(PushResult));
  if (ready() && xTaskCreate(worker, "pushover", 8192, this, 1, nullptr) == pdPASS) {
    return true;
  }
  if (jobs_) {
    vQueueDelete(jobs_);
    jobs_ = nullptr;
  }
  if (results_) {
    vQueueDelete(results_);
    results_ = nullptr;
  }
  return false;
}

bool Pushover::send(const PushJob& job) {
  return ready() && xQueueSend(jobs_, &job, 0) == pdTRUE;
}

bool Pushover::poll(PushResult& result) {
  return ready() && xQueueReceive(results_, &result, 0) == pdTRUE;
}

void Pushover::worker(void* instance) {
  auto& push = *static_cast<Pushover*>(instance);
  PushJob job;
  for (;;) {
    if (xQueueReceive(push.jobs_, &job, portMAX_DELAY) == pdTRUE) {
      const PushResult result{job.configVersion, post(job), job.kind, job.active};
      xQueueSend(push.results_, &result, portMAX_DELAY);
    }
  }
}
