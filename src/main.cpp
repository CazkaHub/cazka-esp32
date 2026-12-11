#include <Arduino.h>
#include <Wire.h>
#include <SPI.h>
#include <WiFi.h>
#include <MFRC522.h>
#include <PZEM004Tv30.h>
#include <Adafruit_GFX.h>
#include <Adafruit_SSD1306.h>
#include "secrets.h"
#include <CazkaAwsIoT.h>

// ============================================================
// 1. KONFIGURASI LOGIKA RELAY & SOLENOID (UNTOUCHED)
// ============================================================
#define RELAY_AC_ACTIVE_LOW    false
#define SOLENOID_ACTIVE_LOW    false
#define RELAY_AC_OPENDRAIN     false

// Solenoid Door Lock 12V Fail-Secure (terpasang di terminal COM & NO):
// Relay OFF (tanpa 12V) = LOCKED | Relay ON (dialiri 12V) = UNLOCKED
#define SOLENOID_FAIL_SECURE   true

// ============================================================
// 2. PEMETAAN PIN ESP32 (UNTOUCHED)
// ============================================================
#define PIN_PZEM_RX       16  // RX2 ESP32 -> TX PZEM-004T
#define PIN_PZEM_TX       17  // TX2 ESP32 -> RX PZEM-004T
#define PIN_RFID_SS       5   // SDA/SS MFRC522
#define PIN_RFID_RST      4   // RST MFRC522
#define PIN_REED_SWITCH   27  // Magnetic Reed Switch MC-38 (INPUT_PULLUP)
#define PIN_RELAY_AC      26  // Relay #1 Stopkontak AC 220V (COM & NO)
#define PIN_SOLENOID      25  // Relay #2 Solenoid 12V (COM & NO)
#define PIN_OLED_SDA      21  // SDA OLED SSD1306
#define PIN_OLED_SCL      22  // SCL OLED SSD1306
#define PIN_BUZZER        33  // Active Buzzer 5V

// ============================================================
// 3. KONFIGURASI TIMEOUT, DEBOUNCE & OLED
// ============================================================
// WIFI_SSID, WIFI_PASSWORD, AWS_IOT_ENDPOINT, THINGNAME, & certs dari include/secrets.h
const unsigned long RFID_DEBOUNCE_MS          = 2500;  // 2.5 detik cegah spam tap
const unsigned long DOOR_DEBOUNCE_MS          = 50;    // 50 ms filter mechanical bounce reed switch
const unsigned long DOOR_CLOSE_CONFIRM_MS     = 500;   // 500 ms konfirmasi pintu tertutup rapat
const unsigned long TIMEOUT_SOLENOID_HOLD_MS  = 10000; // 10 detik pengaman panas kumparan solenoid
const unsigned long TIMEOUT_CLOSE_DOOR_MS     = 60000; // 60 detik timeout pintu tutup (selaras CANCELLED_TIMEOUT)
const unsigned long TIMEOUT_OPEN_TAPOUT_MS    = 8000;  // 8 detik buka pintu setelah STOP_SESSION / ADMIN_UNLOCK
const unsigned long TELEMETRY_INTERVAL_MS     = 5000;  // 5 detik telemetry PERIODIC saat charging

#define SCREEN_WIDTH  128
#define SCREEN_HEIGHT 64
#define OLED_ADDR     0x3C

// ============================================================
// 4. OBJEK PERANGKAT & VARIABEL STATE MACHINE
// ============================================================
Adafruit_SSD1306 display(SCREEN_WIDTH, SCREEN_HEIGHT, &Wire, -1);
MFRC522 rfid(PIN_RFID_SS, PIN_RFID_RST);
PZEM004Tv30 pzem(Serial2, PIN_PZEM_RX, PIN_PZEM_TX);
cazka::CazkaAwsIoT awsIoT;

enum LockerState {
  STATE_IDLE,
  STATE_WAITING_FOR_DOOR_CLOSE,
  STATE_CHARGING,
  STATE_WAIT_TAP_OUT_OPEN,
  STATE_OUT_OF_SERVICE
};

LockerState currentState = STATE_IDLE;

// Identitas sesi aktif dari Core Service (MQTT-04 START_SESSION)
char   activeSessionId[64]     = {0};
char   lastCardHashPrefix[16]  = "-";
bool   doorWasOpened           = false;
double initialMeterWh          = 0.0;

// Timer non-blocking
unsigned long chargingStartMs         = 0;
unsigned long stateStartMs            = 0;
unsigned long doorCloseConfirmStartMs = 0;
unsigned long lastDisplayUpdateMs     = 0;
unsigned long lastMonitorMs           = 0;
unsigned long lastAlarmMs             = 0;
unsigned long lastRfidReadMs          = 0;
unsigned long lastTelemetryMs         = 0;
unsigned long displayOverlayUntilMs   = 0;

// Debounce reed switch (non-blocking)
bool          rawDoorSample           = true;
bool          debouncedDoorClosed     = true;
unsigned long lastDoorBounceMs        = 0;

// Buzzer non-blocking
int           buzzerRemainingBeeps    = 0;
unsigned long buzzerPhaseEndMs        = 0;
unsigned long buzzerOnDurationMs      = 100;
bool          buzzerActiveHigh        = false;

// Status hardware
bool oledOnline       = false;
bool rfidOnline       = false;
bool pzemOnline       = false;
bool relayAcState     = false;
bool solenoidLocked   = true;

// Pembacaan PZEM-004T V3.0
float  pzemVolt       = 0.0f;
float  pzemAmp        = 0.0f;
float  pzemWatt       = 0.0f;
float  pzemFreq       = 0.0f;
float  pzemPF         = 0.0f;
double pzemEnergyWh   = 0.0;  // Cumulative meter PZEM dalam Wh (kWh * 1000)
bool   pzemEnergyValid = false;

