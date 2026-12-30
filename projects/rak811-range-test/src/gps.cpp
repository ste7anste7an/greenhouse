#include <Arduino.h>
#include <M5Unified.h>
#include <SD.h>
#include <SPI.h>
#include <TinyGPS++.h>
#include "CoverageGps.h"

namespace {

constexpr int GpsRxPin = 36;  // Port B white: GPS TX -> Core2 RX
constexpr int GpsTxPin = 26;  // Port B yellow: Core2 TX -> GPS RX
constexpr uint32_t GpsBaud = 9600;
constexpr uint32_t DataTimeoutMs = 3000;
constexpr double NominalRangeErrorMeters = 5.0;
// Request GSV every fix cycle. The empty CAS03 fields keep their current settings.
constexpr const char* GsvRequests[] = {
    "$PCAS03,,,,1,,,,,,,,,,,,,,*33", "$PCAS03,,,,1,,,,*33",
};

struct Fix {
  double latitude;
  double longitude;
  uint32_t receivedAt;
  char utc[26];
};

struct SignalSample {
  uint32_t receivedAt;
  int8_t peak = -1;
};

HardwareSerial gpsPort(1);
TinyGPSPlus gps;
Fix latest{};
bool haveFix;
bool haveNmea;
uint32_t lastSentenceAt;
char nmea[96];
size_t nmeaLength;
bool capturingNmea;
bool haveGsv;
uint32_t lastGsvRequestAt;
size_t nextGsvRequest;
// At 9600 baud, 128 GSV messages with satellite data cover the freshness window.
SignalSample recentSignals[128]{};
size_t nextSignal;

#ifndef GREENHOUSE_GPS_COVERAGE
constexpr int SdChipSelect = 4;
constexpr uint32_t LogIntervalMs = 1000;
constexpr char CsvHeader[] = "utc,uptime_ms,latitude_deg,longitude_deg,satellites,cn0_peak_dbhz\r\n";
M5Canvas screen(&M5.Display);
bool screenBuffered;
File logFile;
char logPath[16];
const char* logStatus = "USB only | No SD card";
bool pendingFix;
bool haveData;
uint32_t lastByteAt;
uint32_t lastLogAt;
uint32_t lastDrawAt;
uint32_t loggedRows;
bool pendingSignal;

void openSdLog() {
  // The Core2 microSD socket shares the display's SPI bus.
  SPI.begin(18, 38, 23, SdChipSelect);
  if (!SD.begin(SdChipSelect, SPI, 10000000)) return;

  logStatus = "USB only | SD open failed";
  for (unsigned index = 1; index <= 9999; ++index) {
    snprintf(logPath, sizeof(logPath), "/gps-%04u.csv", index);
    if (SD.exists(logPath)) continue;
    logFile = SD.open(logPath, FILE_WRITE);
    if (logFile && logFile.print(CsvHeader) == sizeof(CsvHeader) - 1) {
      logFile.flush();
      logStatus = logPath;
    } else {
      logFile.close();
    }
    return;
  }
}

const char* constellation(const char* talker) {
  if (strcmp(talker, "GP") == 0) return "GPS";
  if (strcmp(talker, "BD") == 0 || strcmp(talker, "GB") == 0) return "BeiDou";
  if (strcmp(talker, "GL") == 0) return "GLONASS";
  if (strcmp(talker, "GA") == 0) return "Galileo";
  if (strcmp(talker, "GQ") == 0 || strcmp(talker, "QZ") == 0) return "QZSS";
  if (strcmp(talker, "GI") == 0) return "NavIC";
  if (strcmp(talker, "GN") == 0) return "Mixed GNSS";
  return "Unknown";
}
#endif

int decimalField(const char* text, int limit) {
  if (!*text) return -1;
  int value = 0;
  for (; *text; ++text) {
    if (*text < '0' || *text > '9') return -1;
    value = value * 10 + (*text - '0');
    if (value > limit) return -1;
  }
  return value;
}

void readGsv(uint32_t now) {
  nmea[nmeaLength] = '\0';
  if (nmeaLength < 6 || strncmp(nmea + 2, "GSV,", 4) != 0) return;
  char* checksum = strchr(nmea, '*');
  if (!checksum || strlen(checksum + 1) != 2) return;
  *checksum = '\0';  // TinyGPS++ already verified this sentence's checksum.

  char* fields[21] = {nmea};
  size_t count = 1;
  for (char* comma = strchr(nmea, ','); comma; comma = strchr(comma + 1, ',')) {
    if (count == sizeof(fields) / sizeof(fields[0])) return;
    *comma = '\0';
    fields[count++] = comma + 1;
  }
  if (count < 4 || (count - 4) % 4 > 1) return;
  const int messages = decimalField(fields[1], 99);
  const int part = decimalField(fields[2], 99);
  if (part <= 0 || part > messages || decimalField(fields[3], 999) < 0) return;

  haveGsv = true;
#ifndef GREENHOUSE_GPS_COVERAGE
  pendingSignal = true;
  nmea[2] = '\0';
#endif
  int peak = -1;
  // Process only complete satellite groups. A trailing NMEA 4.1 signal ID
  // is outside the groups and must not be interpreted as a strength.
  for (size_t i = 4; i + 3 < count; i += 4) {
    if (decimalField(fields[i], 999) <= 0) continue;
    const int cn0 = decimalField(fields[i + 3], 99);
    if (cn0 > peak) peak = cn0;
#ifndef GREENHOUSE_GPS_COVERAGE
    const char* elevation = decimalField(fields[i + 1], 90) >= 0 ? fields[i + 1] : "";
    const char* azimuth = decimalField(fields[i + 2], 359) >= 0 ? fields[i + 2] : "";
    Serial.printf("# SAT,%s,%s,%s,%s,%s,%s\r\n", constellation(nmea), nmea, fields[i], elevation, azimuth,
                  cn0 >= 0 ? fields[i + 3] : "");
#endif
  }
  if (peak >= 0) {
    auto& sample = recentSignals[nextSignal];
    sample.receivedAt = now;
    sample.peak = static_cast<int8_t>(peak);
    nextSignal = (nextSignal + 1) % (sizeof(recentSignals) / sizeof(recentSignals[0]));
  }
}

void pollGps(uint32_t now) {
  while (gpsPort.available()) {
#ifndef GREENHOUSE_GPS_COVERAGE
    haveData = true;
    lastByteAt = now;
#endif
    const char ch = static_cast<char>(gpsPort.read());
    if (ch == '$') {
      nmeaLength = 0;
      capturingNmea = true;
    } else if (capturingNmea && ch != '\r' && ch != '\n') {
      if (nmeaLength < sizeof(nmea) - 1) nmea[nmeaLength++] = ch;
      else capturingNmea = false;
    }
    if (!gps.encode(ch)) continue;

    haveNmea = true;
    lastSentenceAt = now;
    if (capturingNmea) readGsv(now);
    capturingNmea = false;
    // Consume every position update, including GGA, so an RMC with no fix
    // cannot inherit the coordinates from an earlier sentence.
    const bool locationUpdated = gps.location.isUpdated();
    const double latitude = locationUpdated ? gps.location.lat() : 0;
    const double longitude = locationUpdated ? gps.location.lng() : 0;
    if (!gps.date.isUpdated()) continue;  // Only RMC supplies the date.

    const uint32_t date = gps.date.value();  // DDMMYY
    const uint32_t time = gps.time.value();  // HHMMSScc
    haveFix = locationUpdated;
#ifndef GREENHOUSE_GPS_COVERAGE
    pendingFix = haveFix;
#endif
    if (!haveFix) continue;

    latest = {latitude, longitude, now, {}};
    const unsigned day = date / 10000;
    const unsigned month = date / 100 % 100;
    const unsigned year = 2000 + date % 100;
    const unsigned hour = time / 1000000;
    const unsigned minute = time / 10000 % 100;
    const unsigned second = time / 100 % 100;
    if (day >= 1 && day <= 31 && month >= 1 && month <= 12 && hour < 24 && minute < 60 && second <= 60) {
      snprintf(latest.utc, sizeof(latest.utc), "%04u-%02u-%02uT%02u:%02u:%02u.%02uZ",
               year, month, day, hour, minute, second, static_cast<unsigned>(time % 100));
    }
  }

  if (haveNmea && !haveGsv && now - lastSentenceAt < DataTimeoutMs &&
      nextGsvRequest < sizeof(GsvRequests) / sizeof(GsvRequests[0]) &&
      now - lastGsvRequestAt >= DataTimeoutMs) {
    gpsPort.println(GsvRequests[nextGsvRequest++]);
    lastGsvRequestAt = now;
  }
}

bool fixFresh(uint32_t now) {
  return haveFix && now - latest.receivedAt < DataTimeoutMs;
}

int satellitesUsed() {
  if (!gps.satellites.isValid() || gps.satellites.age() >= DataTimeoutMs) return -1;
  return static_cast<int>(gps.satellites.value());
}

double estimatedAccuracyMeters(uint32_t now) {
  if (!fixFresh(now) || !gps.hdop.isValid() || gps.hdop.age() >= DataTimeoutMs) return 0;
  const double hdop = gps.hdop.hdop();
  return hdop > 0 ? hdop * NominalRangeErrorMeters : 0;
}

int peakSignal(uint32_t now) {
  int peak = -1;
  for (auto& sample : recentSignals) {
    if (now - sample.receivedAt >= DataTimeoutMs) sample.peak = -1;
    if (sample.peak > peak) peak = sample.peak;
  }
  return peak;
}

#ifndef GREENHOUSE_GPS_COVERAGE
void satelliteCount(char (&text)[12]) {
  text[0] = '\0';
  const int count = satellitesUsed();
  if (count >= 0) snprintf(text, sizeof(text), "%d", count);
}

void logSample(uint32_t now) {
  const bool positionReady = pendingFix && fixFresh(now);
  if ((!positionReady && !pendingSignal) || (loggedRows && now - lastLogAt < LogIntervalMs)) return;

  char satellites[12];
  satelliteCount(satellites);
  char latitude[16]{}, longitude[16]{}, cn0[4]{};
  if (positionReady) {
    snprintf(latitude, sizeof(latitude), "%.6f", latest.latitude);
    snprintf(longitude, sizeof(longitude), "%.6f", latest.longitude);
  }
  const int peak = peakSignal(now);
  if (peak >= 0) snprintf(cn0, sizeof(cn0), "%d", peak);
  char record[96];
  snprintf(record, sizeof(record), "%s,%lu,%s,%s,%s,%s\r\n", positionReady ? latest.utc : "",
           static_cast<unsigned long>(positionReady ? latest.receivedAt : now), latitude, longitude, satellites, cn0);
  Serial.print(record);
  if (logFile) {
    if (logFile.print(record) == strlen(record)) {
      logFile.flush();
    } else {
      logFile.close();
      logStatus = "USB only | SD write error";
    }
  }
  ++loggedRows;
  lastLogAt = now;
  pendingFix = false;
  pendingSignal = false;
}

void drawStatus(lgfx::LGFXBase& display, uint32_t now) {
  const bool fresh = fixFresh(now);
  const char* status = "GPS fix";
  if (!haveData || now - lastByteAt >= DataTimeoutMs) {
    status = "No GPS data on Port B";
  } else if (!haveNmea || now - lastSentenceAt >= DataTimeoutMs) {
    status = "No valid NMEA at 9600";
  } else if (!fresh) {
    status = "Waiting for GPS fix";
  }

  display.fillScreen(TFT_BLACK);
  display.setTextWrap(false);
  display.setTextSize(3);
  display.setTextColor(TFT_CYAN);
  display.setCursor(10, 8);
  display.print("GPS test | Port B");

  display.setTextSize(2);
  display.setTextColor(fresh ? TFT_GREEN : TFT_YELLOW);
  display.setCursor(10, 44);
  display.print(status);

  display.setTextSize(3);
  display.setTextColor(TFT_WHITE);
  display.setCursor(10, 69);
  if (fresh) display.printf("Lat %.6f", latest.latitude);
  else display.print("Lat --");
  display.setCursor(10, 103);
  if (fresh) display.printf("Lon %.6f", latest.longitude);
  else display.print("Lon --");

  char satellites[12];
  satelliteCount(satellites);
  const int peak = peakSignal(now);
  display.setTextSize(2);
  display.setCursor(10, 140);
  display.printf("Sat %s | C/N0 ", satellites[0] ? satellites : "--");
  if (peak >= 0) display.printf("%d dB-Hz", peak);
  else display.print("--");
  display.setCursor(10, 166);
  if (fresh && latest.utc[0]) display.print(latest.utc);
  else display.print("UTC --");
  display.setCursor(10, 190);
  const double accuracy = estimatedAccuracyMeters(now);
  if (accuracy > 0) display.printf("Acc ~%.1f m", accuracy);
  else display.print("Acc --");
  display.printf(" | Rows %lu", static_cast<unsigned long>(loggedRows));
  display.setCursor(10, 214);
  display.setTextColor(logFile ? TFT_CYAN : TFT_YELLOW);
  display.print(logStatus);
}
#endif

}  // namespace

