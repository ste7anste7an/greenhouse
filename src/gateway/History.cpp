#include "History.h"

#include <LittleFS.h>
#include <errno.h>
#include <esp_partition.h>
#include <unistd.h>

namespace {

constexpr char Label[] = "ghhistory";
constexpr char MountPath[] = "/littlefs";
constexpr char Older[] = "/previous.bin";
constexpr char Active[] = "/current.bin";
constexpr char OlderFile[] = "/littlefs/previous.bin";
constexpr char ActiveFile[] = "/littlefs/current.bin";
constexpr char ClearMarker[] = "/clear.pending";

bool removeIfPresent(const char* path) {
  return unlink(path) == 0 || errno == ENOENT;
}

bool partitionIsBlank() {
  const esp_partition_t* partition = esp_partition_find_first(
      ESP_PARTITION_TYPE_DATA, ESP_PARTITION_SUBTYPE_DATA_SPIFFS, Label);
  if (!partition) {
    return false;
  }
  uint32_t words[128];
  for (size_t offset = 0; offset < partition->size; offset += sizeof(words)) {
    if (esp_partition_read(partition, offset, words, sizeof(words)) != ESP_OK) {
      return false;
    }
    for (uint32_t word : words) {
      if (word != UINT32_MAX) {
        return false;
      }
    }
  }
  return true;
}

}  // namespace

bool History::begin() {
  readings_ = static_cast<Reading*>(ps_malloc(Capacity * sizeof(Reading)));
  if (!readings_) {
    readings_ = static_cast<Reading*>(malloc(Capacity * sizeof(Reading)));
  }
  if (!readings_) {
    return false;
  }

  if (!LittleFS.begin(false, MountPath, 4, Label) &&
      (!partitionIsBlank() || !LittleFS.begin(true, MountPath, 4, Label))) {
    return false;
  }

  mounted_ = true;
  if (LittleFS.exists(ClearMarker)) {
    return clear();
  }
  size_t olderRecords = 0;
  ready_ = load(Older, olderRecords) && load(Active, activeRecords_);
  writable_ = ready_;
  return ready_;
}

bool History::load(const char* path, size_t& records) {
  if (!LittleFS.exists(path)) {
    return true;
  }
  File file = LittleFS.open(path, FILE_READ);
  if (!file) {
    return false;
  }
  // Ignore a trailing partial record. The next append replaces it.
  records = file.size() / sizeof(Reading);
  if (records > Capacity) {
    return false;
  }
  for (size_t index = 0; index < records; ++index) {
    Reading reading;
    if (file.read(reinterpret_cast<uint8_t*>(&reading), sizeof(reading)) != sizeof(reading)) {
      return false;
    }
    cache(reading);
  }
  return true;
}

bool History::append(const Reading& reading) {
  if (!mounted_ || (!ready_ && (!LittleFS.exists(ClearMarker) || !clear()))) {
    return false;
  }
  writable_ = false;
  if (activeRecords_ == Capacity) {
    if ((LittleFS.exists(Older) && !LittleFS.remove(Older)) || !LittleFS.rename(Active, Older)) {
      return false;
    }
    activeRecords_ = 0;
  }

  FILE* file = fopen(ActiveFile, LittleFS.exists(Active) ? "r+b" : "w+b");
  if (!file) {
    return false;
  }
  const bool written = fseek(file, activeRecords_ * sizeof(Reading), SEEK_SET) == 0 &&
                       fwrite(&reading, sizeof(reading), 1, file) == 1 &&
                       fflush(file) == 0 && fsync(fileno(file)) == 0;
  const bool closed = fclose(file) == 0;
  if (written && closed) {
    ++activeRecords_;
    cache(reading);
    writable_ = true;
  }
  return writable_;
}

bool History::clear() {
  if (!mounted_) {
    return false;
  }
  if (!LittleFS.exists(ClearMarker)) {
    File marker = LittleFS.open(ClearMarker, FILE_WRITE);
    if (!marker) {
      return false;
    }
    // Keep an on-flash marker until both history files have been removed.
    marker.close();
    if (!LittleFS.exists(ClearMarker)) {
      return false;
    }
  }

  ready_ = false;
  writable_ = false;
  if (count_ != 0) {
    ++revision_;
  }
  first_ = count_ = activeRecords_ = 0;
  if (!removeIfPresent(OlderFile) || !removeIfPresent(ActiveFile) || !LittleFS.remove(ClearMarker)) {
    return false;
  }
  ready_ = true;
  writable_ = true;
  return true;
}

void History::cache(const Reading& reading) {
  ++revision_;
  if (count_ == Capacity) {
    readings_[first_] = reading;
    first_ = (first_ + 1) % Capacity;
  } else {
    readings_[(first_ + count_) % Capacity] = reading;
    ++count_;
  }
}

const Reading& History::at(size_t index) const {
  return readings_[(first_ + index) % Capacity];
}

const Reading* History::find(uint32_t nodeSession, uint16_t sequence) const {
  for (size_t index = count_; index != 0; --index) {
    const Reading& reading = at(index - 1);
    if (reading.nodeSession == nodeSession && reading.sequence == sequence) {
      return &reading;
    }
  }
  return nullptr;
}
