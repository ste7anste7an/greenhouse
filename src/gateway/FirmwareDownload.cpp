#ifdef GREENHOUSE_FIRMWARE_PULL

#include "FirmwareUpdate.h"
#include "GreenhouseWeb.h"
#include "RelayMaintenance.h"
#ifdef GREENHOUSE_RELAY_MAINTENANCE
#include "RemoteTunnel.h"
#endif
#include "TunnelTrust.h"

#include <WiFi.h>
#include <atomic>
#include <cJSON.h>
#include <esp_http_client.h>
#include <esp_ota_ops.h>
#include <mbedtls/base64.h>
#include <mbedtls/platform_util.h>
#include <mbedtls/sha256.h>
#include <mbedtls/version.h>
#include <memory>
#include <new>

#if defined(GREENHOUSE_RELAY_MAINTENANCE) || defined(GREENHOUSE_T190)
#define GREENHOUSE_DEVICE_FIRMWARE_CATALOG
#endif

namespace {

#if defined(GREENHOUSE_UNIT_C6L)
#define GREENHOUSE_DOWNLOAD_SOURCE "https://firmware.ste7an.nl/greenhouse/c6l-relay/"
constexpr char CatalogTarget[] = "m5stack-unit-c6l-ble-relay";
#elif defined(GREENHOUSE_T190_RELAY)
#define GREENHOUSE_DOWNLOAD_SOURCE "https://firmware.ste7an.nl/greenhouse/t190-relay/"
constexpr char CatalogTarget[] = "heltec-t190-ble-relay";
#elif defined(GREENHOUSE_T190) && defined(GREENHOUSE_LORA_GATEWAY)
#define GREENHOUSE_DOWNLOAD_SOURCE "https://firmware.ste7an.nl/greenhouse/t190-gateway/"
constexpr char CatalogTarget[] = "heltec-t190-wifi-gateway";
#elif defined(GREENHOUSE_RELAY_MAINTENANCE)
#define GREENHOUSE_DOWNLOAD_SOURCE "https://firmware.ste7an.nl/greenhouse/relay/"
constexpr char CatalogTarget[] = "ttgo-lora-relay-ota";
#else
#define GREENHOUSE_DOWNLOAD_SOURCE "https://firmware.ste7an.nl/greenhouse/"
constexpr char CatalogTarget[] = "ttgo-lora-gateway-ota";
#endif
constexpr char Source[] = GREENHOUSE_DOWNLOAD_SOURCE;
constexpr char PagePath[] = "/firmware/online";
constexpr size_t MaxCatalogSize = 4096;

#if MBEDTLS_VERSION_MAJOR >= 3
constexpr auto shaStart = mbedtls_sha256_starts;
constexpr auto shaUpdate = mbedtls_sha256_update;
constexpr auto shaFinish = mbedtls_sha256_finish;
#else
constexpr auto shaStart = mbedtls_sha256_starts_ret;
constexpr auto shaUpdate = mbedtls_sha256_update_ret;
constexpr auto shaFinish = mbedtls_sha256_finish_ret;
#endif

struct Download {
  String filename;
  char username[65]{};
  char password[129]{};
#ifdef GREENHOUSE_DEVICE_FIRMWARE_CATALOG
  bool listOnly = false;
#endif
#ifdef GREENHOUSE_RELAY_MAINTENANCE
  bool localRequest = false;
#endif

