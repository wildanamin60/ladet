/**
 * LADET SENSOR CALIBRATION — alat bantu ambil konstanta sensor
 * =============================================================
 * Board: ESP32 di node SENSOR (slave lereng). Tidak memakai LoRa/RS485 sama
 * sekali — semua lewat Serial USB, supaya bisa dipakai di meja sebelum dipasang.
 *
 * Yang diukur, persis sama dengan firmware slave + master:
 *   ADXL345 (0x53) → ax, ay, az [m/s²], |a| [g]        → baseline G0, Δg
 *   BNO055  (0x28) → pitch, roll [°] (vektor accel)    → baseline sudut, Δθ
 *   SEN0308 (ADC)  → ADC mentah 0..4095                → SOIL_ADC_DRY / WET
 *
 * Perintah (ketik di Serial Monitor 115200, lalu Enter):
 *   d  tandai kondisi KERING  (probe di udara / tanah kering) → ADC kering
 *   w  tandai kondisi TERENDAM (probe di air)                 → ADC basah
 *   b  rekam baseline (lereng dalam kondisi diam)             → G0, pitch, roll
 *   s  ringkasan + konstanta siap tempel ke firmware
 *   r  reset min/max dan tanda kering/basah
 *   ?  bantuan
 *
 * Urutan pemakaian yang disarankan:
 *   1. Nyalakan, pastikan I2C scan menemukan 0x53 dan 0x28.
 *   2. Tempel probe di tanah kering, tunggu angka ADC stabil, tekan `d`.
 *   3. Celup probe ke air (sampai garis batas), tunggu stabil, tekan `w`.
 *   4. Pasang sensor di posisi akhirnya (menempel di lereng), tekan `b`.
 *   5. Tekan `s`, salin tiga blok angka ke firmware.
 *
 * Catatan penting soal urutan baseline:
 *   Δg dan Δθ adalah SELISIH terhadap baseline. Kalau `b` ditekan saat sensor
 *   belum terpasang di posisi akhir, semua pembacaan setelahnya akan bergeser
 *   sebesar selisih pemasangan itu — dan bisa memicu status palsu.
 *
 * Pin mengikuti ladet-slave-sensor:
 *   I2C SDA=21, SCL=22 | SEN0308 AOUT=32
 */

#include <Arduino.h>
#include <Wire.h>
#include <math.h>
#include <Adafruit_Sensor.h>
#include <Adafruit_ADXL345_U.h>
#include <Adafruit_BNO055.h>

#define SDA_PIN   21
#define SCL_PIN   22
#define SOIL_PIN  32

// Konstanta yang SEDANG dipakai firmware, dibaca dari header hasil generate
// config/ladet-calibration.json. Jadi angka yang ditampilkan di sini selalu
// sama dengan angka yang dipakai TX dan dashboard — tidak ada salinan manual.
#include "ladet-config.h"

#define PRINT_MS        400UL
#define MARK_SAMPLES    20
#define MARK_INTERVAL   50UL

Adafruit_ADXL345_Unified adxl = Adafruit_ADXL345_Unified(12345);
Adafruit_BNO055 bno = Adafruit_BNO055(55, 0x28, &Wire);

bool adxlReady = false;
bool bnoReady  = false;

// Penanda hasil kalibrasi. NaN = belum diisi.
float dryAdc = NAN;
float wetAdc = NAN;
float gBase = NAN, pitchBase = NAN, rollBase = NAN;

// Statistik berjalan, untuk melihat apakah probe benar-benar stabil.
uint16_t adcMin = 4095, adcMax = 0;
float gMin = 99.0f, gMax = 0.0f;
uint16_t adcRing[MARK_SAMPLES];
uint8_t  adcRingIdx = 0;
uint8_t  adcRingFill = 0;

unsigned long lastPrintMs = 0;

// ── Pembacaan sensor ────────────────────────────────────────────────────────

bool readAccel(float& x, float& y, float& z) {
  sensors_event_t ev;
  adxl.getEvent(&ev);
  x = ev.acceleration.x;
  y = ev.acceleration.y;
  z = ev.acceleration.z;
  if (isnan(x) || isnan(y) || isnan(z)) return false;
  // Sensor diam tidak pernah membaca tepat 0,0,0 karena gravitasi selalu ada.
  return !(x == 0.0f && y == 0.0f && z == 0.0f);
}