// Helper durasi aman: selalu baca millis() terbaru & tahan underflow/rollover
inline unsigned long elapsedMs(unsigned long startMs) {
  long diff = static_cast<long>(millis() - startMs);
  return (diff > 0) ? static_cast<unsigned long>(diff) : 0UL;
}

// ============================================================
// 5. FUNGSI KONTROL AKTUATOR & SENSOR (DRIVERS UNTOUCHED)
// ============================================================
void setRelayAC(bool on) {
  relayAcState = on;
  if (RELAY_AC_OPENDRAIN && RELAY_AC_ACTIVE_LOW) {
    if (on) {
      pinMode(PIN_RELAY_AC, OUTPUT);
      digitalWrite(PIN_RELAY_AC, LOW);
    } else {
      pinMode(PIN_RELAY_AC, INPUT);
    }
  } else {
    pinMode(PIN_RELAY_AC, OUTPUT);
    digitalWrite(PIN_RELAY_AC, RELAY_AC_ACTIVE_LOW ? (on ? LOW : HIGH) : (on ? HIGH : LOW));
  }
}

void setSolenoidLock(bool lock) {
  solenoidLocked = lock;
  bool relayOn = SOLENOID_FAIL_SECURE ? !lock : lock;
  digitalWrite(PIN_SOLENOID, SOLENOID_ACTIVE_LOW ? (relayOn ? LOW : HIGH) : (relayOn ? HIGH : LOW));
}

bool isDoorClosed() {
  return digitalRead(PIN_REED_SWITCH) == LOW;
}

void triggerBeep(int count, unsigned long durationMs = 100) {
  if (count <= 0) return;
  buzzerRemainingBeeps = count;
  buzzerOnDurationMs   = durationMs;
  buzzerActiveHigh     = true;
  digitalWrite(PIN_BUZZER, HIGH);
  buzzerPhaseEndMs     = millis() + durationMs;
}

void updateBuzzer() {
  if (buzzerRemainingBeeps <= 0 && !buzzerActiveHigh) {
    return;
  }
  unsigned long now = millis();
  if (static_cast<long>(now - buzzerPhaseEndMs) < 0) {
    return;
  }

  if (buzzerActiveHigh) {
    digitalWrite(PIN_BUZZER, LOW);
    buzzerActiveHigh = false;
    --buzzerRemainingBeeps;
    if (buzzerRemainingBeeps > 0) {
      buzzerPhaseEndMs = now + 80;
    }
  } else if (buzzerRemainingBeeps > 0) {
    digitalWrite(PIN_BUZZER, HIGH);
    buzzerActiveHigh = true;
    buzzerPhaseEndMs = now + buzzerOnDurationMs;
  }
}

// Otomatis pulihkan MFRC522 jika hang / antena mati akibat gangguan EMI relay
void ensureRfidReady() {
  byte ver = rfid.PCD_ReadRegister(MFRC522::VersionReg);
  byte tx  = rfid.PCD_ReadRegister(MFRC522::TxControlReg);
  rfidOnline = (ver != 0x00 && ver != 0xFF);

  if (!rfidOnline || (tx & 0x03) != 0x03) {
    rfid.PCD_Init();
    delay(10);
    ver = rfid.PCD_ReadRegister(MFRC522::VersionReg);
    rfidOnline = (ver != 0x00 && ver != 0xFF);
  }
}

void readPzemData() {
  float v = pzem.voltage();
  // Cek langsung di awal agar tidak kena 6x timeout jika PZEM sedang offline
  if (isnan(v) || !isfinite(v) || v < 0.0f) {
    pzemOnline = false;
    pzemVolt = pzemAmp = pzemWatt = pzemFreq = pzemPF = 0.0f;
    return;
  }

  float a  = pzem.current();
  float w  = pzem.power();
  float e  = pzem.energy();  // kWh kumulatif dari PZEM-004T
  float f  = pzem.frequency();
  float pf = pzem.pf();

  pzemOnline = true;
  pzemVolt = v;
  pzemAmp  = (isnan(a)  || !isfinite(a)  || a  < 0.0f) ? 0.0f : a;
  pzemWatt = (isnan(w)  || !isfinite(w)  || w  < 0.0f) ? 0.0f : w;
  pzemFreq = (isnan(f)  || !isfinite(f)  || f  < 0.0f) ? 0.0f : f;
  pzemPF   = (isnan(pf) || !isfinite(pf) || pf < 0.0f) ? 0.0f : pf;

  if (!isnan(e) && isfinite(e) && e >= 0.0f) {
    double wh = static_cast<double>(e) * 1000.0;
    // Pastikan cumulative meter tidak pernah mundur dari initialMeterWh
    if (!pzemEnergyValid || wh >= pzemEnergyWh) {
      pzemEnergyWh    = wh;
      pzemEnergyValid = true;
    }
  }
}

double getCumulativeEnergyWh() {
  if (pzemOnline && pzemEnergyValid && isfinite(pzemEnergyWh) && pzemEnergyWh >= 0.0) {
    return pzemEnergyWh;
  }
  return (isfinite(initialMeterWh) && initialMeterWh >= 0.0) ? initialMeterWh : 0.0;
}

void resetSessionEnergyMeter() {
  if (pzem.resetEnergy()) {
    Serial.println(">>> [PZEM] Energi PZEM berhasil di-reset ke 0.00 Wh untuk sesi baru.");
  } else {
    Serial.println(">>> [PZEM] Peringatan: pzem.resetEnergy() gagal/tidak merespons.");
  }
  pzemEnergyWh    = 0.0;
  pzemEnergyValid = false;
  initialMeterWh  = 0.0;
}