  ~Download() {
    mbedtls_platform_zeroize(password, sizeof(password));
  }
};

struct Release {
  size_t size;
  char sha256[65];
};

std::atomic<const char*> statusText{"Choose a firmware file from the protected catalog."};
using Phase = gh::FirmwareDownloadPhase;
std::atomic<uint32_t> progressState{0};
using Json = std::unique_ptr<cJSON, decltype(&cJSON_Delete)>;

#ifdef GREENHOUSE_DEVICE_FIRMWARE_CATALOG
SemaphoreHandle_t catalogLock;
uint32_t catalogRequest;
bool catalogPending;
char* catalogChoices;
const char* catalogError;
#endif

void setProgress(Phase phase, uint8_t percent = 0) {
  progressState.store((static_cast<uint32_t>(phase) << 8) | percent);
}

const char* phaseName(Phase phase) {
  switch (phase) {
    case Phase::Idle: return "idle";
    case Phase::Queued: return "queued";
    case Phase::Catalog: return "catalog";
    case Phase::Downloading: return "downloading";
    case Phase::Verifying: return "verifying";
    case Phase::Restarting: return "restarting";
    case Phase::Failed: return "failed";
  }
  return "idle";
}

bool validFilename(const String& name) {
  return name.length() > 4 && name.length() <= 48 && name[0] != '.' && name.endsWith(".bin") &&
         name.indexOf("..") < 0 && strspn(name.c_str(),
           "abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789-_.") == name.length();
}

class HttpDownload {
 public:
  HttpDownload(const String& url, const Download* job = nullptr) {
    esp_http_client_config_t config{};
    config.url = url.c_str();
    config.cert_pem = TunnelRootCa;
    config.timeout_ms = 10000;
    config.disable_auto_redirect = true;
    config.buffer_size = 2048;
    handle_ = esp_http_client_init(&config);
    if (!handle_) return;

    if (job) {
      // Supply Basic authentication to the streaming HTTP API.
      String credentials = String(job->username) + ":" + job->password;
      unsigned char encoded[272]{};
      size_t size = 0;
      const int result = mbedtls_base64_encode(encoded, sizeof(encoded), &size,
          reinterpret_cast<const unsigned char*>(credentials.c_str()), credentials.length());
      mbedtls_platform_zeroize(&credentials[0], credentials.length());
      if (result != 0) return;
      String authorization = String("Basic ") + reinterpret_cast<char*>(encoded);
      mbedtls_platform_zeroize(encoded, sizeof(encoded));
      const auto setHeader = esp_http_client_set_header(handle_, "Authorization", authorization.c_str());
      mbedtls_platform_zeroize(&authorization[0], authorization.length());
      if (setHeader != ESP_OK) return;
    }
    if (esp_http_client_open(handle_, 0) != ESP_OK) return;
    length = esp_http_client_fetch_headers(handle_);
    status = esp_http_client_get_status_code(handle_);
  }

  ~HttpDownload() {
    if (handle_) esp_http_client_cleanup(handle_);
  }

  int read(char* buffer, size_t size) {
    return esp_http_client_read(handle_, buffer, size);
  }

  bool complete() const {
    return handle_ && esp_http_client_is_complete_data_received(handle_);
  }

  int status = 0;
  int length = -1;

