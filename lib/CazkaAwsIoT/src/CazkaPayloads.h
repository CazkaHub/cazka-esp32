#pragma once

#include <ArduinoJson.h>
#include <stddef.h>
#include <stdint.h>
#include <time.h>

namespace cazka {

// ============================================================================
// ENUM KONSTANTA RESMI (100% SAMA DENGAN CORE / SESSION / TELEMETRY SERVICE)
// ============================================================================

enum class HardwareTriggerEvent {
  INITIAL_BOOT,
  DOOR_OPENED,
  DOOR_CLOSED,
  LOCK_CHANGED,
  RELAY_CHANGED
};

enum class TelemetryReadingType {
  PERIODIC,
  ENERGY_BASELINE,
  ENERGY_FINAL
};

enum class CommandAction {
  UNKNOWN,
  START_SESSION,
  STOP_SESSION,
  ADMIN_UNLOCK,
  SET_OUT_OF_SERVICE,
  SET_ACTIVE
};

enum class DisplayScreenType {
  UNKNOWN,
  IDLE_AVAILABLE,
  CHARGING_IN_PROGRESS,
  TAP_OUT_SUMMARY,
  ERROR_MESSAGE,
  OUT_OF_SERVICE
};

const char* triggerEventToString(HardwareTriggerEvent ev);
const char* readingTypeToString(TelemetryReadingType type);
const char* commandActionToString(CommandAction action);
CommandAction parseCommandAction(const char* str);
const char* screenTypeToString(DisplayScreenType type);
DisplayScreenType parseScreenType(const char* str);

// ============================================================================
// STRUCT PAYLOAD FIXED DTO (MQTT-01 s/d MQTT-05)
// ============================================================================

// MQTT-01: chargelocker/v1/up/{deviceId}/tap (Retained: false)
struct TapPayload {
  const char*   deviceId        = "";
  const char*   cardUidHash     = "";  // Lowercase 64-char SHA-256 hex (NEVER raw UID)
  const char*   idempotencyKey  = "";  // Unique per physical tap (max 100 chars)
  double        currentEnergyWh = 0.0;
  time_t        occurredEpoch   = 0;   // < 1700000000 -> omit occurredAt
};

// MQTT-02: chargelocker/v1/up/{deviceId}/hardware-state (Retained: true)
struct HardwareStatePayload {
  const char*          deviceId          = "";
  HardwareTriggerEvent triggerEvent      = HardwareTriggerEvent::INITIAL_BOOT;
  bool                 doorClosed        = true;   // true -> "CLOSED", false -> "OPEN"
  bool                 locked            = true;   // true -> "LOCKED", false -> "UNLOCKED"
  bool                 relayOn           = false;  // true -> "ON", false -> "OFF"
  bool                 hasInitialMeterWh = false;  // true saat relay ON untuk sesi aktif
  double               initialMeterWh    = 0.0;
  time_t               occurredEpoch     = 0;      // < 1700000000 -> omit occurredAt
};

// MQTT-03: chargelocker/v1/up/{deviceId}/telemetry (QoS 0, Retained: false)
struct TelemetryPayload {
  char                 deviceId[64]  = {0};
  char                 sessionId[64] = {0};  // Kosong -> omit sessionId
  double               voltageV      = 0.0;  // 0.00..9999.99 (2 decimals)
  double               currentA      = 0.0;  // 0.000..9999.999 (3 decimals)
  double               powerW        = 0.0;  // 0.00..999999.99 (2 decimals)
  double               energyWh      = 0.0;  // 0.00..9999999999.99 (2 decimals, Wh)
  TelemetryReadingType readingType   = TelemetryReadingType::PERIODIC;
  time_t               recordedEpoch = 0;    // < 1700000000 -> omit recordedAt
};

// MQTT-04: chargelocker/v1/down/{deviceId}/command (Subscribe QoS 1)
struct CommandMessage {
  char          commandId[64]   = {0};
  char          deviceId[64]    = {0};
  char          actionRaw[32]   = {0};
  CommandAction action          = CommandAction::UNKNOWN;
  char          timestamp[32]   = {0};
  char          sessionId[64]   = {0};
  bool          hasSessionId    = false;
  char          lockerId[64]    = {0};
  char          actorUserId[64] = {0};
};

// Optional sub-object `data` pada MQTT-05
struct DisplayData {
  bool   present            = false;
  char   commandId[64]      = {0};
  char   sessionId[64]      = {0};
  long   durationSeconds    = 0;
  double totalEnergyWh      = 0.0;
  long   baseCostRp         = 0;
  long   rentalCostRp       = 0;
  long   energyCostRp       = 0;
  long   totalCostRp        = 0;
  long   remainingBalanceRp = 0;
  long   requiredAmountRp   = 0;
  long   shortfallAmountRp  = 0;
  bool   hasBillingSummary  = false;
  bool   hasBalanceError    = false;
};

// MQTT-05: chargelocker/v1/down/{deviceId}/display (Subscribe QoS 1, retained=true)
struct DisplayMessage {
  char              deviceId[64]      = {0};
  char              screenTypeRaw[32] = {0};
  DisplayScreenType screenType        = DisplayScreenType::UNKNOWN;
  char              title[64]         = {0};
  char              message[256]      = {0};
  char              timestamp[32]     = {0};
  DisplayData       data;
};

// Utilitas kriptografi, waktu, & validasi
bool sha256Hex(const char* input, char* outHex, size_t outSize);
bool formatIso8601Utc(time_t epoch, char* outBuf, size_t outSize);
bool isValidTelemetrySample(double voltageV, double currentA, double powerW, double energyWh);
void buildTapIdempotencyKey(const char* deviceId,
                            time_t epoch,
                            unsigned long fallbackMillis,
                            uint32_t counter,
                            char* outBuf,
                            size_t outSize);

// Serializer Uplink (MQTT-01, MQTT-02, MQTT-03)
size_t serializeTap(const TapPayload& payload, char* outBuf, size_t outSize);
size_t serializeHardwareState(const HardwareStatePayload& payload, char* outBuf, size_t outSize);
size_t serializeTelemetry(const TelemetryPayload& payload, char* outBuf, size_t outSize);

// Parser Downlink (MQTT-04, MQTT-05)
bool parseCommand(const JsonDocument& doc, CommandMessage& out);
bool parseDisplay(const JsonDocument& doc, DisplayMessage& out);

}  // namespace cazka
