#include "CazkaPayloads.h"

#include <math.h>
#include <mbedtls/sha256.h>
#include <mbedtls/version.h>
#include <stdio.h>
#include <string.h>

namespace cazka {

namespace {

void copyJsonString(JsonVariantConst obj, const char* key, char* dest, size_t destSize) {
  if (dest == nullptr || destSize == 0) return;
  dest[0] = '\0';
  if (obj[key].is<const char*>()) {
    const char* val = obj[key].as<const char*>();
    if (val != nullptr) {
      snprintf(dest, destSize, "%s", val);
    }
  }
}

double roundDecimals(double value, double scale) {
  if (!isfinite(value) || value < 0.0) return 0.0;
  return round(value * scale) / scale;
}

}  // namespace

// ============================================================================
// KONVERSI ENUM <-> STRING
// ============================================================================

const char* triggerEventToString(HardwareTriggerEvent ev) {
  switch (ev) {
    case HardwareTriggerEvent::INITIAL_BOOT:  return "INITIAL_BOOT";
    case HardwareTriggerEvent::DOOR_OPENED:   return "DOOR_OPENED";
    case HardwareTriggerEvent::DOOR_CLOSED:   return "DOOR_CLOSED";
    case HardwareTriggerEvent::LOCK_CHANGED:  return "LOCK_CHANGED";
    case HardwareTriggerEvent::RELAY_CHANGED: return "RELAY_CHANGED";
    default:                                  return "INITIAL_BOOT";
  }
}

const char* readingTypeToString(TelemetryReadingType type) {
  switch (type) {
    case TelemetryReadingType::PERIODIC:        return "PERIODIC";
    case TelemetryReadingType::ENERGY_BASELINE: return "ENERGY_BASELINE";
    case TelemetryReadingType::ENERGY_FINAL:    return "ENERGY_FINAL";
    default:                                    return "PERIODIC";
  }
}

const char* commandActionToString(CommandAction action) {
  switch (action) {
    case CommandAction::START_SESSION:      return "START_SESSION";
    case CommandAction::STOP_SESSION:       return "STOP_SESSION";
    case CommandAction::ADMIN_UNLOCK:       return "ADMIN_UNLOCK";
    case CommandAction::SET_OUT_OF_SERVICE: return "SET_OUT_OF_SERVICE";
    case CommandAction::SET_ACTIVE:         return "SET_ACTIVE";
    default:                                return "UNKNOWN";
  }
}

CommandAction parseCommandAction(const char* str) {
  if (str == nullptr || str[0] == '\0') return CommandAction::UNKNOWN;
  if (strcmp(str, "START_SESSION") == 0)      return CommandAction::START_SESSION;
  if (strcmp(str, "STOP_SESSION") == 0)       return CommandAction::STOP_SESSION;
  if (strcmp(str, "ADMIN_UNLOCK") == 0)       return CommandAction::ADMIN_UNLOCK;
  if (strcmp(str, "SET_OUT_OF_SERVICE") == 0) return CommandAction::SET_OUT_OF_SERVICE;
  if (strcmp(str, "SET_ACTIVE") == 0)         return CommandAction::SET_ACTIVE;
  return CommandAction::UNKNOWN;
}

const char* screenTypeToString(DisplayScreenType type) {
  switch (type) {
    case DisplayScreenType::IDLE_AVAILABLE:       return "IDLE_AVAILABLE";
    case DisplayScreenType::CHARGING_IN_PROGRESS: return "CHARGING_IN_PROGRESS";
    case DisplayScreenType::TAP_OUT_SUMMARY:      return "TAP_OUT_SUMMARY";
    case DisplayScreenType::ERROR_MESSAGE:        return "ERROR_MESSAGE";
    case DisplayScreenType::OUT_OF_SERVICE:       return "OUT_OF_SERVICE";
    default:                                      return "UNKNOWN";
  }
}

DisplayScreenType parseScreenType(const char* str) {
  if (str == nullptr || str[0] == '\0') return DisplayScreenType::UNKNOWN;
  if (strcmp(str, "IDLE_AVAILABLE") == 0)       return DisplayScreenType::IDLE_AVAILABLE;
  if (strcmp(str, "CHARGING_IN_PROGRESS") == 0) return DisplayScreenType::CHARGING_IN_PROGRESS;
  if (strcmp(str, "TAP_OUT_SUMMARY") == 0)      return DisplayScreenType::TAP_OUT_SUMMARY;
  if (strcmp(str, "ERROR_MESSAGE") == 0)        return DisplayScreenType::ERROR_MESSAGE;
  if (strcmp(str, "OUT_OF_SERVICE") == 0)       return DisplayScreenType::OUT_OF_SERVICE;
  return DisplayScreenType::UNKNOWN;
}

// ============================================================================
// UTILITAS KRIPTOGRAFI, WAKTU, & VALIDASI
// ============================================================================

bool sha256Hex(const char* input, char* outHex, size_t outSize) {
  if (input == nullptr || outHex == nullptr || outSize < 65) {
    return false;
  }

  unsigned char digest[32];
#if defined(MBEDTLS_VERSION_MAJOR) && (MBEDTLS_VERSION_MAJOR >= 3)
  int rc = mbedtls_sha256(reinterpret_cast<const unsigned char*>(input), strlen(input), digest, 0);
#else
  int rc = mbedtls_sha256_ret(reinterpret_cast<const unsigned char*>(input), strlen(input), digest, 0);
#endif
  if (rc != 0) {
    outHex[0] = '\0';
    return false;
  }

  static const char HEX_CHARS[] = "0123456789abcdef";
  for (size_t i = 0; i < 32; ++i) {
    outHex[i * 2]     = HEX_CHARS[(digest[i] >> 4) & 0x0F];
    outHex[i * 2 + 1] = HEX_CHARS[digest[i] & 0x0F];
  }
  outHex[64] = '\0';
  return true;
}

bool formatIso8601Utc(time_t epoch, char* outBuf, size_t outSize) {
  if (outBuf == nullptr || outSize < 26 || epoch < 1700000000) {
    return false;
  }

  // Format ISO-8601 zona waktu Asia/Jakarta (WIB, UTC+07:00)
  time_t wibEpoch = epoch + (7L * 3600L);
  struct tm wibTm;
  gmtime_r(&wibEpoch, &wibTm);
  size_t written = strftime(outBuf, outSize, "%Y-%m-%dT%H:%M:%S+07:00", &wibTm);
  return written > 0;
}

bool isValidTelemetrySample(double voltageV, double currentA, double powerW, double energyWh) {
  if (!isfinite(voltageV) || !isfinite(currentA) || !isfinite(powerW) || !isfinite(energyWh)) {
    return false;
  }
  if (voltageV < 0.0 || voltageV > 9999.99) return false;
  if (currentA < 0.0 || currentA > 9999.999) return false;
  if (powerW < 0.0 || powerW > 999999.99) return false;
  if (energyWh < 0.0 || energyWh > 9999999999.99) return false;
  return true;
}

void buildTapIdempotencyKey(const char* deviceId,
                            time_t epoch,
                            unsigned long fallbackMillis,
                            uint32_t counter,
                            char* outBuf,
                            size_t outSize) {
  if (outBuf == nullptr || outSize == 0) return;
  char shortDev[9] = "device";
  if (deviceId != nullptr && deviceId[0] != '\0') {
    snprintf(shortDev, sizeof(shortDev), "%.8s", deviceId);
  }
  unsigned long stamp = (epoch >= 1700000000)
                            ? static_cast<unsigned long>(epoch)
                            : fallbackMillis;
  snprintf(outBuf, outSize, "tap-%s-%lu-%lu",
           shortDev, stamp, static_cast<unsigned long>(counter));
}

// ============================================================================
// SERIALIZER UPLINK (MQTT-01, MQTT-02, MQTT-03)
// ============================================================================

size_t serializeTap(const TapPayload& payload, char* outBuf, size_t outSize) {
  if (payload.deviceId == nullptr || payload.deviceId[0] == '\0' ||
      payload.cardUidHash == nullptr || payload.cardUidHash[0] == '\0' ||
      payload.idempotencyKey == nullptr || payload.idempotencyKey[0] == '\0') {
    return 0;
  }

  JsonDocument doc;
  doc["deviceId"]        = payload.deviceId;
  doc["cardUidHash"]     = payload.cardUidHash;
  doc["idempotencyKey"]  = payload.idempotencyKey;
  doc["currentEnergyWh"] = roundDecimals(payload.currentEnergyWh, 100.0);

  // Omit occurredAt jika NTP belum sinkron (Core Service default ke server UTC)
  char ts[32];
  if (formatIso8601Utc(payload.occurredEpoch, ts, sizeof(ts))) {
    doc["occurredAt"] = ts;
  }

  return serializeJson(doc, outBuf, outSize);
}

size_t serializeHardwareState(const HardwareStatePayload& payload, char* outBuf, size_t outSize) {
  if (payload.deviceId == nullptr || payload.deviceId[0] == '\0') {
    return 0;
  }

  JsonDocument doc;
  doc["deviceId"]     = payload.deviceId;
  doc["doorState"]    = payload.doorClosed ? "CLOSED" : "OPEN";
  doc["lockState"]    = payload.locked ? "LOCKED" : "UNLOCKED";
  doc["relayState"]   = payload.relayOn ? "ON" : "OFF";
  doc["triggerEvent"] = triggerEventToString(payload.triggerEvent);

  if (payload.hasInitialMeterWh && isfinite(payload.initialMeterWh) && payload.initialMeterWh >= 0.0) {
    doc["initialMeterWh"] = roundDecimals(payload.initialMeterWh, 100.0);
  }

  // Omit occurredAt jika NTP belum sinkron
  char ts[32];
  if (formatIso8601Utc(payload.occurredEpoch, ts, sizeof(ts))) {
    doc["occurredAt"] = ts;
  }

  return serializeJson(doc, outBuf, outSize);
}

size_t serializeTelemetry(const TelemetryPayload& payload, char* outBuf, size_t outSize) {
  if (payload.deviceId[0] == '\0') {
    return 0;
  }
  if (!isValidTelemetrySample(payload.voltageV, payload.currentA, payload.powerW, payload.energyWh)) {
    return 0;
  }

  JsonDocument doc;
  doc["deviceId"] = payload.deviceId;
  if (payload.sessionId[0] != '\0') {
    doc["sessionId"] = payload.sessionId;
  }

  doc["voltageV"]    = roundDecimals(payload.voltageV, 100.0);
  doc["currentA"]    = roundDecimals(payload.currentA, 1000.0);
  doc["powerW"]      = roundDecimals(payload.powerW, 100.0);
  doc["energyWh"]    = roundDecimals(payload.energyWh, 100.0);
  doc["readingType"] = readingTypeToString(payload.readingType);

  // Omit recordedAt jika NTP belum sinkron
  char ts[32];
  if (formatIso8601Utc(payload.recordedEpoch, ts, sizeof(ts))) {
    doc["recordedAt"] = ts;
  }

  return serializeJson(doc, outBuf, outSize);
}

// ============================================================================
// PARSER DOWNLINK (MQTT-04, MQTT-05)
// ============================================================================

bool parseCommand(const JsonDocument& doc, CommandMessage& out) {
  out = CommandMessage{};

  JsonVariantConst root = doc.as<JsonVariantConst>();
  copyJsonString(root, "commandId", out.commandId, sizeof(out.commandId));
  copyJsonString(root, "deviceId", out.deviceId, sizeof(out.deviceId));
  copyJsonString(root, "action", out.actionRaw, sizeof(out.actionRaw));
  copyJsonString(root, "timestamp", out.timestamp, sizeof(out.timestamp));
  out.action = parseCommandAction(out.actionRaw);

  JsonVariantConst meta = doc["metadata"];
  if (meta.is<JsonObjectConst>()) {
    copyJsonString(meta, "sessionId", out.sessionId, sizeof(out.sessionId));
    copyJsonString(meta, "lockerId", out.lockerId, sizeof(out.lockerId));
    copyJsonString(meta, "actorUserId", out.actorUserId, sizeof(out.actorUserId));
  }
  // Fallback jika sessionId dikirim di root
  if (out.sessionId[0] == '\0') {
    copyJsonString(root, "sessionId", out.sessionId, sizeof(out.sessionId));
  }
  out.hasSessionId = (out.sessionId[0] != '\0');

  return out.actionRaw[0] != '\0';
}

bool parseDisplay(const JsonDocument& doc, DisplayMessage& out) {
  out = DisplayMessage{};

  JsonVariantConst root = doc.as<JsonVariantConst>();
  copyJsonString(root, "deviceId", out.deviceId, sizeof(out.deviceId));
  copyJsonString(root, "screenType", out.screenTypeRaw, sizeof(out.screenTypeRaw));
  out.screenType = parseScreenType(out.screenTypeRaw);
  copyJsonString(root, "title", out.title, sizeof(out.title));
  copyJsonString(root, "message", out.message, sizeof(out.message));
  copyJsonString(root, "timestamp", out.timestamp, sizeof(out.timestamp));

  JsonVariantConst dataVar = doc["data"];
  if (dataVar.is<JsonObjectConst>()) {
    out.data.present = true;
    copyJsonString(dataVar, "commandId", out.data.commandId, sizeof(out.data.commandId));
    copyJsonString(dataVar, "sessionId", out.data.sessionId, sizeof(out.data.sessionId));

    if (!dataVar["totalCostRp"].isNull() || !dataVar["durationSeconds"].isNull()) {
      out.data.hasBillingSummary  = true;
      out.data.durationSeconds    = dataVar["durationSeconds"] | 0L;
      out.data.totalEnergyWh      = dataVar["totalEnergyWh"] | 0.0;
      out.data.baseCostRp         = dataVar["baseCostRp"] | 0L;
      out.data.rentalCostRp       = dataVar["rentalCostRp"] | 0L;
      out.data.energyCostRp       = dataVar["energyCostRp"] | 0L;
      out.data.totalCostRp        = dataVar["totalCostRp"] | 0L;
      out.data.remainingBalanceRp = dataVar["remainingBalanceRp"] | 0L;
    }

    if (!dataVar["requiredAmountRp"].isNull() || !dataVar["shortfallAmountRp"].isNull()) {
      out.data.hasBalanceError   = true;
      out.data.requiredAmountRp  = dataVar["requiredAmountRp"] | 0L;
      out.data.shortfallAmountRp = dataVar["shortfallAmountRp"] | 0L;
    }
  }

  return (out.screenTypeRaw[0] != '\0' || out.title[0] != '\0' || out.message[0] != '\0');
}

}  // namespace cazka
