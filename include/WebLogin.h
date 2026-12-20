#pragma once

#include <WebServer.h>

namespace gh {

constexpr const char* DefaultSetupLogin = "admin";
constexpr const char* WebPasswordKey = "webLogin";

bool authorizeWeb(WebServer& web, const char* realm, const char* password, const String* csrf = nullptr);
bool validWebPassword(const String& password);
String passwordForm(const char* action, const String& csrf);
void sendPasswordSaved(WebServer& web, const char* settingsPath);

}  // namespace gh
