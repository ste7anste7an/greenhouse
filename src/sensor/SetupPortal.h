#pragma once

#include "SecureRadio.h"
#include <IPAddress.h>

using SetupStatus = void (*)(const char* network, IPAddress address, bool defaultWifiPassword);

void runSensorSetup(RadioSettings& settings, SecureRadio& radio, uint8_t& channel, SetupStatus status = nullptr);
