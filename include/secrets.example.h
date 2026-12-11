#pragma once
#include <pgmspace.h>

// ============================================================================
// TEMPLATE KREDENSIAL PERANGKAT CAZKA (REVISI 2.0 - MULTI-DEVICE)
// ============================================================================
// Cara pakai:
//   1. Daftarkan loker baru di Dashboard (https://cazka-dashboard.vercel.app)
//      untuk men-generate Device ID unik (cazka-esp32-<uuid>), Device Cert,
//      Private Key, dan Amazon Root CA 1.
//   2. Unduh file secrets.h dari Dashboard dan simpan di folder:
//      include/secrets.h
//   3. Isi WIFI_SSID dan WIFI_PASSWORD lokal Anda.
//
// PERINGATAN KEAMANAN:
//   - File include/secrets.h sudah masuk .gitignore (JANGAN di-commit ke Git!).
//   - 1 file secrets.h hanya berlaku untuk 1 unit fisik ESP32.
//     Jangan menyalakan 2 ESP32 dengan THINGNAME / sertifikat yang sama.
// ============================================================================

// 1. Kredensial WiFi Lokal
const char WIFI_SSID[]     = "NAMA_WIFI";
const char WIFI_PASSWORD[] = "PASSWORD_WIFI";

// 2. Endpoint & Identitas Unik Perangkat (Otomatis dari Dashboard)
const char AWS_IOT_ENDPOINT[] = "a2w4qiusorgd4a-ats.iot.ap-southeast-1.amazonaws.com";
const int  AWS_IOT_PORT       = 8883;
const char THINGNAME[]        = "cazka-esp32-xxxxxxxx-xxxx-xxxx-xxxx-xxxxxxxxxxxx";

// 3. Amazon Root CA 1 (Otomatis terisi dari Dashboard)
static const char AWS_CERT_CA[] PROGMEM = R"EOF(
-----BEGIN CERTIFICATE-----
PASTE_ISI_AMAZON_ROOT_CA1_PEM_DI_SINI
-----END CERTIFICATE-----
)EOF";

// 4. Device Certificate (*.cert.pem - Unik per ESP32)
static const char AWS_CERT_CRT[] PROGMEM = R"KEY(
-----BEGIN CERTIFICATE-----
PASTE_ISI_DEVICE_CERT_PEM_DI_SINI
-----END CERTIFICATE-----
)KEY";

// 5. Device Private Key (*.private.key - Unik per ESP32)
static const char AWS_CERT_PRIVATE[] PROGMEM = R"KEY(
-----BEGIN RSA PRIVATE KEY-----
PASTE_ISI_PRIVATE_KEY_DI_SINI
-----END RSA PRIVATE KEY-----
)KEY";
