#include "CazkaTopics.h"

#include <stdio.h>
#include <string.h>

namespace cazka {

namespace {
constexpr const char* THING_PREFIX = "cazka-esp32-";
}

CazkaTopics::CazkaTopics() : valid_(false) {
  thingName_[0]   = '\0';
  deviceId_[0]    = '\0';
  upTap_[0]       = '\0';
  upState_[0]     = '\0';
  upTelemetry_[0] = '\0';
  downCommand_[0] = '\0';
  downDisplay_[0] = '\0';
}

bool CazkaTopics::isSafeId(const char* id) {
  if (id == nullptr || id[0] == '\0') {
    return false;
  }

  size_t len = strlen(id);
  if (len == 0 || len >= MAX_ID_LEN) {
    return false;
  }

  // Tolak karakter wildcard / pemisah topic MQTT demi keamanan isolasi topic
  for (size_t i = 0; i < len; ++i) {
    char c = id[i];
    if (c == '+' || c == '#' || c == '/' || c == ' ' || c == '\t' || c == '\r' || c == '\n') {
      return false;
    }
  }
  return true;
}

bool CazkaTopics::build(const char* thingName, const char* explicitDeviceId) {
  valid_ = false;
  if (!isSafeId(thingName)) {
    return false;
  }

  const char* resolvedDeviceId = explicitDeviceId;
  if (resolvedDeviceId == nullptr || resolvedDeviceId[0] == '\0') {
    size_t prefixLen = strlen(THING_PREFIX);
    if (strncmp(thingName, THING_PREFIX, prefixLen) == 0 && thingName[prefixLen] != '\0') {
      resolvedDeviceId = thingName + prefixLen;
    } else {
      resolvedDeviceId = thingName;
    }
  }

  if (!isSafeId(resolvedDeviceId)) {
    return false;
  }

  int nThing = snprintf(thingName_,   sizeof(thingName_),   "%s", thingName);
  int nDev   = snprintf(deviceId_,    sizeof(deviceId_),    "%s", resolvedDeviceId);
  int nTap   = snprintf(upTap_,       sizeof(upTap_),       "chargelocker/v1/up/%s/tap",            resolvedDeviceId);
  int nSt    = snprintf(upState_,     sizeof(upState_),     "chargelocker/v1/up/%s/hardware-state", resolvedDeviceId);
  int nTel   = snprintf(upTelemetry_, sizeof(upTelemetry_), "chargelocker/v1/up/%s/telemetry",      resolvedDeviceId);
  int nCmd   = snprintf(downCommand_, sizeof(downCommand_), "chargelocker/v1/down/%s/command",      resolvedDeviceId);
  int nDisp  = snprintf(downDisplay_, sizeof(downDisplay_), "chargelocker/v1/down/%s/display",      resolvedDeviceId);

  bool ok = (nThing > 0 && static_cast<size_t>(nThing) < sizeof(thingName_)) &&
            (nDev   > 0 && static_cast<size_t>(nDev)   < sizeof(deviceId_)) &&
            (nTap   > 0 && static_cast<size_t>(nTap)   < sizeof(upTap_)) &&
            (nSt    > 0 && static_cast<size_t>(nSt)    < sizeof(upState_)) &&
            (nTel   > 0 && static_cast<size_t>(nTel)   < sizeof(upTelemetry_)) &&
            (nCmd   > 0 && static_cast<size_t>(nCmd)   < sizeof(downCommand_)) &&
            (nDisp  > 0 && static_cast<size_t>(nDisp)  < sizeof(downDisplay_));

  valid_ = ok;
  return valid_;
}

}  // namespace cazka
