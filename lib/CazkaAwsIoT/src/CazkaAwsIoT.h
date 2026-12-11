#pragma once

#include <Arduino.h>
#include <ArduinoJson.h>
#include <PubSubClient.h>
#include <WiFi.h>
#include <WiFiClientSecure.h>
#include <functional>

#include "CazkaPayloads.h"
#include "CazkaTopics.h"

namespace cazka {

struct CazkaAwsConfig {
  const char* wifiSsid                = nullptr;
  const char* wifiPassword            = nullptr;
  const char* endpoint                = nullptr;
  uint16_t    port                    = 8883;
  const char* thingName               = nullptr;  // MQTT Client ID: cazka-esp32-{deviceId}
  const char* deviceId                = nullptr;  // Optional pure UUID override (auto-extracted from thingName if null)
  const char* certCa                  = nullptr;
  const char* certCrt                 = nullptr;
  const char* certPrivate             = nullptr;
  long        gmtOffsetSec            = 0;        // UTC for ISO-8601 timestamps
  uint16_t    mqttBufferSize          = 2048;     // Sufficient for full MQTT-05 TAP_OUT_SUMMARY payloads
  uint32_t    reconnectBaseMs         = 3000;
  uint32_t    reconnectMaxMs          = 30000;
  uint32_t    wifiRetryIntervalMs     = 10000;
  bool        enableOfflineTelemetry  = true;
  // Default false karena AWS IoT Core memutus koneksi (rc=-3 / TLS err=48) jika
  // IoT Policy belum memiliki izin 'iot:RetainPublish'. Set true hanya jika policy sudah mengizinkan.
  bool        retainHardwareState     = true;
};

enum class AwsConnectionState {
  UNCONFIGURED,
  WAIT_WIFI,
  WAIT_NTP,
  WAIT_MQTT,
  CONNECTED
};

using ConnectCallback = std::function<void()>;
using CommandCallback = std::function<void(const CommandMessage&, const JsonDocument&)>;
using DisplayCallback = std::function<void(const DisplayMessage&, const JsonDocument&)>;

/**
 * Klien AWS IoT Core (MQTTS Port 8883, mTLS X.509) non-blocking untuk CAZKA ESP32.
 * - MQTT Client ID menggunakan thingName (cazka-esp32-{deviceId})
 * - Topic & payload deviceId menggunakan pure UUID (anti-spoofing)
 * - Deduplikasi commandId (ring buffer 16 slot) untuk QoS 1 redeliveries
 * - Reconnect non-blocking dengan exponential backoff
 */
class CazkaAwsIoT {
 public:
  static constexpr size_t OFFLINE_TELEMETRY_CAPACITY = 10;
  static constexpr size_t COMMAND_DEDUP_CAPACITY     = 16;

  CazkaAwsIoT();

  bool begin(const CazkaAwsConfig& config);
  void loop();

  // Registrasi callback
  void onConnected(ConnectCallback cb) { connectCb_ = cb; }
  void onCommand(CommandCallback cb)   { commandCb_ = cb; }
  void onDisplay(DisplayCallback cb)   { displayCb_ = cb; }

  // Uplink Publish API (MQTT-01, MQTT-02, MQTT-03)
  // MQTT-01: cardUidHash MUST be lowercase 64-char SHA-256 hex (NEVER raw UID)
  bool publishTapHash(const char* cardUidHash,
                      double currentEnergyWh,
                      const char* explicitIdempotencyKey = nullptr);

  // MQTT-02: Hardware State (retained = config_.retainHardwareState, default true)
  bool publishHardwareState(bool doorClosed,
                            bool isLocked,
                            bool relayOn,
                            HardwareTriggerEvent triggerEvent = HardwareTriggerEvent::INITIAL_BOOT,
                            bool hasInitialMeterWh = false,
                            double initialMeterWh = 0.0);

  // MQTT-03: Telemetry (QoS 0, retained = false)
  bool publishTelemetry(double voltageV,
                        double currentA,
                        double powerW,
                        double energyWh,
                        TelemetryReadingType readingType = TelemetryReadingType::PERIODIC,
                        const char* sessionId = nullptr);

  // Status & Diagnostik
  bool               isConfigured() const { return configured_; }
  bool               isConnected() const  { return state_ == AwsConnectionState::CONNECTED && mqttClient_.connected(); }
  bool               isTimeSynced() const;
  AwsConnectionState state() const        { return state_; }
  const char*        stateName() const;
  const CazkaTopics& topics() const       { return topics_; }
  size_t             queuedTelemetryCount() const { return queueCount_; }
  void               printStatus() const;

 private:
  static void staticMqttCallback(char* topic, byte* payload, unsigned int length);
  static bool isPlaceholderOrEmpty(const char* value, const char* placeholderNeedle);

  bool validateConfig(const CazkaAwsConfig& cfg) const;
  void handleMqttMessage(char* topic, byte* payload, unsigned int length);
  bool isDuplicateCommandId(const char* commandId);
  void rememberCommandId(const char* commandId);
  void startNtpSyncIfNeeded();
  void tryConnectMqtt();
  void enqueueTelemetry(const TelemetryPayload& item);
  void flushOneQueuedTelemetry();

  static CazkaAwsIoT* s_instance_;

  CazkaAwsConfig       config_;
  CazkaTopics          topics_;
  WiFiClientSecure     net_;
  mutable PubSubClient mqttClient_;
  AwsConnectionState   state_;
  bool                 configured_;
  bool                 ntpRequested_;

  unsigned long        lastWifiAttemptMs_;
  unsigned long        lastMqttAttemptMs_;
  uint32_t             currentReconnectDelayMs_;
  uint32_t             tapCounter_;

  // Ring buffer deduplikasi commandId (QoS 1 redelivery protection)
  char                 recentCommandIds_[COMMAND_DEDUP_CAPACITY][64];
  size_t               commandDedupHead_;
  size_t               commandDedupCount_;

  // Ring buffer terbatas untuk telemetry saat MQTT putus
  TelemetryPayload     telemetryQueue_[OFFLINE_TELEMETRY_CAPACITY];
  size_t               queueHead_;
  size_t               queueCount_;

  ConnectCallback      connectCb_;
  CommandCallback      commandCb_;
  DisplayCallback      displayCb_;
};

}  // namespace cazka