// Membaca kartu RFID dan langsung mengembalikan SHA-256 hex lowercase (NEVER log raw UID)
bool readRfidHash(char* outHashHex, size_t outSize) {
  if (outHashHex == nullptr || outSize < 65) return false;
  if (millis() - lastRfidReadMs < RFID_DEBOUNCE_MS) return false;
  if (!rfid.PICC_IsNewCardPresent() || !rfid.PICC_ReadCardSerial()) {
    return false;
  }

  // Format raw UID sementara di stack, langsung hash SHA-256, lalu bersihkan
  char rawUid[32] = {0};
  size_t pos = 0;
  for (byte i = 0; i < rfid.uid.size && (pos + 2) < sizeof(rawUid); i++) {
    snprintf(rawUid + pos, sizeof(rawUid) - pos, "%02X", rfid.uid.uidByte[i]);
    pos += 2;
  }

  rfid.PICC_HaltA();
  rfid.PCD_StopCrypto1();
  lastRfidReadMs = millis();

  bool hashed = cazka::sha256Hex(rawUid, outHashHex, outSize);
  memset(rawUid, 0, sizeof(rawUid)); // Hapus raw UID dari memori stack segera

  if (!hashed) {
    return false;
  }

  snprintf(lastCardHashPrefix, sizeof(lastCardHashPrefix), "%.8s...", outHashHex);
  Serial.printf("\n>>> [EVENT RFID] Kartu terdeteksi (hash=%s)\n", lastCardHashPrefix);
  return true;
}

// ============================================================
// 6. MONITORING & DIAGNOSTIC SERIAL MONITOR
// ============================================================
const char* getStateName(LockerState st) {
  switch (st) {
    case STATE_IDLE:                   return "IDLE";
    case STATE_WAITING_FOR_DOOR_CLOSE: return "WAITING_FOR_DOOR_CLOSE";
    case STATE_CHARGING:               return "CHARGING";
    case STATE_WAIT_TAP_OUT_OPEN:      return "WAIT_TAP_OUT_OPEN";
    case STATE_OUT_OF_SERVICE:         return "OUT_OF_SERVICE";
    default:                           return "UNKNOWN";
  }
}

void runHardwareSelfTest() {
  Serial.println("\n================================================");
  Serial.println("      DIAGNOSTIC / CEK HARDWARE SMART LOCKER    ");
  Serial.println("================================================");

  Wire.beginTransmission(OLED_ADDR);
  oledOnline = (Wire.endTransmission() == 0);
  Serial.printf("1. OLED SSD1306 (I2C 0x%02X) : %s\n",
                OLED_ADDR, oledOnline ? "[OK]" : "[GAGAL] Cek SDA(21), SCL(22), 3V3");

  byte rfidVer = rfid.PCD_ReadRegister(MFRC522::VersionReg);
  rfidOnline = (rfidVer != 0x00 && rfidVer != 0xFF);
  if (rfidOnline) {
    Serial.printf("2. RFID MFRC522 (SPI)      : [OK] (Chip Version: 0x%02X)\n", rfidVer);
  } else {
    Serial.println("2. RFID MFRC522 (SPI)      : [GAGAL] Cek SS(5), SCK(18), MOSI(23), MISO(19), RST(4), 3V3");
  }

  readPzemData();
  if (pzemOnline) {
    Serial.printf("3. PZEM-004T V3.0 (UART2)  : [OK] (%.1fV | %.1fHz | %.2fWh)\n",
                  pzemVolt, pzemFreq, pzemEnergyWh);
  } else {
    Serial.println("3. PZEM-004T V3.0 (UART2)  : [OFFLINE] Pastikan AC 220V masuk & RX(17)/TX(16) benar");
  }

  bool closed = isDoorClosed();
  Serial.printf("4. Reed Switch (GPIO 27)   : [OK] Pintu: %s (%s)\n",
                closed ? "TERTUTUP" : "TERBUKA", closed ? "LOW" : "HIGH");

  if (WiFi.status() == WL_CONNECTED) {
    Serial.println("5. WiFi                    : [OK] IP " + WiFi.localIP().toString());
  } else {
    Serial.println("5. WiFi                    : [CONNECTING] Non-blocking retry aktif");
  }
  Serial.printf("6. AWS IoT Core (MQTTS)    : [%s] Device: %s\n",
                awsIoT.stateName(),
                awsIoT.topics().isValid() ? awsIoT.topics().deviceId() : "-");

  Serial.println("------------------------------------------------");
  Serial.println("Perintah Tes via Serial Monitor (ketik + Enter):");
  Serial.println("  [1] Toggle Tes Relay AC (GPIO 26 - butuh pintu CLOSED)");
  Serial.println("  [2] Toggle Tes Solenoid (GPIO 25: LOCK/UNLOCK)");
  Serial.println("  [3] Tes Bunyi Buzzer    (GPIO 33)");
  Serial.println("  [r] Jalankan Ulang Cek Hardware");
  Serial.println("================================================\n");
}

void printSensorMonitor() {
  ensureRfidReady();
  Serial.println("---------------- MONITOR SENSOR ----------------");
  Serial.printf("State     : %s | Session: %s\n",
                getStateName(currentState),
                activeSessionId[0] ? activeSessionId : "-");
  Serial.printf("OLED      : %s\n", oledOnline ? "OK" : "GAGAL");
  Serial.printf("RFID      : %s | Hash Terakhir: %s\n",
                rfidOnline ? "OK" : "GAGAL", lastCardHashPrefix);
  Serial.printf("Pintu     : %s (GPIO27=%d)\n",
                debouncedDoorClosed ? "CLOSED" : "OPEN", digitalRead(PIN_REED_SWITCH));
  if (pzemOnline) {
    Serial.printf("PZEM-004T : OK | %.2fV | %.3fA | %.2fW | %.2fWh | %.1fHz | PF:%.2f\n",
                  pzemVolt, pzemAmp, pzemWatt, pzemEnergyWh, pzemFreq, pzemPF);
  } else {
    Serial.println("PZEM-004T : OFFLINE / AC 220V BELUM MASUK");
  }
  Serial.printf("Aktuator  : Relay AC [%s] | Solenoid [%s]\n",
                relayAcState ? "ON" : "OFF",
                solenoidLocked ? "LOCKED" : "UNLOCKED");
  awsIoT.printStatus();
  Serial.println("------------------------------------------------");
}

