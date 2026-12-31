#pragma once

#include <WebServer.h>

namespace gh {

constexpr const char* DefaultSetupLogin = "admin";
constexpr const char* WebPasswordKey = "webLogin";

#if defined(GREENHOUSE_FIRMWARE_PULL) && (defined(GREENHOUSE_LORA_GATEWAY) || defined(GREENHOUSE_RELAY_MAINTENANCE))
class GatewayWebServer : public WebServer {
 public:
  explicit GatewayWebServer(int port);
  bool authenticateInRealm(const char* realm, const char* password, bool challenge);

 private:
  struct DigestChallenge {
    String nonce;
    String opaque;
    uint32_t startedAt = 0;
  };
  DigestChallenge dashboard_;
  DigestChallenge firmware_;
};
#endif

bool authenticateWebRequest(WebServer& web, const char* realm, const char* password);
bool authorizeWeb(WebServer& web, const char* realm, const char* password, const String* csrf = nullptr);
bool validWebPassword(const String& password);
String passwordForm(const char* action, const String& csrf);
void sendPasswordSaved(WebServer& web, const char* settingsPath);

}  // namespace gh