bool readTilt(float& pitch, float& roll) {
  imu::Vector<3> a = bno.getVector(Adafruit_BNO055::VECTOR_ACCELEROMETER);
  float x = a.x(), y = a.y(), z = a.z();
  if (isnan(x) || isnan(y) || isnan(z)) return false;
  if (sqrt(x * x + y * y + z * z) < 0.5f) return false;
  pitch = atan2(-x, sqrt(y * y + z * z)) * 180.0f / PI;
  roll  = atan2(y, z) * 180.0f / PI;
  return true;
}

float vectorToG(float ax, float ay, float az) {
  return sqrt(ax * ax + ay * ay + az * az) / 9.80665f;
}

/** Saturation memakai konstanta firmware saat ini (bukan hasil kalibrasi). */
float saturationWith(float dry, float wet, int raw) {
  float denom = dry - wet;
  if (denom == 0.0f) return 0.0f;
  float ratio = (dry - raw) / denom;
  ratio = constrain(ratio, 0.0f, 1.0f);
  float theta = THETA_R + ratio * (THETA_S - THETA_R);
  return constrain((theta - THETA_R) / (THETA_S - THETA_R), 0.0f, 1.0f);
}

// ── I2C ─────────────────────────────────────────────────────────────────────

void i2cScan() {
  Serial.print("I2C scan      : ");
  uint8_t found = 0;
  for (uint8_t addr = 1; addr < 127; addr++) {
    Wire.beginTransmission(addr);
    if (Wire.endTransmission() == 0) {
      Serial.printf("0x%02X ", addr);
      found++;
    }
  }
  if (!found) Serial.print("(tidak ada perangkat)");
  Serial.println();
  Serial.printf("Perlu ada     : 0x53 (ADXL345)%s | 0x28 (BNO055)%s\n",
                adxlReady ? " OK" : " HILANG",
                bnoReady ? " OK" : " HILANG");
}

// ── Penanda (mark) ──────────────────────────────────────────────────────────

/** Rata-rata ADC beberapa sampel + simpangan baku kasar sebagai cek kestabilan. */
bool sampleAdc(const char* label, float& meanOut) {
  Serial.printf("Mengambil %d sampel %s — jangan gerakkan probe...\n", MARK_SAMPLES, label);
  uint32_t sum = 0;
  uint16_t lo = 4095, hi = 0;
  for (int i = 0; i < MARK_SAMPLES; i++) {
    int raw = analogRead(SOIL_PIN);
    sum += raw;
    if (raw < lo) lo = raw;
    if (raw > hi) hi = raw;
    delay(MARK_INTERVAL);
  }
  float mean = (float)sum / MARK_SAMPLES;
  uint16_t spread = hi - lo;
  meanOut = mean;
  Serial.printf("  rata-rata %7.1f | min %4u max %4u (sebaran %u)\n", mean, lo, hi, spread);

  if (lo <= 0 || hi >= 4095) {
    Serial.println("  ⚠️  ada sampel mentok 0/4095 — probe kemungkinan terbuka atau short.");
  }
  if (spread > 120) {
    Serial.println("  ⚠️  sebaran besar: probe goyang, kabel longgar, atau tanah berubah.");
  }
  return spread <= 400;   // false = terlalu berisik untuk dijadikan acuan
}

void markDry() {
  float mean;
  if (!sampleAdc("KERING", mean)) { Serial.println("  Diabaikan — ulangi setelah probe stabil."); return; }
  dryAdc = mean;
  Serial.printf("  ✔ ADC kering = %.1f\n", dryAdc);
  if (!isnan(wetAdc) && dryAdc <= wetAdc) {
    Serial.println("  ⚠️  ADC kering <= basah. Probe terbalik? Kering harus lebih tinggi.");
  }
}

void markWet() {
  float mean;
  if (!sampleAdc("TERENDAM", mean)) { Serial.println("  Diabaikan — ulangi setelah probe stabil."); return; }
  wetAdc = mean;
  Serial.printf("  ✔ ADC terendam = %.1f\n", wetAdc);
  if (!isnan(dryAdc) && wetAdc >= dryAdc) {
    Serial.println("  ⚠️  ADC basah >= kering. Pastikan probe benar-benar di air.");
  }
}