// ============================================================
// 7. TAMPILAN OLED (NON-BLOCKING)
// ============================================================
void showMessage(const char* line1, const char* line2 = "", const char* line3 = "",
                 unsigned long holdMs = 0) {
  if (!oledOnline) return;
  display.clearDisplay();
  display.setTextColor(SSD1306_WHITE);
  display.setTextSize(1);
  display.setCursor(0, 6);
  display.println(line1 ? line1 : "");
  if (line2 != nullptr && line2[0] != '\0') {
    display.setCursor(0, 24);
    display.println(line2);
  }
  if (line3 != nullptr && line3[0] != '\0') {
    display.setCursor(0, 42);
    display.println(line3);
  }
  display.display();

  if (holdMs > 0) {
    displayOverlayUntilMs = millis() + holdMs;
  } else {
    displayOverlayUntilMs = 0;
  }
}

void renderIdleScreen() {
  if (!oledOnline) return;
  display.clearDisplay();
  display.setTextColor(SSD1306_WHITE);
  display.setTextSize(1);
  display.setCursor(10, 2);
  display.println("CAZKA SMART LOCKER");
  display.drawLine(0, 13, 127, 13, SSD1306_WHITE);

  display.setCursor(0, 20);
  display.println("Status: TERSEDIA");
  display.setCursor(0, 32);
  display.println("Tap Kartu utk Mulai");
  display.setCursor(0, 44);
  display.printf("Pintu : %s", debouncedDoorClosed ? "Tertutup" : "Terbuka");
  display.setCursor(0, 55);
  display.printf("Cloud : %s", awsIoT.isConnected() ? "ONLINE" : awsIoT.stateName());
  display.display();
}

void renderChargingScreen(unsigned long elapsedSec) {
  if (!oledOnline) return;
  int mins = static_cast<int>(elapsedSec / 60);
  int secs = static_cast<int>(elapsedSec % 60);
  double deltaWh = (pzemEnergyValid && pzemEnergyWh >= initialMeterWh)
                       ? (pzemEnergyWh - initialMeterWh)
                       : 0.0;

  display.clearDisplay();
  display.setTextColor(SSD1306_WHITE);
  display.setTextSize(1);
  display.setCursor(0, 0);
  display.println("CHARGING [LOCKED]");
  display.drawLine(0, 10, 127, 10, SSD1306_WHITE);

  display.setCursor(0, 14);
  display.printf("%.0fV | %.2fA | %.1fW", pzemVolt, pzemAmp, pzemWatt);

  display.setCursor(0, 26);
  display.printf("Energi: %.2f Wh", deltaWh);

  display.setCursor(0, 38);
  display.printf("Durasi: %02d:%02d", mins, secs);

  display.setCursor(0, 52);
  display.println("Tap Kartu utk Selesai");
  display.display();
}

void renderOutOfServiceScreen(const char* detail = "") {
  showMessage("OUT OF SERVICE",
              "Loker sedang dalam",
              (detail != nullptr && detail[0] != '\0') ? detail : "perawatan teknisi.");
}

// ============================================================
// 8. HELPER HARDWARE STATE & INTERLOCK KESELAMATAN (NON-NEGOTIABLE)
// ============================================================
void publishCurrentHardwareState(cazka::HardwareTriggerEvent trigger,
                                 bool includeInitialMeter = false,
                                 double meterWh = 0.0) {
  awsIoT.publishHardwareState(
      debouncedDoorClosed,
      solenoidLocked,
      relayAcState,
      trigger,
      includeInitialMeter,
      meterWh);
}

void clearActiveSession() {
  activeSessionId[0] = '\0';
}

// Aturan keselamatan lokal wajib: relay TIDAK PERNAH boleh ON jika pintu OPEN,
// solenoid UNLOCKED, atau mode OUT_OF_SERVICE.
void enforceHardwareSafetyInterlocks() {
  bool unsafeForPower = (!debouncedDoorClosed) ||
                        (!solenoidLocked) ||
                        (currentState == STATE_OUT_OF_SERVICE);
  if (unsafeForPower && relayAcState) {
    setRelayAC(false);
    Serial.println(">>> [SAFETY INTERLOCK] Relay AC diputus paksa (pintu terbuka / tidak terkunci / OOS)!");
    publishCurrentHardwareState(
        !debouncedDoorClosed
            ? cazka::HardwareTriggerEvent::DOOR_OPENED
            : cazka::HardwareTriggerEvent::RELAY_CHANGED);
  }
}

