#pragma once

#ifdef GREENHOUSE_BLE_PROVISIONING
namespace gh {
struct ProvisionedWifi {
  char ssid[33];
  char password[64];
};

bool handleBleProvisioningCommand(const char* command);
// Returns true if setup mode ran. A nonempty SSID means the device joined that network.
bool runBleProvisioningIfRequested(const char* serviceName, ProvisionedWifi& wifi);
}
#endif
