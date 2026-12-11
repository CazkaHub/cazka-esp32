#pragma once

#include <stddef.h>

namespace cazka {

/**
 * Merakit dan menyimpan identitas perangkat + 5 topic MQTT dinamis:
 *  - thingName : MQTT Client ID (format: cazka-esp32-{deviceId})
 *  - deviceId  : Pure UUID untuk path topic uplink/downlink & field JSON (anti-spoofing)
 *
 * Pola topic resmi CAZKA Core Service:
 *  - MQTT-01 (Up)  : chargelocker/v1/up/{deviceId}/tap
 *  - MQTT-02 (Up)  : chargelocker/v1/up/{deviceId}/hardware-state
 *  - MQTT-03 (Up)  : chargelocker/v1/up/{deviceId}/telemetry
 *  - MQTT-04 (Down): chargelocker/v1/down/{deviceId}/command
 *  - MQTT-05 (Down): chargelocker/v1/down/{deviceId}/display
 */
class CazkaTopics {
 public:
  static constexpr size_t MAX_ID_LEN    = 64;
  static constexpr size_t MAX_TOPIC_LEN = 128;

  CazkaTopics();

  /**
   * Membangun seluruh 5 topic dinamis dari thingName (dan opsional explicitDeviceId).
   * Jika explicitDeviceId nullptr/kosong dan thingName diawali "cazka-esp32-",
   * maka deviceId otomatis diekstrak menjadi pure UUID di belakang prefix tersebut.
   */
  bool build(const char* thingName, const char* explicitDeviceId = nullptr);

  bool isValid() const { return valid_; }

  const char* thingName() const       { return thingName_; }
  const char* deviceId() const        { return deviceId_; }
  const char* upTap() const           { return upTap_; }
  const char* upHardwareState() const { return upState_; }
  const char* upTelemetry() const     { return upTelemetry_; }
  const char* downCommand() const     { return downCommand_; }
  const char* downDisplay() const     { return downDisplay_; }

 private:
  static bool isSafeId(const char* id);

  bool valid_;
  char thingName_[MAX_ID_LEN];
  char deviceId_[MAX_ID_LEN];
  char upTap_[MAX_TOPIC_LEN];
  char upState_[MAX_TOPIC_LEN];
  char upTelemetry_[MAX_TOPIC_LEN];
  char downCommand_[MAX_TOPIC_LEN];
  char downDisplay_[MAX_TOPIC_LEN];
};

}  // namespace cazka