void handleSerialCommands() {
  if (!Serial.available()) return;
  char cmd = Serial.read();
  if (cmd == '\n' || cmd == '\r') return;

  if (cmd == '1') {
    if (!relayAcState && (!debouncedDoorClosed || !solenoidLocked || currentState == STATE_OUT_OF_SERVICE)) {
      Serial.println(">>> [TES] Ditolak oleh Safety Interlock (pintu harus CLOSED, LOCKED, dan bukan OOS).");
    } else {
      setRelayAC(!relayAcState);
      Serial.printf(">>> [TES] Relay AC diubah ke: %s\n", relayAcState ? "ON" : "OFF");
      publishCurrentHardwareState(cazka::HardwareTriggerEvent::RELAY_CHANGED);
    }
  } else if (cmd == '2') {
    if (solenoidLocked && relayAcState) {
      setRelayAC(false); // Pastikan relay OFF sebelum unlock
    }
    setSolenoidLock(!solenoidLocked);
    Serial.printf(">>> [TES] Solenoid diubah ke: %s\n",
                  solenoidLocked ? "LOCKED" : "UNLOCKED");
    publishCurrentHardwareState(cazka::HardwareTriggerEvent::LOCK_CHANGED);
  } else if (cmd == '3') {
    Serial.println(">>> [TES] Membunyikan Buzzer...");
    triggerBeep(2, 150);
  } else if (cmd == 'r' || cmd == 'R') {
    runHardwareSelfTest();
  }
}

// ============================================================
// 9. INTEGRASI AWS IOT CORE (MQTT-01..05 HANDLERS)
// ============================================================
void handleCommandMessage(const cazka::CommandMessage& msg) {
  Serial.printf(">>> [MQTT-04 COMMAND] commandId=%s | action=%s | sessionId=%s\n",
                msg.commandId,
                msg.actionRaw,
                msg.hasSessionId ? msg.sessionId : "null");

  switch (msg.action) {
    case cazka::CommandAction::START_SESSION: {
      if (currentState == STATE_OUT_OF_SERVICE) {
        Serial.println(">>> [MQTT-04] START_SESSION diabaikan: perangkat sedang OUT_OF_SERVICE.");
        return;
      }

      if (msg.hasSessionId) {
        snprintf(activeSessionId, sizeof(activeSessionId), "%s", msg.sessionId);
      } else {
        clearActiveSession();
      }

      // Reset energi PZEM-004T kembali ke 0.00 Wh setiap memulai sesi baru
      resetSessionEnergyMeter();

      // Pastikan relay tetap OFF sampai pintu ditutup & terkunci
      setRelayAC(false);
      setSolenoidLock(false); // UNLOCK agar user memasukkan charger
      doorWasOpened           = !debouncedDoorClosed;
      stateStartMs            = millis();
      doorCloseConfirmStartMs = 0;
      currentState            = STATE_WAITING_FOR_DOOR_CLOSE;

      triggerBeep(1, 150);
      showMessage("PINTU TERBUKA", "Masukkan charger lalu", "tutup pintu loker!");
      publishCurrentHardwareState(cazka::HardwareTriggerEvent::LOCK_CHANGED);
      break;
    }

    case cazka::CommandAction::STOP_SESSION: {
      // 1. Segera matikan relay AC
      bool relayWasOn = relayAcState;
      setRelayAC(false);

      // 2. Tangkap final snapshot PZEM & kirim MQTT-03 ENERGY_FINAL
      readPzemData();
      if (pzemOnline) {
        awsIoT.publishTelemetry(
            pzemVolt,
            pzemAmp,
            pzemWatt,
            getCumulativeEnergyWh(),
            cazka::TelemetryReadingType::ENERGY_FINAL,
            activeSessionId[0] ? activeSessionId : nullptr);
      }

      // 3. Buka solenoid agar pengguna mengambil perangkat
      setSolenoidLock(false);
      publishCurrentHardwareState(
          relayWasOn
              ? cazka::HardwareTriggerEvent::RELAY_CHANGED
              : cazka::HardwareTriggerEvent::LOCK_CHANGED);

      // 4. Bersihkan sesi & masuk menunggu pintu dibuka (max 8 detik)
      clearActiveSession();
      stateStartMs = millis();
      currentState = STATE_WAIT_TAP_OUT_OPEN;
      triggerBeep(2, 150);
      break;
    }

    case cazka::CommandAction::ADMIN_UNLOCK: {
      bool relayWasOn = relayAcState;
      setRelayAC(false);
      setSolenoidLock(false);

      publishCurrentHardwareState(
          relayWasOn
              ? cazka::HardwareTriggerEvent::RELAY_CHANGED
              : cazka::HardwareTriggerEvent::LOCK_CHANGED);

      clearActiveSession();
      stateStartMs = millis();
      currentState = STATE_WAIT_TAP_OUT_OPEN;
      triggerBeep(2, 150);
      showMessage("ADMIN UNLOCK", "Pintu dibuka petugas", "Silakan ambil HP.", 5000);
      break;
    }

    case cazka::CommandAction::SET_OUT_OF_SERVICE: {
      bool actuatorChanged = relayAcState || !solenoidLocked;
      setRelayAC(false);
      setSolenoidLock(true);
      clearActiveSession();
      currentState = STATE_OUT_OF_SERVICE;

      renderOutOfServiceScreen();
      if (actuatorChanged) {
        publishCurrentHardwareState(cazka::HardwareTriggerEvent::RELAY_CHANGED);
      }
      break;
    }

    case cazka::CommandAction::SET_ACTIVE: {
      bool actuatorChanged = relayAcState || !solenoidLocked;
      setRelayAC(false);
      setSolenoidLock(true);
      clearActiveSession();
      currentState = STATE_IDLE;

      renderIdleScreen();
      if (actuatorChanged) {
        publishCurrentHardwareState(cazka::HardwareTriggerEvent::LOCK_CHANGED);
      }
      break;
    }

    default:
      Serial.printf(">>> [MQTT-04 COMMAND] Action tidak dikenali: %s\n", msg.actionRaw);
      break;
  }
}