/** Baseline G0 + sudut. Harus dilakukan saat lereng diam dan sensor sudah terpasang. */
void markBaseline() {
  Serial.println("Merekam baseline (sensor harus diam & sudah di posisi akhir)...");
  const int n = 20;
  float gSum = 0, pSum = 0, rSum = 0;
  int okG = 0, okT = 0;

  for (int i = 0; i < n; i++) {
    float x, y, z;
    if (readAccel(x, y, z)) { gSum += vectorToG(x, y, z); okG++; }
    float p, r;
    if (readTilt(p, r)) { pSum += p; rSum += r; okT++; }
    delay(50);
  }

  if (okG == 0 || okT == 0) {
    Serial.println("  ✖ Gagal: ADXL345/BNO055 tidak terbaca. Baseline tidak diubah.");
    return;
  }

  gBase     = gSum / okG;
  pitchBase = pSum / okT;
  rollBase  = rSum / okT;

  Serial.printf("  ✔ G0 = %.4f g | pitch = %.2f° | roll = %.2f° (%d/%d sampel)\n",
                gBase, pitchBase, rollBase, okG, n);
  if (fabsf(gBase - 1.0f) > 0.15f) {
    Serial.println("  ⚠️  |a| jauh dari 1 g. Sensor tidak datar, atau ADXL345 salah skala.");
  }
}

// ── Ringkasan ───────────────────────────────────────────────────────────────

void printSummary() {
  Serial.println();
  Serial.println("================ HASIL KALIBRASI ================");

  if (isnan(dryAdc) || isnan(wetAdc)) {
    Serial.println("ADC tanah   : BELUM lengkap — tekan `d` (kering) dan `w` (terendam).");
  } else if (dryAdc <= wetAdc) {
    Serial.println("ADC tanah   : TIDAK VALID — kering harus lebih besar dari basah.");
  } else {
    Serial.printf("ADC tanah   : kering %.1f | terendam %.1f | rentang %.0f\n",
                  dryAdc, wetAdc, dryAdc - wetAdc);
    if ((dryAdc - wetAdc) < 500) {
      Serial.println("              ⚠️ rentang < 500 — resolusi saturasi kasar, cek probe/tegangan.");
    }
  }

  if (isnan(gBase)) {
    Serial.println("Baseline    : BELUM direkam — tekan `b`.");
  } else {
    Serial.printf("Baseline    : G0 = %.4f g | pitch = %.2f° | roll = %.2f°\n",
                  gBase, pitchBase, rollBase);
  }

  Serial.println("------------------------------------------------");
  Serial.println("Yang dipakai firmware SEKARANG (dari ladet-config.h):");
  Serial.printf("  SOIL_ADC_DRY = %.1f | SOIL_ADC_WET = %.1f\n", SOIL_ADC_DRY, SOIL_ADC_WET);
  Serial.println("Ubah di config/ladet-calibration.json:");
  if (!isnan(dryAdc) && !isnan(wetAdc) && dryAdc > wetAdc) {
    Serial.printf("  \"adcDry\": %.1f,   ← hasil ukur kering\n", dryAdc);
    Serial.printf("  \"adcWet\": %.1f,   ← hasil ukur terendam\n", wetAdc);
  } else {
    Serial.println("  (belum ada hasil ukur yang valid — biarkan angka lama)");
  }
  Serial.println("lalu `npm run config:sync`. Satu langkah itu memperbarui firmware");
  Serial.println("DAN dashboard, jadi keduanya tidak bisa berbeda.");
  Serial.println("Baseline TIDAK ditulis di file mana pun — direkam ulang tiap boot oleh");
  Serial.println("takeBaseline(), dan bisa bergeser sendiri lewat auto titik nol 5 menit.");
  Serial.println("=================================================");
  Serial.println();
}

void printHelp() {
  Serial.println();
  Serial.println("d = tandai KERING | w = tandai TERENDAM | b = rekam baseline");
  Serial.println("s = ringkasan      | r = reset              | ? = bantuan ini");
  Serial.println();
}

// ── SETUP / LOOP ────────────────────────────────────────────────────────────