 private:
  esp_http_client_handle_t handle_ = nullptr;
};

const char* downloadError(int status) {
  if (status == 401 || status == 403) return "The firmware server rejected the download credentials.";
  if (status == 404) return "The firmware server could not find the requested file.";
  return "Could not open the firmware server over HTTPS.";
}

const char* fetchManifest(const Download& job, Json& doc) {
  const String url = String(Source) + "index.json";
  {
    // Refuse to treat success from an accidentally public catalog as password validation.
    HttpDownload challenge(url);
    if (challenge.status == 200) return "The firmware catalog must require a password.";
    if (challenge.status == 0) return "Could not connect to the firmware server over HTTPS.";
    if (challenge.status != 401) return "Could not check the protected firmware catalog.";
  }
  HttpDownload http(url, &job);
  if (http.status != 200) return downloadError(http.status);
  if (http.length <= 0 || http.length > MaxCatalogSize) return "Invalid firmware catalog size.";
  auto bytes = std::unique_ptr<char[]>(new (std::nothrow) char[http.length + 1]);
  if (!bytes) return "Insufficient memory for the firmware catalog.";
  int used = 0;
  while (used < http.length) {
    const int count = http.read(bytes.get() + used, http.length - used);
    if (count <= 0) return "The firmware catalog transfer was interrupted.";
    used += count;
  }
  bytes[used] = 0;
  if (!http.complete()) return "The firmware catalog transfer was interrupted.";
  doc.reset(cJSON_ParseWithOpts(bytes.get(), nullptr, true));
  if (!doc) return "Invalid firmware catalog JSON.";
  const cJSON* schema = cJSON_GetObjectItemCaseSensitive(doc.get(), "schema");
  const cJSON* target = cJSON_GetObjectItemCaseSensitive(doc.get(), "target");
  const cJSON* releases = cJSON_GetObjectItemCaseSensitive(doc.get(), "releases");
  if (!cJSON_IsNumber(schema) || schema->valuedouble != 1 || !cJSON_IsString(target) ||
      strcmp(target->valuestring, CatalogTarget) != 0 || !cJSON_IsArray(releases)) {
    return "The firmware catalog is for a different gateway or format.";
  }
  return nullptr;
}

bool validRelease(const cJSON* item, size_t maxImageSize) {
  const cJSON* size = cJSON_GetObjectItemCaseSensitive(item, "size_bytes");
  const cJSON* digest = cJSON_GetObjectItemCaseSensitive(item, "sha256");
  return cJSON_IsNumber(size) && size->valuedouble > 0 && size->valuedouble <= maxImageSize &&
         size->valuedouble == size->valueint && cJSON_IsString(digest) &&
         strlen(digest->valuestring) == 64 && strspn(digest->valuestring, "0123456789abcdef") == 64;
}

const char* readManifest(const Download& job, size_t maxImageSize, Release& release) {
  Json doc(nullptr, cJSON_Delete);
  if (const char* error = fetchManifest(job, doc)) return error;
  const cJSON* item = nullptr;
  cJSON_ArrayForEach(item, cJSON_GetObjectItemCaseSensitive(doc.get(), "releases")) {
    const cJSON* filename = cJSON_GetObjectItemCaseSensitive(item, "file");
    if (!cJSON_IsString(filename) || job.filename != filename->valuestring) continue;
    if (!validRelease(item, maxImageSize)) {
      return "The catalog entry has an invalid image size or checksum.";
    }
    release.size = cJSON_GetObjectItemCaseSensitive(item, "size_bytes")->valueint;
    strlcpy(release.sha256, cJSON_GetObjectItemCaseSensitive(item, "sha256")->valuestring, sizeof(release.sha256));
    return nullptr;
  }
  return "That firmware filename is not in the protected catalog.";
}

#ifdef GREENHOUSE_DEVICE_FIRMWARE_CATALOG
const char* loadChoices(const Download& job, size_t maxImageSize, char*& choices) {
  Json doc(nullptr, cJSON_Delete);
  if (const char* error = fetchManifest(job, doc)) return error;
  Json options(cJSON_CreateArray(), cJSON_Delete);
  if (!options) return "Not enough memory to list firmware.";
  const cJSON* item = nullptr;
  cJSON_ArrayForEach(item, cJSON_GetObjectItemCaseSensitive(doc.get(), "releases")) {
    if (!validRelease(item, maxImageSize)) continue;
    const cJSON* file = cJSON_GetObjectItemCaseSensitive(item, "file");
    const cJSON* version = cJSON_GetObjectItemCaseSensitive(item, "version");
    if (!cJSON_IsString(file) || !validFilename(file->valuestring) || !cJSON_IsString(version) ||
        !*version->valuestring || strlen(version->valuestring) > 24) continue;
    auto* entry = cJSON_CreateObject();
    if (!entry || !cJSON_AddItemToArray(options.get(), entry)) {
      cJSON_Delete(entry);
      return "Not enough memory to list firmware.";
    }
    if (!cJSON_AddStringToObject(entry, "file", file->valuestring) ||
        !cJSON_AddStringToObject(entry, "version", version->valuestring)) return "Not enough memory to list firmware.";
  }
  if (!cJSON_GetArraySize(options.get())) return "The catalog contains no compatible firmware.";
  choices = cJSON_PrintUnformatted(options.get());
  return choices ? nullptr : "Not enough memory to list firmware.";
}

void finishCatalog(char* choices, const char* error) {
  xSemaphoreTake(catalogLock, portMAX_DELAY);
  catalogChoices = choices;
  catalogError = error;
  catalogPending = false;
  xSemaphoreGive(catalogLock);
}

void showCatalogResult(WebServer& web, const String& requested) {
  String choices;
  const char* error = nullptr;
  int status = 200;
  if (!catalogLock) {
    web.send(503, "text/plain", "Firmware list unavailable.");
    return;
  }
  xSemaphoreTake(catalogLock, portMAX_DELAY);
  if (!catalogRequest || requested != String(catalogRequest)) {
    status = 404;
    error = "Load the firmware list again.";
  } else if (catalogPending) {
    status = 202;
  } else if (catalogError) {
    status = 502;
    error = catalogError;
  } else {
    choices = catalogChoices;
    if (!choices.length()) {
      status = 503;
      error = "Firmware list unavailable.";
    }
  }
  xSemaphoreGive(catalogLock);
  if (status == 200) web.send(200, "application/json", choices);
  else web.send(status, "text/plain", error ? error : "");
}
#endif

const char* writeFirmware(const Download& job, const esp_partition_t* partition, const Release& release) {
  HttpDownload http(String(Source) + job.filename, &job);
  if (http.status != 200) return downloadError(http.status);
  if (http.length != static_cast<int>(release.size)) return "The firmware size differs from the catalog.";

  esp_ota_handle_t ota = 0;
  if (esp_ota_begin(partition, OTA_WITH_SEQUENTIAL_WRITES, &ota) != ESP_OK) {
    return "Could not open the inactive OTA slot.";
  }
  mbedtls_sha256_context sha;
  mbedtls_sha256_init(&sha);
  bool ok = shaStart(&sha, 0) == 0;
  unsigned char digest[32]{};
  size_t received = 0;
  char buffer[2048];
  setProgress(Phase::Downloading);
  while (ok && received < release.size) {
    const int count = http.read(buffer, min(sizeof(buffer), release.size - received));
    if (count <= 0 || shaUpdate(&sha, reinterpret_cast<const unsigned char*>(buffer), count) != 0 ||
        esp_ota_write(ota, buffer, count) != ESP_OK) {
      ok = false;
      break;
    }
    received += count;
    setProgress(Phase::Downloading, received * 100 / release.size);
  }
  if (ok) {
    statusText = "Verifying the firmware image.";
    setProgress(Phase::Verifying, 100);
  }
  ok = ok && http.complete() && shaFinish(&sha, digest) == 0;
  mbedtls_sha256_free(&sha);

  char digestHex[65]{};
  for (size_t i = 0; i < sizeof(digest); ++i) {
    snprintf(digestHex + 2 * i, 3, "%02x", static_cast<unsigned>(digest[i]));
  }
  if (!ok || strcmp(digestHex, release.sha256) != 0) {
    esp_ota_abort(ota);
    return ok ? "The firmware SHA-256 differs from the catalog." :
                "The firmware download or flash write was interrupted.";
  }
  if (esp_ota_end(ota) != ESP_OK) return "The ESP32 rejected the firmware image.";
  if (!gh::stageFirmwareUpdatePassword(partition->address, job.password)) {
    return "Could not save the shared OTA password. The installed firmware was kept.";
  }
  if (esp_ota_set_boot_partition(partition) != ESP_OK) {
    gh::discardStagedFirmwareUpdatePassword();
    return "The ESP32 could not select the firmware for boot.";
  }
  return nullptr;
}

void downloadTask(void* context) {
  std::unique_ptr<Download> job(static_cast<Download*>(context));
  const auto* partition = esp_ota_get_next_update_partition(nullptr);
  const char* error = partition ? nullptr : "No inactive OTA slot is available.";
#ifdef GREENHOUSE_RELAY_MAINTENANCE
  bool tunnelPaused = false;
  if (!error && job->localRequest) {
    tunnelPaused = gh::pauseRelayTunnel();
    if (!tunnelPaused) error = "Could not release the remote tunnel for the firmware request. Try again.";
  }
#endif
#ifdef GREENHOUSE_DEVICE_FIRMWARE_CATALOG
  if (job->listOnly) {
    char* choices = nullptr;
    if (!error) error = loadChoices(*job, partition->size, choices);
    job.reset();
#ifdef GREENHOUSE_RELAY_MAINTENANCE
    if (tunnelPaused) gh::resumeRelayTunnel();
#endif
    finishCatalog(choices, error);
    gh::releaseFirmwareWriter();
    vTaskDelete(nullptr);
    return;
  }
#endif
  if (!error) {
    Release release{};
    statusText = "Checking the firmware catalog.";
    setProgress(Phase::Catalog);
    error = readManifest(*job, partition->size, release);
    if (!error) {
      statusText = "Downloading the firmware.";
      error = writeFirmware(*job, partition, release);
    }
  }

  job.reset();
#ifdef GREENHOUSE_RELAY_MAINTENANCE
  if (tunnelPaused) gh::resumeRelayTunnel();
#endif
  if (!error) {
    statusText = "Firmware verified. Restarting the gateway.";
    setProgress(Phase::Restarting, 100);
    Serial.println("Online firmware verified; restarting into the downloaded image.");
    vTaskDelay(pdMS_TO_TICKS(1600));
#ifdef GREENHOUSE_RELAY_MAINTENANCE
    gh::prepareRelayMaintenanceRestart();
#endif
    ESP.restart();
  }

  statusText = error;
  setProgress(Phase::Failed);
  Serial.printf("Online firmware update: %s\r\n", error);
  gh::releaseFirmwareWriter();
  vTaskDelete(nullptr);
}

void showStatus(WebServer& web) {
  auto progress = gh::firmwareDownloadProgress();
  std::unique_ptr<cJSON, decltype(&cJSON_Delete)> json(cJSON_CreateObject(), cJSON_Delete);
  if (!json ||
      !cJSON_AddStringToObject(json.get(), "phase", phaseName(progress.phase)) ||
      !cJSON_AddNumberToObject(json.get(), "percent", progress.percent) ||
      !cJSON_AddStringToObject(json.get(), "message", statusText.load()) ||
      !cJSON_AddStringToObject(json.get(), "version", GREENHOUSE_WIFI_GATEWAY_VERSION)) {
    web.send(503, "text/plain", "Update status unavailable.");
    return;
  }
  char output[300]{};
  if (!cJSON_PrintPreallocated(json.get(), output, sizeof(output), false)) {
    web.send(503, "text/plain", "Update status unavailable.");
    return;
  }
  web.sendHeader("Cache-Control", "no-store");
  web.send(200, "application/json", output);
}

void showPage(WebServer& web, const String& csrf) {
  gh::HtmlResponse page(web, 10000);
  page.sendContent_P(gh::PageStart);
  page.sendContent_P(PSTR("Greenhouse online firmware"));
  page.sendContent_P(gh::PageStyleAndBody);
#ifdef GREENHOUSE_RELAY_MAINTENANCE
  page.sendContent_P(PSTR("<header><nav><strong>Greenhouse relay</strong>"
                        "<a href='../'>Dashboard</a></nav></header>"));
#else
  page.sendContent_P(PSTR("<header><nav><strong>Greenhouse</strong>"
                        "<a href='../settings'>Settings</a></nav></header>"));
#endif
  page.sendContent_P(PSTR(
      "<main><h1>Online firmware update</h1><section>"
      "<p id='version' class='muted'></p>"));
#ifdef GREENHOUSE_UNIT_C6L
  if (gh::firmwareUploadOnLan(web)) {
    page.sendContent_P(PSTR("<p><a href='/firmware'>Upload a local firmware file</a></p>"));
  }
#endif
  page.sendContent_P(PSTR(
      "<p><a href='" GREENHOUSE_DOWNLOAD_SOURCE "index.html' target='_blank' rel='noopener'>"
      "List available firmware</a></p><p id='status' role='status'>"));
  const char* message = statusText.load();
  page.sendContent(message, strlen(message));
  page.sendContent_P(PSTR(
      "</p><progress id='progress' max='100' aria-label='Firmware download' hidden></progress>"
      "<form method='post'><input type='hidden' name='csrf' value='"));
  page.sendContent(csrf);
  page.sendContent_P(PSTR(R"HTML('>
<label id='firmware-label' for='firmware-filename'>Firmware</label>
<select id='firmware' name='file' required hidden disabled><option value=''>Choose firmware</option></select>
<input id='firmware-filename' name='file' placeholder='firmware.bin' maxlength='48' required>
<label for='download-user'>Download username</label>
<input id='download-user' name='user' value='greenhouse-update' maxlength='64' required>
<label for='firmware-password'>Firmware password</label>
<input id='firmware-password' name='password' type='password' maxlength='128' required>
<p class='muted'>After a successful update, use this same password for local OTA.</p>
)HTML"));
#ifdef GREENHOUSE_DEVICE_FIRMWARE_CATALOG
  page.sendContent_P(PSTR("<button type='button' id='load-firmware-list'>Load firmware list</button>"
                        "<p id='catalog-status' class='muted' role='status'></p>"));
#endif
  page.sendContent_P(PSTR(R"HTML(
<button id='install'>Download and install</button></form></section></main>
<script>
const statusLine = document.getElementById('status');
const progressBar = document.getElementById('progress');
const install = document.getElementById('install');
const version = document.getElementById('version');
const firmware = document.getElementById('firmware');
const filename = document.getElementById('firmware-filename');
const loadList = document.getElementById('load-firmware-list');
let loadingList = false;
function showFirmwareChoices(releases) {
  if (!Array.isArray(releases) || !releases.length) return false;
  const selected = firmware.disabled ? filename.value : firmware.value;
  firmware.replaceChildren(new Option('Choose firmware', ''));
  for (const release of releases) {
    firmware.append(new Option(release.version + ' (' + release.file + ')', release.file));
  }
  if (selected && Array.from(firmware.options).some(option => option.value === selected)) firmware.value = selected;
  else if (releases.length === 1) firmware.selectedIndex = 1;
  document.getElementById('firmware-label').htmlFor = 'firmware';
  filename.disabled = true;
  filename.hidden = true;
  firmware.disabled = false;
  firmware.hidden = false;
  return true;
}
async function loadFirmwareChoices() {
  try {
    const response = await fetch(window.location.pathname + '/catalog', {cache: 'no-store'});
    if (response.ok && showFirmwareChoices(await response.json())) return;
  } catch {}
  const hint = document.getElementById('catalog-status');
  if (hint && !loadingList && firmware.disabled) {
    hint.textContent = 'Enter the firmware password, then click Load firmware list.';
  }
}
let activePhase;
let versionBeforeUpdate;
let completion;
)HTML"));
#ifdef GREENHOUSE_DEVICE_FIRMWARE_CATALOG
  page.sendContent_P(PSTR(R"HTML(
loadList.onclick = async () => {
  if (loadingList || activePhase) return;
  const user = document.getElementById('download-user');
  const password = document.getElementById('firmware-password');
  const catalogStatus = document.getElementById('catalog-status');
  if (!user.reportValidity() || !password.reportValidity()) return;
  const csrf = document.querySelector('input[name=csrf]').value;
  const post = args => fetch(window.location.pathname, {
    method: 'POST', cache: 'no-store', body: new URLSearchParams({csrf, ...args})
  });
  loadingList = loadList.disabled = install.disabled = true;
  catalogStatus.textContent = 'Loading firmware list…';
  try {
    let response = await post({catalog: 'load', user: user.value, password: password.value});
    if (response.status !== 202) throw new Error(await response.text());
    const request = await response.text();
    const deadline = Date.now() + 45000;
    do {
      await new Promise(resolve => setTimeout(resolve, 1200));
      response = await post({catalog: request});
      if (response.status === 202) continue;
      if (!response.ok) throw new Error(await response.text());
      if (!showFirmwareChoices(await response.json())) throw new Error('No compatible firmware is available.');
      catalogStatus.textContent = firmware.value ? 'Firmware list loaded.' : 'Choose a firmware version above.';
      return;
    } while (Date.now() < deadline);
    throw new Error('The firmware server did not respond in time.');
  } catch (error) {
    catalogStatus.textContent = error.message || 'The firmware list could not be loaded.';
  } finally {
    loadingList = false;
    loadList.disabled = install.disabled = Boolean(activePhase);
  }
};
)HTML"));
#endif
  page.sendContent_P(PSTR(R"HTML(
async function refreshProgress() {
  try {
    const response = await fetch(window.location.pathname + '/status', {cache: 'no-store'});
    if (!response.ok) throw new Error();
    const update = await response.json();
    const active = !['idle', 'failed'].includes(update.phase);
    const determinate = ['downloading', 'verifying', 'restarting'].includes(update.phase);
    if (active && !activePhase) {
      versionBeforeUpdate = update.version;
      completion = undefined;
    }
    if (update.phase === 'idle' && activePhase) {
      completion = update.version !== versionBeforeUpdate
        ? 'Update complete. Running ' + update.version + '.'
        : 'Gateway back online. Running ' + update.version + '.';
    }
    statusLine.textContent = update.phase === 'idle' && completion ? completion :
      update.message + (update.phase === 'downloading' ? ' ' + update.percent + '%' : '');
    activePhase = active ? update.phase : undefined;
    version.textContent = 'Running ' + update.version;
    install.disabled = active || loadingList;
    if (loadList) loadList.disabled = active || loadingList;
    progressBar.hidden = !active;
    if (determinate) progressBar.value = update.percent;
    else progressBar.removeAttribute('value');
  } catch {
    statusLine.textContent = activePhase
      ? 'Waiting for the gateway to reconnect…'
      : 'Update status temporarily unavailable.';
  } finally {
    setTimeout(refreshProgress, 1000);
  }
}
document.querySelector('form').addEventListener('submit', () => { install.disabled = true; });
loadFirmwareChoices();
refreshProgress();
</script></body></html>
)HTML"));
  page.finish();
}

void queueDownload(WebServer& web, const String& csrf) {
  web.sendHeader("Cache-Control", "no-store");
  if (web.arg("csrf") != csrf) {
    web.send(403, "text/plain", "Reopen the firmware update page and retry.");
    return;
  }
#ifdef GREENHOUSE_DEVICE_FIRMWARE_CATALOG
  const String catalog = web.arg("catalog");
  const bool listOnly = catalog == "load";
  if (catalog.length() && !listOnly) {
    showCatalogResult(web, catalog);
    return;
  }
  if (listOnly && !catalogLock) {
    web.send(503, "text/plain", "Firmware list unavailable.");
    return;
  }
#else
  constexpr bool listOnly = false;
#endif
  if (WiFi.status() != WL_CONNECTED) {
    web.send(503, "text/plain", "The gateway needs Wi-Fi to download firmware.");
    return;
  }
  const String filename = web.arg("file");
  const String username = web.arg("user");
  String password = web.arg("password");
  const bool valid = (listOnly || validFilename(filename)) && username.length() && username.length() <= 64 &&
      username.indexOf(':') < 0 && password.length() && password.length() <= 128 &&
      strlen(username.c_str()) == username.length() && strlen(password.c_str()) == password.length();
  auto job = std::unique_ptr<Download>(valid ? new (std::nothrow) Download : nullptr);
  if (job) {
    job->filename = filename;
#ifdef GREENHOUSE_DEVICE_FIRMWARE_CATALOG
    job->listOnly = listOnly;
#endif
#ifdef GREENHOUSE_RELAY_MAINTENANCE
    const IPAddress peer = web.client().remoteIP();
    job->localRequest = peer != WiFi.localIP() && peer != IPAddress(127, 0, 0, 1);
#endif
    strlcpy(job->username, username.c_str(), sizeof(job->username));
    strlcpy(job->password, password.c_str(), sizeof(job->password));
  }
  if (password.length()) mbedtls_platform_zeroize(&password[0], password.length());
  if (!job) {
    web.send(valid ? 503 : 400, "text/plain", "Check the firmware filename and download credentials.");
    return;
  }
  if (!gh::claimFirmwareWriter()) {
    web.send(409, "text/plain", "A firmware operation is already in progress.");
    return;
  }
#ifdef GREENHOUSE_DEVICE_FIRMWARE_CATALOG
  uint32_t request = 0;
  if (listOnly) {
    request = esp_random();
    if (!request) request = 1;
    xSemaphoreTake(catalogLock, portMAX_DELAY);
    cJSON_free(catalogChoices);
    catalogChoices = nullptr;
    catalogError = nullptr;
    catalogRequest = request;
    catalogPending = true;
    xSemaphoreGive(catalogLock);
  }
#endif
  if (!listOnly) {
    statusText = "Update queued.";
    setProgress(Phase::Queued);
  }
  Download* pending = job.release();
  if (xTaskCreate(downloadTask, "firmware-pull", 8192, pending, 1, nullptr) != pdPASS) {
    delete pending;
#ifdef GREENHOUSE_DEVICE_FIRMWARE_CATALOG
    if (listOnly) {
      finishCatalog(nullptr, "Not enough memory to load the firmware list.");
      gh::releaseFirmwareWriter();
      web.send(503, "text/plain", "Not enough memory to load the firmware list.");
      return;
    }
#endif
    statusText = "Not enough memory to start the update.";
    setProgress(Phase::Failed);
    gh::releaseFirmwareWriter();
    web.send(503, "text/plain", statusText.load());
    return;
  }
#ifdef GREENHOUSE_DEVICE_FIRMWARE_CATALOG
  if (listOnly) {
    web.send(202, "text/plain", String(request));
    return;
  }
#endif
  web.sendHeader("Location", PagePath);
  web.send(303);
}

}  // namespace

gh::FirmwareDownloadProgress gh::firmwareDownloadProgress() {
  const uint32_t value = progressState.load();
  return {static_cast<Phase>(value >> 8), static_cast<uint8_t>(value & 0xff)};
}

void gh::registerFirmwareDownload(WebServer& web, const String& csrf) {
#ifdef GREENHOUSE_DEVICE_FIRMWARE_CATALOG
  catalogLock = xSemaphoreCreateMutex();
#endif
#if defined(GREENHOUSE_LORA_GATEWAY) || defined(GREENHOUSE_RELAY_MAINTENANCE)
  web.on(PagePath, HTTP_GET, [&web, &csrf] { if (authorizeGatewayWeb(web)) showPage(web, csrf); });
  web.on(PagePath, HTTP_POST, [&web, &csrf] { if (authorizeGatewayWeb(web, &csrf)) queueDownload(web, csrf); });
  web.on("/firmware/online/status", HTTP_GET, [&web] { if (authorizeGatewayWeb(web)) showStatus(web); });
#else
  web.on(PagePath, HTTP_GET, [&web, &csrf] { showPage(web, csrf); });
  web.on(PagePath, HTTP_POST, [&web, &csrf] { queueDownload(web, csrf); });
  web.on("/firmware/online/status", HTTP_GET, [&web] { showStatus(web); });
#endif
}

#endif