void handleDisplayMessage(const cazka::DisplayMessage& msg) {
  Serial.printf(">>> [MQTT-05 DISPLAY] screenType=%s | title=%s | msg=%s\n",
                msg.screenTypeRaw, msg.title, msg.message);

  switch (msg.screenType) {
    case cazka::DisplayScreenType::IDLE_AVAILABLE:
      displayOverlayUntilMs = 0;
      if (currentState == STATE_IDLE) {
        renderIdleScreen();
      } else {
        showMessage(msg.title[0] ? msg.title : "TERSEDIA", msg.message);
      }
      break;

    case cazka::DisplayScreenType::CHARGING_IN_PROGRESS:
      showMessage(msg.title[0] ? msg.title : "CHARGING", msg.message, "", 3000);
      break;

    case cazka::DisplayScreenType::TAP_OUT_SUMMARY:
      if (msg.data.hasBillingSummary) {
        Serial.printf("    [STRUK] Durasi: %lds | Energi: %.2f Wh\n",
                      msg.data.durationSeconds, msg.data.totalEnergyWh);
        Serial.printf("    [STRUK] Base: Rp %ld | Sewa: Rp %ld | Energi: Rp %ld\n",
                      msg.data.baseCostRp, msg.data.rentalCostRp, msg.data.energyCostRp);
        Serial.printf("    [STRUK] TOTAL: Rp %ld | Sisa Saldo: Rp %ld\n",
                      msg.data.totalCostRp, msg.data.remainingBalanceRp);

        char line2[32];
        char line3[32];
        snprintf(line2, sizeof(line2), "Total: Rp %ld", msg.data.totalCostRp);
        snprintf(line3, sizeof(line3), "Sisa : Rp %ld", msg.data.remainingBalanceRp);
        showMessage(msg.title[0] ? msg.title : "TERIMA KASIH", line2, line3, 12000);
      } else {
        showMessage(msg.title[0] ? msg.title : "TERIMA KASIH", msg.message, "", 12000);
      }
      break;

    case cazka::DisplayScreenType::ERROR_MESSAGE:
      // Jika Tap Out ditolak (mis. saldo kurang / bukan pemilik), loker TETAP LOCKED & sesi TETAP ACTIVE
      triggerBeep(3, 100);
      if (msg.data.hasBalanceError) {
        char line2[32];
        char line3[32];
        snprintf(line2, sizeof(line2), "Kurang: Rp %ld", msg.data.shortfallAmountRp);
        snprintf(line3, sizeof(line3), "Butuh : Rp %ld", msg.data.requiredAmountRp);
        showMessage(msg.title[0] ? msg.title : "SALDO KURANG", line2, line3, 5000);
      } else {
        showMessage(msg.title[0] ? msg.title : "DITOLAK", msg.message, "", 5000);
      }
      break;

    case cazka::DisplayScreenType::OUT_OF_SERVICE:
      currentState = STATE_OUT_OF_SERVICE;
      enforceHardwareSafetyInterlocks();
      renderOutOfServiceScreen(msg.message);
      break;

    default:
      showMessage(msg.title, msg.message, "", 4000);
      break;
  }
}

void setupAwsIoT() {
  cazka::CazkaAwsConfig cfg;
  cfg.wifiSsid               = WIFI_SSID;
  cfg.wifiPassword           = WIFI_PASSWORD;
  cfg.endpoint               = AWS_IOT_ENDPOINT;
  cfg.port                   = AWS_IOT_PORT;
  cfg.thingName              = THINGNAME;
  cfg.certCa                 = AWS_CERT_CA;
  cfg.certCrt                = AWS_CERT_CRT;
  cfg.certPrivate            = AWS_CERT_PRIVATE;
  cfg.gmtOffsetSec           = 0;     // UTC untuk ISO-8601 timestamps
  cfg.mqttBufferSize         = 2048;  // Cukup untuk MQTT-05 TAP_OUT_SUMMARY lengkap
  cfg.reconnectBaseMs        = 3000;
  cfg.reconnectMaxMs         = 30000;
  cfg.enableOfflineTelemetry = true;
  cfg.retainHardwareState    = true; // Hindari disconnect rc=-3 jika AWS IoT Policy belum punya iot:RetainPublish

  // Boot / Reconnect Sequence: langsung publish MQTT-02 INITIAL_BOOT (retained=true)
  awsIoT.onConnected([]() {
    publishCurrentHardwareState(cazka::HardwareTriggerEvent::INITIAL_BOOT);
  });

  awsIoT.onCommand([](const cazka::CommandMessage& msg, const JsonDocument& /*doc*/) {
    handleCommandMessage(msg);
  });

  awsIoT.onDisplay([](const cazka::DisplayMessage& msg, const JsonDocument& /*doc*/) {
    handleDisplayMessage(msg);
  });

  awsIoT.begin(cfg);
}

// ============================================================
// 10. DEBOUNCE SENSOR PINTU (NON-BLOCKING)
// ============================================================
bool updateDebouncedDoorState() {
  bool sample = isDoorClosed();
  unsigned long now = millis();

  if (sample != rawDoorSample) {
    rawDoorSample    = sample;
    lastDoorBounceMs = now;
  }

  if ((now - lastDoorBounceMs) >= DOOR_DEBOUNCE_MS && sample != debouncedDoorClosed) {
    debouncedDoorClosed = sample;
    Serial.printf(">>> [EVENT PINTU] Pintu sekarang: %s\n",
                  debouncedDoorClosed ? "CLOSED (LOW)" : "OPEN (HIGH)");
    return true; // Ada transisi stabil
  }
  return false;
}