void coverageGps::begin() {
  gpsPort.setRxBufferSize(2048);
  gpsPort.begin(GpsBaud, SERIAL_8N1, GpsRxPin, GpsTxPin);
}

#ifdef GREENHOUSE_GPS_COVERAGE
void coverageGps::poll(uint32_t now) { pollGps(now); }

coverageGps::Sample coverageGps::sample(uint32_t now) {
  Sample result{};
  result.valid = fixFresh(now);
  if (result.valid) {
    result.latitude = latest.latitude;
    result.longitude = latest.longitude;
    result.ageMs = now - latest.receivedAt;
    strlcpy(result.utc, latest.utc, sizeof(result.utc));
  }
  result.satellites = satellitesUsed();
  result.cn0 = peakSignal(now);
  result.accuracyMeters = estimatedAccuracyMeters(now);
  return result;
}
#else
void setup() {
  Serial.begin(115200);
  auto config = M5.config();
  config.internal_spk = false;
  config.output_power = true;
  M5.begin(config);
  M5.Display.setRotation(1);

  screen.setColorDepth(16);
  screen.setPsram(true);
  screenBuffered = screen.createSprite(M5.Display.width(), M5.Display.height()) != nullptr;

  coverageGps::begin();
  openSdLog();
  Serial.print(CsvHeader);
  Serial.println("# SAT,constellation,talker,satellite_id,elevation_deg,azimuth_deg,cn0_dbhz");
  drawStatus(M5.Display, millis());
}

void loop() {
  M5.update();
  const uint32_t now = millis();
  pollGps(now);
  logSample(now);
  if (now - lastDrawAt >= LogIntervalMs) {
    lastDrawAt = now;
    if (screenBuffered) {
      drawStatus(screen, now);
      screen.pushSprite(0, 0);
    } else {
      drawStatus(M5.Display, now);
    }
  }
  delay(2);
}
#endif
