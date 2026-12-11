# CazkaAwsIoT Library (v2.0.0)

Library modular untuk menghubungkan firmware ESP32 CAZKA Smart Locker ke **AWS IoT Core (MQTTS Port 8883, mTLS X.509)** dengan arsitektur **Multi-Device (1 Credential = 1 Device ID)** dan **5 Topic Dinamis**.

## Struktur Modul

- `CazkaTopics.h/.cpp` — Validasi `THINGNAME` (`cazka-esp32-<uuid>`) dan perakitan otomatis 5 topic dinamis (`snprintf`, anti-wildcard).
- `CazkaPayloads.h/.cpp` — Serializer JSON uplink (termasuk SHA-256 UID hash via mbedTLS & timestamp ISO-8601 UTC) serta parser JSON downlink (`command` & `display`).
- `CazkaAwsIoT.h/.cpp` — Klien MQTTS non-blocking (WiFi → NTP → TLS 1.2+ mTLS → MQTT), validasi placeholder `secrets.h`, buffer 1024 byte, dan antrean telemetry offline terbatas (ring buffer 10 slot).

## Arsitektur Topic Dinamis

| ID | Arah | Topic |
| :--- | :--- | :--- |
| MQTT-01 | Publish | `chargelocker/v1/up/{deviceId}/tap` |
| MQTT-02 | Publish | `chargelocker/v1/up/{deviceId}/hardware-state` |
| MQTT-03 | Publish | `chargelocker/v1/up/{deviceId}/telemetry` |
| MQTT-04 | Subscribe | `chargelocker/v1/down/{deviceId}/command` |
| MQTT-05 | Subscribe | `chargelocker/v1/down/{deviceId}/display` |

## Alur Provisioning Multi-Device

1. Daftarkan loker baru di Dashboard CAZKA untuk men-generate Device ID unik (`cazka-esp32-<uuid>`), `cert.pem`, `private.key`, dan `RootCA1.pem` dalam file `secrets.h`.
2. Letakkan file hasil unduhan ke `include/secrets.h` (file ini otomatis di-ignore oleh `.gitignore`).
3. Isi `WIFI_SSID` dan `WIFI_PASSWORD` lokal di `include/secrets.h`.
4. Build & Upload ke ESP32 tanpa perlu mengubah kode C++ di `src/main.cpp` maupun `lib/CazkaAwsIoT/`.