// ============================================================
// 11. SETUP (PERIPHERAL INIT SEQUENCE UNTOUCHED)
// ============================================================
void setup() {
  Serial.begin(115200);
  delay(500);

  // 1. Relay WAJIB inisialisasi OFF & Solenoid LOCKED sebelum apapun
  pinMode(PIN_REED_SWITCH, INPUT_PULLUP);
  pinMode(PIN_SOLENOID, OUTPUT);
  pinMode(PIN_BUZZER, OUTPUT);

  setRelayAC(false);
  setSolenoidLock(true);
  digitalWrite(PIN_BUZZER, LOW);

  rawDoorSample       = isDoorClosed();
  debouncedDoorClosed = rawDoorSample;
  lastDoorBounceMs    = millis();

  // 2. OLED SSD1306 (I2C)
  Wire.begin(PIN_OLED_SDA, PIN_OLED_SCL);
  oledOnline = display.begin(SSD1306_SWITCHCAPVCC, OLED_ADDR);
  if (oledOnline) {
    showMessage("CAZKA SMART LOCKER", "Menjalankan cek", "semua sensor...");
  }

  // 3. RFID MFRC522 (SPI)
  SPI.begin();
  rfid.PCD_Init();

  // 4. WiFi initial connect attempt (non-blocking retry dilanjutkan di awsIoT.loop())
  WiFi.mode(WIFI_STA);
  WiFi.setSleep(false);
  WiFi.begin(WIFI_SSID, WIFI_PASSWORD);
  unsigned long wifiStart = millis();
  while (WiFi.status() != WL_CONNECTED && millis() - wifiStart < 5000) {
    delay(250);
  }

  // 5. PZEM-004T V3.0 (UART2) & reset energi ke 0.00 Wh pada initial boot
  Serial2.begin(9600, SERIAL_8N1, PIN_PZEM_RX, PIN_PZEM_TX);
  delay(300);
  resetSessionEnergyMeter();

  // 6. AWS IoT Core mTLS & Self-Test
  setupAwsIoT();
  runHardwareSelfTest();

  triggerBeep(1, 120);
  renderIdleScreen();
}

