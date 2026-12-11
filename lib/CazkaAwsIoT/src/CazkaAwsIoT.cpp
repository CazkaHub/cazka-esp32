#include "CazkaAwsIoT.h"

#include <math.h>
#include <stdio.h>
#include <string.h>
#include <time.h>

namespace cazka {

CazkaAwsIoT* CazkaAwsIoT::s_instance_ = nullptr;

CazkaAwsIoT::CazkaAwsIoT()
    : mqttClient_(net_),
      state_(AwsConnectionState::UNCONFIGURED),
      configured_(false),
      ntpRequested_(false),
      lastWifiAttemptMs_(0),
      lastMqttAttemptMs_(0),
      currentReconnectDelayMs_(3000),
      tapCounter_(0),
      commandDedupHead_(0),
      commandDedupCount_(0),
      queueHead_(0),
      queueCount_(0) {
  memset(recentCommandIds_, 0, sizeof(recentCommandIds_));
}

bool CazkaAwsIoT::isPlaceholderOrEmpty(const char* value, const char* placeholderNeedle) {
  if (value == nullptr || value[0] == '\0') {
    return true;
  }
  if (placeholderNeedle != nullptr && strstr(value, placeholderNeedle) != nullptr) {
    return true;
  }
  return false;
}

bool CazkaAwsIoT::validateConfig(const CazkaAwsConfig& cfg) const {
  if (isPlaceholderOrEmpty(cfg.endpoint, "YOUR_ENDPOINT")) {
    Serial.println("[AWS IoT] Endpoint AWS IoT belum diisi di secrets.h");
    return false;
  }
  if (isPlaceholderOrEmpty(cfg.thingName, "xxxxxxxx-xxxx")) {
    Serial.println("[AWS IoT] THINGNAME masih placeholder di secrets.h (unduh dari Dashboard)");
    return false;
  }
  if (isPlaceholderOrEmpty(cfg.certCa, "PASTE_ISI_") ||
      strstr(cfg.certCa, "BEGIN CERTIFICATE") == nullptr) {
    Serial.println("[AWS IoT] AWS_CERT_CA belum valid di secrets.h");
    return false;
  }
  if (isPlaceholderOrEmpty(cfg.certCrt, "PASTE_ISI_") ||
      strstr(cfg.certCrt, "BEGIN CERTIFICATE") == nullptr) {
    Serial.println("[AWS IoT] AWS_CERT_CRT belum valid di secrets.h");
    return false;
  }
  if (isPlaceholderOrEmpty(cfg.certPrivate, "PASTE_ISI_") ||
      strstr(cfg.certPrivate, "PRIVATE KEY") == nullptr) {
    Serial.println("[AWS IoT] AWS_CERT_PRIVATE belum valid di secrets.h");
    return false;
  }
  return true;
}

bool CazkaAwsIoT::begin(const CazkaAwsConfig& config) {
  config_                  = config;
  s_instance_              = this;
  configured_              = false;
  state_                   = AwsConnectionState::UNCONFIGURED;
  currentReconnectDelayMs_ = config_.reconnectBaseMs;

  // 0. Rakit 5 topic dinamis (pure UUID untuk topic & payload, thingName untuk MQTT Client ID)
  if (!topics_.build(config_.thingName, config_.deviceId)) {
    Serial.println("[AWS IoT] Gagal membangun topic dinamis: THINGNAME/deviceId tidak valid.");
    return false;
  }

  // 1. Validasi kredensial (1 Device = 1 Sertifikat)
  if (!validateConfig(config_)) {
    Serial.println("[AWS IoT] Kredensial belum lengkap (MQTT dinonaktifkan sampai secrets.h diisi).");
    return false;
  }

  // 2. Pasang 3 sertifikat mTLS X.509 (TLSv1.2+) ke WiFiClientSecure
  net_.setCACert(config_.certCa);
  net_.setCertificate(config_.certCrt);
  net_.setPrivateKey(config_.certPrivate);
  net_.setHandshakeTimeout(15);

  // 3. Konfigurasi MQTT Broker (MQTTS Port 8883, buffer 2048 byte untuk MQTT-05 receipt)
  mqttClient_.setServer(config_.endpoint, config_.port);
  mqttClient_.setBufferSize(config_.mqttBufferSize);
  mqttClient_.setKeepAlive(60);
  mqttClient_.setSocketTimeout(15);
  mqttClient_.setCallback(staticMqttCallback);

  configured_ = true;

  // 4. WiFi non-blocking & matikan modem sleep agar TLS keep-alive stabil
  WiFi.mode(WIFI_STA);
  WiFi.setSleep(false);
  WiFi.setAutoReconnect(true);
  if (WiFi.status() != WL_CONNECTED &&
      config_.wifiSsid != nullptr && config_.wifiSsid[0] != '\0') {
    WiFi.begin(config_.wifiSsid, config_.wifiPassword ? config_.wifiPassword : "");
    lastWifiAttemptMs_ = millis();
  }

  state_ = (WiFi.status() == WL_CONNECTED)
               ? AwsConnectionState::WAIT_NTP
               : AwsConnectionState::WAIT_WIFI;

  Serial.printf("[AWS IoT] Configured | ClientID: %s | DeviceID: %s | Buffer: %uB\n",
                topics_.thingName(), topics_.deviceId(), config_.mqttBufferSize);
  Serial.printf("[AWS IoT] Up Tap       : %s\n", topics_.upTap());
  Serial.printf("[AWS IoT] Up State     : %s\n", topics_.upHardwareState());
  Serial.printf("[AWS IoT] Up Telemetry : %s\n", topics_.upTelemetry());
  Serial.printf("[AWS IoT] Down Command : %s\n", topics_.downCommand());
  Serial.printf("[AWS IoT] Down Display : %s\n", topics_.downDisplay());

  return true;
}

void CazkaAwsIoT::startNtpSyncIfNeeded() {
  if (!ntpRequested_) {
    configTime(config_.gmtOffsetSec, 0, "pool.ntp.org", "time.nist.gov");
    ntpRequested_ = true;
    Serial.println("[AWS IoT] Sinkronisasi waktu NTP UTC dimulai (non-blocking)...");
  }
}

bool CazkaAwsIoT::isTimeSynced() const {
  return time(nullptr) >= 1700000000;
}

void CazkaAwsIoT::tryConnectMqtt() {
  unsigned long now = millis();
  if (lastMqttAttemptMs_ != 0 && (now - lastMqttAttemptMs_ < currentReconnectDelayMs_)) {
    return;
  }
  lastMqttAttemptMs_ = now;

  // Bersihkan socket TLS lama sebelum handshake baru
  net_.stop();

  Serial.printf("[AWS IoT] Menghubungkan ke %s:%u sebagai %s...\n",
                config_.endpoint, config_.port, topics_.thingName());

  // Client ID WAJIB sama dengan thingName (cazka-esp32-{deviceId}) sesuai ChargeLocker-Device-Policy
  if (mqttClient_.connect(topics_.thingName())) {
    state_                   = AwsConnectionState::CONNECTED;
    currentReconnectDelayMs_ = config_.reconnectBaseMs;
    Serial.println("[AWS IoT] Terhubung ke AWS IoT Core!");

    // Re-subscribe ke kedua topic downlink (QoS 1) pada setiap connect/reconnect
    bool subCmd = mqttClient_.subscribe(topics_.downCommand(), 1);
    Serial.printf("[MQTT SUBSCRIBE] Topic: %s | QoS: 1 | Status: %s\n",
                  topics_.downCommand(), subCmd ? "OK" : "GAGAL");

    bool subDisp = mqttClient_.subscribe(topics_.downDisplay(), 1);
    Serial.printf("[MQTT SUBSCRIBE] Topic: %s | QoS: 1 | Status: %s\n",
                  topics_.downDisplay(), subDisp ? "OK" : "GAGAL");

    mqttClient_.loop();

    if (connectCb_) {
      connectCb_();
    }
    Serial.flush();
  } else {
    state_ = AwsConnectionState::WAIT_MQTT;
    int rc = mqttClient_.state();
    char tlsErr[100] = {0};
    int sslErr = net_.lastError(tlsErr, sizeof(tlsErr));
    Serial.printf("[AWS IoT] Gagal konek MQTT, rc=%d (TLS err=%d: %s). Retry dalam %lu ms.\n",
                  rc,
                  sslErr,
                  tlsErr[0] ? tlsErr : "none",
                  static_cast<unsigned long>(currentReconnectDelayMs_));

    // Exponential backoff non-blocking hingga reconnectMaxMs
    uint32_t nextDelay = currentReconnectDelayMs_ * 2;
    currentReconnectDelayMs_ = (nextDelay > config_.reconnectMaxMs) ? config_.reconnectMaxMs : nextDelay;
  }
}

void CazkaAwsIoT::loop() {
  if (!configured_) {
    return;
  }

  // 1. Cek konektivitas WiFi (non-blocking reconnect)
  if (WiFi.status() != WL_CONNECTED) {
    if (state_ == AwsConnectionState::CONNECTED) {
      Serial.println("[AWS IoT] WiFi terputus. Menunggu koneksi ulang...");
    }
    state_ = AwsConnectionState::WAIT_WIFI;

    unsigned long now = millis();
    if (now - lastWifiAttemptMs_ >= config_.wifiRetryIntervalMs) {
      lastWifiAttemptMs_ = now;
      if (config_.wifiSsid != nullptr && config_.wifiSsid[0] != '\0') {
        WiFi.reconnect();
      }
    }
    return;
  }

  // 2. Sinkronkan NTP UTC (wajib untuk validasi sertifikat X.509 TLS port 8883)
  if (!isTimeSynced()) {
    state_ = AwsConnectionState::WAIT_NTP;
    startNtpSyncIfNeeded();
    return;
  }

  // 3. Pastikan sesi MQTT terhubung
  if (!mqttClient_.connected()) {
    if (state_ == AwsConnectionState::CONNECTED) {
      int rc = mqttClient_.state();
      char tlsErr[100] = {0};
      int sslErr = net_.lastError(tlsErr, sizeof(tlsErr));
      Serial.printf("[AWS IoT] Koneksi MQTT terputus! rc=%d (TLS err=%d: %s). Reconnect...\n",
                    rc, sslErr, tlsErr[0] ? tlsErr : "none");
      lastMqttAttemptMs_ = millis();
    }
    state_ = AwsConnectionState::WAIT_MQTT;
    tryConnectMqtt();
    return;
  }

  // 4. Keep-alive & terima pesan downlink
  state_ = AwsConnectionState::CONNECTED;
  mqttClient_.loop();

  // 5. Flush 1 item telemetry offline per iterasi (non-blocking)
  if (queueCount_ > 0) {
    flushOneQueuedTelemetry();
  }
}

bool CazkaAwsIoT::isDuplicateCommandId(const char* commandId) {
  if (commandId == nullptr || commandId[0] == '\0') {
    return false;
  }
  for (size_t i = 0; i < commandDedupCount_; ++i) {
    if (strcmp(recentCommandIds_[i], commandId) == 0) {
      return true;
    }
  }
  return false;
}

void CazkaAwsIoT::rememberCommandId(const char* commandId) {
  if (commandId == nullptr || commandId[0] == '\0') {
    return;
  }
  snprintf(recentCommandIds_[commandDedupHead_],
           sizeof(recentCommandIds_[commandDedupHead_]),
           "%s", commandId);
  commandDedupHead_ = (commandDedupHead_ + 1) % COMMAND_DEDUP_CAPACITY;
  if (commandDedupCount_ < COMMAND_DEDUP_CAPACITY) {
    ++commandDedupCount_;
  }
}

void CazkaAwsIoT::staticMqttCallback(char* topic, byte* payload, unsigned int length) {
  if (s_instance_ != nullptr) {
    s_instance_->handleMqttMessage(topic, payload, length);
  }
}

void CazkaAwsIoT::handleMqttMessage(char* topic, byte* payload, unsigned int length) {
  if (topic == nullptr || payload == nullptr || length == 0) {
    return;
  }

  Serial.printf("[MQTT RECEIVE] Topic: %s | Bytes: %u\n", topic, length);
  Serial.print("[MQTT PAYLOAD] ");
  Serial.write(payload, length);
  Serial.println();

  JsonDocument doc;
  DeserializationError err = deserializeJson(doc, payload, length);
  if (err) {
    Serial.printf("[AWS IoT] Gagal parse JSON downlink (%s): %s\n", topic, err.c_str());
    return;
  }

  if (strcmp(topic, topics_.downCommand()) == 0) {
    CommandMessage cmd;
    if (!parseCommand(doc, cmd)) {
      Serial.println("[AWS IoT] Payload command tidak memiliki key 'action'.");
      return;
    }

    // Deduplikasi commandId (abaikan QoS 1 redelivery)
    if (cmd.commandId[0] != '\0') {
      if (isDuplicateCommandId(cmd.commandId)) {
        Serial.printf("[AWS IoT] Command duplikat diabaikan: commandId=%s\n", cmd.commandId);
        return;
      }
      rememberCommandId(cmd.commandId);
    }

    if (commandCb_) {
      commandCb_(cmd, doc);
    }
  } else if (strcmp(topic, topics_.downDisplay()) == 0) {
    DisplayMessage disp;
    if (parseDisplay(doc, disp)) {
      if (displayCb_) {
        displayCb_(disp, doc);
      }
    } else {
      Serial.println("[AWS IoT] Payload display kosong/tidak valid.");
    }
  }
}

bool CazkaAwsIoT::publishTapHash(const char* cardUidHash,
                                 double currentEnergyWh,
                                 const char* explicitIdempotencyKey) {
  if (cardUidHash == nullptr || cardUidHash[0] == '\0') {
    return false;
  }
  if (!isConnected()) {
    Serial.printf("[MQTT PUBLISH] Topic: %s | SKIPPED (MQTT belum terhubung, state=%s)\n",
                  topics_.isValid() ? topics_.upTap() : "-",
                  stateName());
    return false;
  }

  time_t nowEpoch = isTimeSynced() ? time(nullptr) : 0;
  char idempKey[100];
  if (explicitIdempotencyKey != nullptr && explicitIdempotencyKey[0] != '\0') {
    snprintf(idempKey, sizeof(idempKey), "%s", explicitIdempotencyKey);
  } else {
    buildTapIdempotencyKey(topics_.deviceId(), nowEpoch, millis(), ++tapCounter_,
                           idempKey, sizeof(idempKey));
  }

  TapPayload payload;
  payload.deviceId        = topics_.deviceId();
  payload.cardUidHash     = cardUidHash;
  payload.idempotencyKey  = idempKey;
  payload.currentEnergyWh = (isfinite(currentEnergyWh) && currentEnergyWh >= 0.0) ? currentEnergyWh : 0.0;
  payload.occurredEpoch   = nowEpoch;

  char buffer[512];
  size_t len = serializeTap(payload, buffer, sizeof(buffer));
  if (len == 0) {
    Serial.printf("[MQTT PUBLISH] Topic: %s | GAGAL (serialize JSON gagal)\n", topics_.upTap());
    return false;
  }

  // MQTT-01: Retained = false (PubSubClient publishes at QoS 0; idempotencyKey protects retries)
  bool ok = mqttClient_.publish(topics_.upTap(), buffer, false);
  Serial.printf("[MQTT PUBLISH] Topic: %s | Retained: FALSE | Status: %s\n",
                topics_.upTap(), ok ? "OK" : "GAGAL");
  Serial.printf("[MQTT PAYLOAD] %s\n", buffer);
  return ok;
}

bool CazkaAwsIoT::publishHardwareState(bool doorClosed,
                                       bool isLocked,
                                       bool relayOn,
                                       HardwareTriggerEvent triggerEvent,
                                       bool hasInitialMeterWh,
                                       double initialMeterWh) {
  if (!isConnected()) {
    Serial.printf("[MQTT PUBLISH] Topic: %s | SKIPPED (MQTT belum terhubung, state=%s)\n",
                  topics_.isValid() ? topics_.upHardwareState() : "-",
                  stateName());
    return false;
  }

  HardwareStatePayload payload;
  payload.deviceId          = topics_.deviceId();
  payload.triggerEvent      = triggerEvent;
  payload.doorClosed        = doorClosed;
  payload.locked            = isLocked;
  payload.relayOn           = relayOn;
  payload.hasInitialMeterWh = hasInitialMeterWh;
  payload.initialMeterWh    = initialMeterWh;
  payload.occurredEpoch     = isTimeSynced() ? time(nullptr) : 0;

  char buffer[384];
  size_t len = serializeHardwareState(payload, buffer, sizeof(buffer));
  if (len == 0) {
    Serial.printf("[MQTT PUBLISH] Topic: %s | GAGAL (serialize JSON gagal)\n",
                  topics_.upHardwareState());
    return false;
  }

  // MQTT-02: Retained = true (sesuai kontrak Core Service)
  bool ok = mqttClient_.publish(topics_.upHardwareState(), buffer, config_.retainHardwareState);
  Serial.printf("[MQTT PUBLISH] Topic: %s | Retained: %s | Status: %s\n",
                topics_.upHardwareState(),
                config_.retainHardwareState ? "TRUE" : "FALSE",
                ok ? "OK" : "GAGAL");
  Serial.printf("[MQTT PAYLOAD] %s\n", buffer);
  return ok;
}

bool CazkaAwsIoT::publishTelemetry(double voltageV,
                                   double currentA,
                                   double powerW,
                                   double energyWh,
                                   TelemetryReadingType readingType,
                                   const char* sessionId) {
  if (!configured_) {
    return false;
  }

  // Guard NaN, Inf, negatif, dan PostgreSQL CHECK constraints
  if (!isValidTelemetrySample(voltageV, currentA, powerW, energyWh)) {
    Serial.println("[MQTT PUBLISH] Telemetry diabaikan (nilai PZEM tidak valid / out-of-range).");
    return false;
  }

  TelemetryPayload payload;
  snprintf(payload.deviceId, sizeof(payload.deviceId), "%s", topics_.deviceId());
  if (sessionId != nullptr && sessionId[0] != '\0') {
    snprintf(payload.sessionId, sizeof(payload.sessionId), "%s", sessionId);
  } else {
    payload.sessionId[0] = '\0';
  }
  payload.voltageV      = voltageV;
  payload.currentA      = currentA;
  payload.powerW        = powerW;
  payload.energyWh      = energyWh;
  payload.readingType   = readingType;
  payload.recordedEpoch = isTimeSynced() ? time(nullptr) : 0;

  if (!isConnected()) {
    if (config_.enableOfflineTelemetry) {
      enqueueTelemetry(payload);
      Serial.printf("[MQTT PUBLISH] Topic: %s | QUEUED offline (antrean=%u)\n",
                    topics_.upTelemetry(), static_cast<unsigned int>(queueCount_));
    }
    return false;
  }

  char buffer[384];
  size_t len = serializeTelemetry(payload, buffer, sizeof(buffer));
  if (len == 0) {
    Serial.printf("[MQTT PUBLISH] Topic: %s | GAGAL (serialize JSON gagal)\n",
                  topics_.upTelemetry());
    return false;
  }

  // MQTT-03: QoS 0, Retained = false
  bool ok = mqttClient_.publish(topics_.upTelemetry(), buffer, false);
  Serial.printf("[MQTT PUBLISH] Topic: %s | Type: %s | Retained: FALSE | Status: %s\n",
                topics_.upTelemetry(), readingTypeToString(readingType), ok ? "OK" : "GAGAL");
  Serial.printf("[MQTT PAYLOAD] %s\n", buffer);
  if (!ok && config_.enableOfflineTelemetry) {
    enqueueTelemetry(payload);
  }
  return ok;
}

void CazkaAwsIoT::enqueueTelemetry(const TelemetryPayload& item) {
  size_t idx = (queueHead_ + queueCount_) % OFFLINE_TELEMETRY_CAPACITY;
  if (queueCount_ == OFFLINE_TELEMETRY_CAPACITY) {
    queueHead_ = (queueHead_ + 1) % OFFLINE_TELEMETRY_CAPACITY;
  } else {
    ++queueCount_;
  }
  telemetryQueue_[idx] = item;
}

void CazkaAwsIoT::flushOneQueuedTelemetry() {
  if (queueCount_ == 0 || !isConnected()) {
    return;
  }

  const TelemetryPayload& item = telemetryQueue_[queueHead_];
  char buffer[384];
  size_t len = serializeTelemetry(item, buffer, sizeof(buffer));
  if (len > 0) {
    bool ok = mqttClient_.publish(topics_.upTelemetry(), buffer, false);
    Serial.printf("[MQTT PUBLISH] Topic: %s (flush offline) | Type: %s | Status: %s\n",
                  topics_.upTelemetry(), readingTypeToString(item.readingType), ok ? "OK" : "GAGAL");
    Serial.printf("[MQTT PAYLOAD] %s\n", buffer);
    if (ok) {
      queueHead_ = (queueHead_ + 1) % OFFLINE_TELEMETRY_CAPACITY;
      --queueCount_;
    }
  } else {
    queueHead_ = (queueHead_ + 1) % OFFLINE_TELEMETRY_CAPACITY;
    --queueCount_;
  }
}

const char* CazkaAwsIoT::stateName() const {
  switch (state_) {
    case AwsConnectionState::UNCONFIGURED: return "UNCONFIGURED";
    case AwsConnectionState::WAIT_WIFI:    return "WAIT_WIFI";
    case AwsConnectionState::WAIT_NTP:     return "WAIT_NTP";
    case AwsConnectionState::WAIT_MQTT:    return "WAIT_MQTT";
    case AwsConnectionState::CONNECTED:    return "CONNECTED";
    default:                               return "UNKNOWN";
  }
}

void CazkaAwsIoT::printStatus() const {
  Serial.printf("AWS IoT   : %s | Client: %s | Device: %s | Queue: %u\n",
                stateName(),
                topics_.isValid() ? topics_.thingName() : "-",
                topics_.isValid() ? topics_.deviceId() : "-",
                static_cast<unsigned int>(queueCount_));
  if (isConnected()) {
    Serial.printf("Sub Cmd   : %s\n", topics_.downCommand());
    Serial.printf("Sub Disp  : %s\n", topics_.downDisplay());
  }
}

}  // namespace cazka