void setup() {
  Serial.begin(115200);
  unsigned long t0 = millis();
  while (!Serial && millis() - t0 < 1200UL) delay(10);

  Serial.println();
  Serial.println("==================================================");
  Serial.println("   LADET SENSOR CALIBRATION");
  Serial.println("==================================================");

  Wire.begin(SDA_PIN, SCL_PIN);
  Wire.setClock(400000);
  analogReadResolution(12);
  analogSetPinAttenuation(SOIL_PIN, ADC_11db);
  delay(50);

  adxlReady = adxl.begin(0x53);
  if (adxlReady) {
    adxl.setRange(ADXL345_RANGE_16_G);
    Serial.println("ADXL345       : OK (0x53, 16 g)");
  } else {
    Serial.println("ADXL345       : TIDAK terdeteksi");
  }

  bnoReady = bno.begin();
  if (bnoReady) {
    delay(50);
    bno.setExtCrystalUse(true);
    Serial.println("BNO055        : OK (0x28, accel vector)");
  } else {
    Serial.println("BNO055        : TIDAK terdeteksi");
  }

  i2cScan();
  Serial.printf("SEN0308       : GPIO%d (ADC 12 bit)\n", SOIL_PIN);
  printHelp();

  for (int i = 0; i < MARK_SAMPLES; i++) adcRing[i] = 0;
}

void loop() {
  // Perintah Serial
  while (Serial.available()) {
    int c = Serial.read();
    switch (c) {
      case 'd': case 'D': markDry();       break;
      case 'w': case 'W': markWet();       break;
      case 'b': case 'B': markBaseline();  break;
      case 's': case 'S': printSummary();  break;
      case 'r': case 'R':
        dryAdc = wetAdc = gBase = pitchBase = rollBase = NAN;
        adcMin = 4095; adcMax = 0; gMin = 99.0f; gMax = 0.0f;
        adcRingIdx = adcRingFill = 0;
        Serial.println("↻ Penanda & statistik direset.");
        break;
      case '?': case 'h': case 'H': printHelp(); break;
      case '\r': case '\n': break;   // abaikan Enter
      default:
        Serial.printf("Perintah '%c' tidak dikenal. Tekan ? untuk bantuan.\n", (char)c);
        break;
    }
  }

  if (millis() - lastPrintMs < PRINT_MS) return;
  lastPrintMs = millis();

  int raw = analogRead(SOIL_PIN);
  if (raw < adcMin) adcMin = raw;
  if (raw > adcMax) adcMax = raw;

  adcRing[adcRingIdx] = (uint16_t)raw;
  adcRingIdx = (adcRingIdx + 1) % MARK_SAMPLES;
  if (adcRingFill < MARK_SAMPLES) adcRingFill++;

  float ax = NAN, ay = NAN, az = NAN, g = NAN;
  bool accelOk = readAccel(ax, ay, az);
  if (accelOk) {
    g = vectorToG(ax, ay, az);
    if (g < gMin) gMin = g;
    if (g > gMax) gMax = g;
  }

  float pitch = NAN, roll = NAN;
  bool tiltOk = readTilt(pitch, roll);

  Serial.printf("ADC %4d [%4u..%4u] sat %5.1f%% | ",
                raw, adcMin, adcMax, saturationWith(SOIL_ADC_DRY, SOIL_ADC_WET, raw) * 100.0f);

  if (accelOk) {
    Serial.printf("a %6.2f %6.2f %6.2f |a|%.3fg [%.3f..%.3f] | ", ax, ay, az, g, gMin, gMax);
  } else {
    Serial.print("accel TIDAK terbaca | ");
  }

  if (tiltOk) {
    Serial.printf("pitch %7.2f° roll %7.2f°", pitch, roll);
  } else {
    Serial.print("tilt TIDAK terbaca");
  }
  Serial.println();

  // Peringatan dini yang tidak perlu menunggu tombol ditekan.
  if (raw <= 0 || raw >= 4095) {
    Serial.println("   ⚠️  ADC mentok 0/4095 — probe terbuka, kabel putus, atau tegangan salah.");
  }
  if (adcRingFill == MARK_SAMPLES) {
    static unsigned long lastWarnMs = 0;
    uint16_t lo = 4095, hi = 0;
    for (int i = 0; i < MARK_SAMPLES; i++) {
      if (adcRing[i] < lo) lo = adcRing[i];
      if (adcRing[i] > hi) hi = adcRing[i];
    }
    if (hi - lo > 200 && millis() - lastWarnMs > 5000UL) {
      lastWarnMs = millis();
      Serial.printf("   ⚠️  ADC bergerak %u dalam beberapa detik — probe belum stabil.\n", hi - lo);
    }
  }
}