// ============================================================
// 12. LOOP UTAMA (100% NON-BLOCKING STATE MACHINE)
// ============================================================
void loop() {
  unsigned long now = millis();

  updateBuzzer();
  handleSerialCommands();
  awsIoT.loop();

  // 1. Update sensor pintu ter-debounce & tegakkan safety interlock segera
  bool doorTransitioned = updateDebouncedDoorState();
  enforceHardwareSafetyInterlocks();

  if (doorTransitioned) {
    // Laporkan perubahan pintu ke Core Service (MQTT-02)
    // Untuk WAITING_FOR_DOOR_CLOSE -> DOOR_CLOSED ditangani terkoordinasi dengan aktivasi relay di bawah
    if (!(currentState == STATE_WAITING_FOR_DOOR_CLOSE && debouncedDoorClosed && doorWasOpened)) {
      publishCurrentHardwareState(
          debouncedDoorClosed
              ? cazka::HardwareTriggerEvent::DOOR_CLOSED
              : cazka::HardwareTriggerEvent::DOOR_OPENED);
    }
  }

  // 2. Monitor sensor periodik (tiap 3 detik)
  if (now - lastMonitorMs >= 3000) {
    lastMonitorMs = now;
    if (currentState != STATE_CHARGING) {
      readPzemData();
    }
    printSensorMonitor();
  }

  // 3. Baca RFID (SHA-256 hash only) -> kirim MQTT-01 ke Core Service
  //    TIDAK PERNAH membuka solenoid atau memutus/menyalakan relay secara lokal!
  char cardHash[65] = {0};
  if (readRfidHash(cardHash, sizeof(cardHash))) {
    if (currentState == STATE_OUT_OF_SERVICE) {
      triggerBeep(3, 100);
      renderOutOfServiceScreen();
    } else if (currentState == STATE_IDLE || currentState == STATE_CHARGING) {
      readPzemData();
      double energyWh = getCumulativeEnergyWh();
      showMessage("MEMPROSES...", "Menghubungi server", "Harap tunggu...", 5000);
      awsIoT.publishTapHash(cardHash, energyWh);
    }
  }

  // 4. State Machine (refresh `now` setelah awsIoT.loop() agar tidak pernah < stateStartMs)
  now = millis();
  bool overlayActive = (displayOverlayUntilMs != 0 && static_cast<long>(now - displayOverlayUntilMs) < 0);
  if (displayOverlayUntilMs != 0 && !overlayActive) {
    displayOverlayUntilMs = 0;
  }

  switch (currentState) {
    // --------------------------------------------------------
    case STATE_IDLE: {
      if (!overlayActive && elapsedMs(lastDisplayUpdateMs) >= 1000) {
        lastDisplayUpdateMs = millis();
        renderIdleScreen();
      }
      break;
    }

    // --------------------------------------------------------
    case STATE_WAITING_FOR_DOOR_CLOSE: {
      // Relay wajib tetap OFF selama menunggu pintu dibuka & ditutup
      if (relayAcState) {
        setRelayAC(false);
      }

      if (!debouncedDoorClosed) {
        doorCloseConfirmStartMs = 0;
        if (!doorWasOpened) {
          doorWasOpened = true;
          // Pintu sudah dibuka -> matikan kumparan solenoid agar siap mengunci & tidak panas
          if (!solenoidLocked) {
            setSolenoidLock(true);
            publishCurrentHardwareState(cazka::HardwareTriggerEvent::LOCK_CHANGED);
          }
          Serial.println(">>> [SESSION] Pintu dibuka. Menunggu ditutup untuk mulai charging (60 dtk)...");
        }
      } else {
        // Pengaman kumparan solenoid jika pintu tidak kunjung dibuka dalam 10 detik
        if (!doorWasOpened && !solenoidLocked && (elapsedMs(stateStartMs) >= TIMEOUT_SOLENOID_HOLD_MS)) {
          setSolenoidLock(true);
          publishCurrentHardwareState(cazka::HardwareTriggerEvent::LOCK_CHANGED);
          Serial.println(">>> [SESSION] Solenoid kembali LOCKED (pengaman 10 dtk).");
        }

        // Jika pintu sudah pernah dibuka lalu ditutup rapat -> konfirmasi 500ms non-blocking
        if (doorWasOpened) {
          if (doorCloseConfirmStartMs == 0) {
            doorCloseConfirmStartMs = millis();
          } else if (elapsedMs(doorCloseConfirmStartMs) >= DOOR_CLOSE_CONFIRM_MS) {
            // 1. Pastikan solenoid LOCKED & publish MQTT-02 DOOR_CLOSED
            setSolenoidLock(true);
            publishCurrentHardwareState(cazka::HardwareTriggerEvent::DOOR_CLOSED);

            // 2. Nyalakan relay AC & re-init RFID anti-EMI
            setRelayAC(true);
            delay(100);
            rfid.PCD_Init();

            // 3. Baca baseline energyWh dari PZEM-004T
            readPzemData();
            initialMeterWh      = getCumulativeEnergyWh();
            chargingStartMs     = millis();
            lastTelemetryMs     = chargingStartMs;
            lastDisplayUpdateMs = chargingStartMs;

            // 4. Publish MQTT-02 (RELAY_CHANGED + initialMeterWh) & MQTT-03 (ENERGY_BASELINE)
            publishCurrentHardwareState(
                cazka::HardwareTriggerEvent::RELAY_CHANGED,
                true,
                initialMeterWh);

            if (pzemOnline) {
              awsIoT.publishTelemetry(
                  pzemVolt,
                  pzemAmp,
                  pzemWatt,
                  initialMeterWh,
                  cazka::TelemetryReadingType::ENERGY_BASELINE,
                  activeSessionId[0] ? activeSessionId : nullptr);
            }

            triggerBeep(2, 100);
            Serial.printf(">>> [CHARGING] Pintu CLOSED -> LOCKED, Relay ON | Baseline: %.2f Wh\n",
                          initialMeterWh);
            currentState = STATE_CHARGING;
            break;
          }
        }
      }

      // Timeout 60 detik jika pintu tidak ditutup (selaras CANCELLED_TIMEOUT di session-service)
      if (elapsedMs(stateStartMs) >= TIMEOUT_CLOSE_DOOR_MS) {
        bool actuatorChanged = relayAcState || !solenoidLocked;
        setRelayAC(false);
        setSolenoidLock(true);
        clearActiveSession();
        resetSessionEnergyMeter();
        currentState = STATE_IDLE;

        if (actuatorChanged) {
          publishCurrentHardwareState(cazka::HardwareTriggerEvent::LOCK_CHANGED);
        }
        triggerBeep(2, 200);
        Serial.println(">>> [TIMEOUT] Pintu tidak ditutup dalam 60 dtk. Kembali ke IDLE.");
        showMessage("SESI DIBATALKAN", "Waktu tutup pintu", "habis (60 detik).", 4000);
      }
      break;
    }

    // --------------------------------------------------------
    case STATE_CHARGING: {
      if (!debouncedDoorClosed) {
        // Interlock darurat sudah memutus relay di enforceHardwareSafetyInterlocks()
        if (elapsedMs(lastAlarmMs) >= 1500) {
          lastAlarmMs = millis();
          triggerBeep(2, 80);
          showMessage("PERINGATAN!", "Pintu terbuka!", "Listrik diputus.");
        }
      } else {
        // Pintu tertutup kembali saat sesi masih aktif -> hidupkan relay kembali
        if (!relayAcState && solenoidLocked && activeSessionId[0] != '\0') {
          setRelayAC(true);
          delay(100);
          rfid.PCD_Init();
          publishCurrentHardwareState(cazka::HardwareTriggerEvent::RELAY_CHANGED);
          Serial.println(">>> [INFO] Pintu ditutup kembali. Relay AC ON.");
        }

        // Update pembacaan PZEM & OLED tiap 1 detik (non-blocking)
        if (elapsedMs(lastDisplayUpdateMs) >= 1000) {
          lastDisplayUpdateMs = millis();
          readPzemData();
          if (!overlayActive) {
            unsigned long elapsedSec = elapsedMs(chargingStartMs) / 1000;
            renderChargingScreen(elapsedSec);
          }
        }

        // Kirim MQTT-03 PERIODIC setiap 5 detik selama relay ON & activeSessionId ada
        if (relayAcState && activeSessionId[0] != '\0' &&
            (elapsedMs(lastTelemetryMs) >= TELEMETRY_INTERVAL_MS)) {
          lastTelemetryMs = millis();
          readPzemData();
          if (pzemOnline) {
            awsIoT.publishTelemetry(
                pzemVolt,
                pzemAmp,
                pzemWatt,
                getCumulativeEnergyWh(),
                cazka::TelemetryReadingType::PERIODIC,
                activeSessionId);
          }
        }
      }
      break;
    }

    // --------------------------------------------------------
    case STATE_WAIT_TAP_OUT_OPEN: {
      if (!debouncedDoorClosed || (elapsedMs(stateStartMs) >= TIMEOUT_OPEN_TAPOUT_MS)) {
        if (!solenoidLocked) {
          setSolenoidLock(true);
          delay(50);
          rfid.PCD_Init();
          publishCurrentHardwareState(cazka::HardwareTriggerEvent::LOCK_CHANGED);
        }
        resetSessionEnergyMeter();
        Serial.println(">>> [SELESAI] Solenoid kembali LOCKED & energi di-reset ke 0.00 Wh. Kembali ke IDLE.");
        currentState = STATE_IDLE;
        if (!overlayActive) {
          renderIdleScreen();
        }
      }
      break;
    }

    // --------------------------------------------------------
    case STATE_OUT_OF_SERVICE: {
      // Relay wajib OFF dan solenoid LOCKED
      if (relayAcState) {
        setRelayAC(false);
      }
      break;
    }
  }
}
