/**
 * LADET SLAVE SENSOR — node di lereng (Modbus RTU, fungsi 0x03)
 * ============================================================
 * Sensor dipasang di lereng, 6 meter dari kotak TX. Kabel I2C tidak sanggup
 * sejauh itu, jadi sensor dibaca ESP32 ini lalu dikirim ke TX lewat RS485
 * (Modbus RTU). TX hanya bertugas mengambil data + mengirim LoRa.
 *
 * Isi node ini:
 *   ADXL345  (I2C 0x53)   → ax, ay, az          [m/s²]  -> untuk g / Δg
 *   BNO055   (I2C 0x28)   → pitch, roll         [deg]   -> untuk Δθ
 *   SEN0308  (ADC GPIO34) → kelembapan tanah    [ADC]   -> untuk saturasi
 *
 * Pembagian tugasnya SAMA dengan firmware TX lama: ADXL345 untuk getaran,
 * BNO055 untuk kemiringan, SEN0308 untuk kelembapan. Yang dipindah hanya
 * "pembacaan" — baseline, Δg, Δθ, dan status tetap dihitung di TX supaya
 * hasilnya persis sama dengan firmware TX sebelumnya.
 *
 * Register (holding, 16 bit, big-endian sesuai Modbus):
 *   0  ax        int16   m/s² × 100
 *   1  ay        int16   m/s² × 100
 *   2  az        int16   m/s² × 100
 *   3  pitch     int16   deg  × 100   (dari vektor accel BNO055)
 *   4  roll      int16   deg  × 100
 *   5  soil_raw  uint16  ADC 0..4095  (kering ~2826, terendam ~18)
 *   6  seq       uint16  naik tiap update (100 ms) — bukti slave hidup
 *   7  flags     uint16  bit0 ADXL gagal, bit1 BNO gagal, bit2 soil di luar batas
 *   8  uptime    uint16  detik sejak boot, dibungkus 65535
 *   9  version   uint16  versi firmware slave (101 = v1.01)
 *
 * Nilai ×100 dikirim sebagai int16 (bukan uint16) supaya angka minus tetap
 * benar: master membacanya dengan `(int16_t)getResponseBuffer(n) / 100.0`.
 * Jangkauan int16 = ±327.67, jadi aman untuk ±16 g (157 m/s²) dan ±180°.
 *
 * Wiring:
 *   ADXL345/BNO055 : SDA=21, SCL=22, 3V3, GND
 *   SEN0308        : AOUT=34 (ADC1_CH6), 3V3, GND
 *   MAX485 (slave) : RO=17, DI=16, DE+RE=4, A/B → kabel 6 m ke TX
 *   Baud 9600 8N1, slave ID 1
 *
 * ⚠️  Perhatikan: di board ini RO dan DI terpasang terbalik dari kebiasaan
 *     (RO→17, DI→16). Karena kabelnya sudah disolder dan tidak bisa ditukar,
 *     pin-nya dibalik di software: Serial2 RX=17 (ke RO), TX=16 (ke DI).
 *     Board TX memakai RO=16, DI=17 seperti biasa.
 *
 * Catatan: pin 34 hanya bisa INPUT (tidak ada pull-up internal) — itu normal
 * untuk keluaran analog SEN0308.
 *
 * Library:
 *   Adafruit ADXL345, Adafruit BNO055, Adafruit Unified Sensor, Adafruit BusIO
 *   modbus-esp8266 v4.x oleh Alexander Emelianov  ← yang menyediakan ModbusRTU.h
 *
 * ⚠️  JANGAN pakai library bernama "ModbusRTU" (peto-3210, 2.1.1). Header-nya
 *     juga ModbusRTU.h tapi tanpa `Hreg`/`task`/`TRegister`, dan constructornya
 *     protected — hasilnya error:
 *       'ModbusRTU::ModbusRTU()' is protected within this context
 *       'class ModbusRTU' has no member named 'Hreg'
 *     Hapus library itu dari Documents\Arduino\libraries kalau ada.
 */

#include <Arduino.h>
#include <Wire.h>
#include <math.h>
#include <Adafruit_Sensor.h>
#include <Adafruit_ADXL345_U.h>
#include <Adafruit_BNO055.h>
#include <ModbusRTU.h>

// ── I2C ─────────────────────────────────────────────────────────────────────
#define SDA_PIN       21
#define SCL_PIN       22

// ── Sensor tanah ────────────────────────────────────────────────────────────
#define SOIL_PIN      32

// ── RS485 (MAX485) ──────────────────────────────────────────────────────────
// RO (output penerima modul) tersambung ke GPIO17 → jadi RX Serial2.
// DI (input pemancar modul)  tersambung ke GPIO16 → jadi TX Serial2.
#define RS485_RX_PIN  17
#define RS485_TX_PIN  16
#define RS485_DE_PIN  4      // DE dan RE disatukan. Modul auto-direction: pakai -1.
#define RS485_BAUD    9600UL
#define SLAVE_ID      1

// ── Peta register ───────────────────────────────────────────────────────────
enum : uint16_t {
  REG_AX = 0,
  REG_AY,
  REG_AZ,
  REG_PITCH,
  REG_ROLL,
  REG_SOIL_RAW,
  REG_SEQ,
  REG_FLAGS,
  REG_UPTIME,
  REG_VERSION,
  REG_YAW,
  REG_COUNT
};

#define FW_VERSION      101

#define FLAG_ADXL_FAIL  0x0001
#define FLAG_BNO_FAIL   0x0002
#define FLAG_SOIL_FAIL  0x0004

// ── Waktu ───────────────────────────────────────────────────────────────────
#define SENSOR_PERIOD_MS   100UL   // update register 10× per detik
#define SENSOR_RETRY_MS    5000UL  // coba init ulang sensor yang gagal

// ── Objek ───────────────────────────────────────────────────────────────────
Adafruit_ADXL345_Unified adxl = Adafruit_ADXL345_Unified(12345);
Adafruit_BNO055 bno = Adafruit_BNO055(55, 0x28, &Wire);
ModbusRTU mb;

bool adxlReady = false;
bool bnoReady  = false;

// Nilai terakhir yang valid. Kalau sensor gagal dibaca, angka ini yang tetap
// dikirim — bukan 0. Nol akan terbaca sebagai perubahan besar (Δθ/Δg) dan bisa
// memicu status BAHAYA palsu di TX.
float lastAx = 0.0f, lastAy = 0.0f, lastAz = 0.0f;
float lastPitch = 0.0f, lastRoll = 0.0f, lastYaw = 0.0f;
uint16_t lastSoilRaw = 0;
uint16_t flags = FLAG_ADXL_FAIL | FLAG_BNO_FAIL;
uint16_t seq = 0;

unsigned long lastSensorMs = 0;
unsigned long lastRetryMs  = 0;
unsigned long requestCount = 0;      // jumlah permintaan 0x03 dari master
unsigned long printedCount = 0;

// ── Helper ──────────────────────────────────────────────────────────────────
/** Skala ×100 → int16, dengan pembatasan supaya tidak meluap. */
uint16_t scaled100(float v) {
  if (isnan(v) || isinf(v)) return 0;
  long s = lroundf(v * 100.0f);
  if (s >  32767L) s =  32767L;
  if (s < -32768L) s = -32768L;
  return (uint16_t)(int16_t)s;
}

/**
 * Sudut dari BNO055:
 *   pitch, roll : dari vektor gravitasi (kemiringan atas/bawah/samping)
 *   yaw         : dari VECTOR_EULER.x() (putar kiri/kanan), dibungkus ke -180..+180°
 *                 supaya muat di int16 × 100 (±18000 < 32767).
 */
bool readTilt(float& pitch, float& roll, float& yaw) {
  imu::Vector<3> a = bno.getVector(Adafruit_BNO055::VECTOR_ACCELEROMETER);
  float x = a.x(), y = a.y(), z = a.z();
  if (isnan(x) || isnan(y) || isnan(z)) return false;
  if (sqrt(x * x + y * y + z * z) < 0.5f) return false;
  pitch = atan2(-x, sqrt(y * y + z * z)) * 180.0f / PI;
  roll  = atan2(y, z) * 180.0f / PI;

  imu::Vector<3> e = bno.getVector(Adafruit_BNO055::VECTOR_EULER);
  float h = e.x();
  if (!isnan(h) && !isinf(h)) {
    while (h > 180.0f)  h -= 360.0f;
    while (h < -180.0f) h += 360.0f;
    yaw = h;
  }
  return true;
}

/** Vektor accel ADXL345. Semua nol = I2C tidak menjawab (sensor diam tidak
 *  pernah membaca 0,0,0 karena gravitasi selalu ada di salah satu sumbu). */
bool readAccel(float& x, float& y, float& z) {
  sensors_event_t ev;
  adxl.getEvent(&ev);
  x = ev.acceleration.x;
  y = ev.acceleration.y;
  z = ev.acceleration.z;
  if (isnan(x) || isnan(y) || isnan(z)) return false;
  if (x == 0.0f && y == 0.0f && z == 0.0f) return false;
  return true;
}

/**
 * Callback saat master membaca register. Hanya menaikkan penghitung: jangan
 * menulis Serial dari dalam callback, karena respons Modbus jadi lebih lambat
 * dan master bisa kehabisan waktu tunggu.
 */
uint16_t cbRead(TRegister* reg, uint16_t val) {
  if (reg->address.address == REG_AX) requestCount++;
  return val;
}

void initAdxl() {
  adxlReady = adxl.begin(0x53);
  if (adxlReady) {
    adxl.setRange(ADXL345_RANGE_16_G);
    flags &= ~FLAG_ADXL_FAIL;
    Serial.println("ADXL345  : OK (0x53, range 16 g)");
  } else {
    flags |= FLAG_ADXL_FAIL;
    Serial.println("ADXL345  : TIDAK terdeteksi → flag ADXL diset, coba lagi 5 dtk");
  }
}

void initBno() {
  bnoReady = bno.begin();
  if (bnoReady) {
    delay(50);
    bno.setExtCrystalUse(true);
    flags &= ~FLAG_BNO_FAIL;
    Serial.println("BNO055   : OK (0x28, accel vector)");
  } else {
    flags |= FLAG_BNO_FAIL;
    Serial.println("BNO055   : TIDAK terdeteksi → flag BNO diset, coba lagi 5 dtk");
  }
}

/** Satu siklus baca sensor → tulis ke holding register. Tidak pernah blocking
 *  lama supaya mb.task() tetap bisa menjawab master. */
void updateRegisters() {
  float x, y, z;
  if (readAccel(x, y, z)) {
    lastAx = x; lastAy = y; lastAz = z;
    flags &= ~FLAG_ADXL_FAIL;
  } else if (adxlReady) {
    flags |= FLAG_ADXL_FAIL;          // sensor tadinya ada, sekarang tidak menjawab
  }

  float p, r, yw = lastYaw;
  if (readTilt(p, r, yw)) {
    lastPitch = p; lastRoll = r; lastYaw = yw;
    flags &= ~FLAG_BNO_FAIL;
  } else if (bnoReady) {
    flags |= FLAG_BNO_FAIL;
  }

  int raw = analogRead(SOIL_PIN);
  lastSoilRaw = (uint16_t)raw;
  // 0 atau 4095 terus = probe tercabut / kabel putus, bukan tanah kering/jenuh.
  if (raw <= 0 || raw >= 4095) flags |= FLAG_SOIL_FAIL;
  else                       flags &= ~FLAG_SOIL_FAIL;

  seq++;

  mb.Hreg(REG_AX,       scaled100(lastAx));
  mb.Hreg(REG_AY,       scaled100(lastAy));
  mb.Hreg(REG_AZ,       scaled100(lastAz));
  mb.Hreg(REG_PITCH,    scaled100(lastPitch));
  mb.Hreg(REG_ROLL,     scaled100(lastRoll));
  mb.Hreg(REG_SOIL_RAW, lastSoilRaw);
  mb.Hreg(REG_SEQ,      seq);
  mb.Hreg(REG_FLAGS,    flags);
  mb.Hreg(REG_UPTIME,   (uint16_t)(millis() / 1000UL));
  mb.Hreg(REG_VERSION,  FW_VERSION);
  mb.Hreg(REG_YAW,      scaled100(lastYaw));
}

// ── SETUP ───────────────────────────────────────────────────────────────────
void setup() {
  Serial.begin(115200);
  unsigned long t0 = millis();
  while (!Serial && millis() - t0 < 1200UL) delay(10);

  Serial.println();
  Serial.println("==================================================");
  Serial.println("   LADET SLAVE SENSOR — RS485 Modbus RTU");
  Serial.println("==================================================");

  Wire.begin(SDA_PIN, SCL_PIN);
  Wire.setClock(400000);
  delay(50);

  analogReadResolution(12);
  analogSetPinAttenuation(SOIL_PIN, ADC_11db);

  initAdxl();
  initBno();

  Serial2.begin(RS485_BAUD, SERIAL_8N1, RS485_RX_PIN, RS485_TX_PIN);
  mb.begin(&Serial2, RS485_DE_PIN);   // DE/RE dikendalikan otomatis
  mb.slave(SLAVE_ID);
  mb.addHreg(REG_AX, 0, REG_COUNT);
  mb.onGetHreg(REG_AX, cbRead, REG_COUNT);

  Serial.printf("RS485    : %lu baud, slave ID %u, DE/RE=GPIO%d\n",
                (unsigned long)RS485_BAUD, (unsigned)SLAVE_ID, RS485_DE_PIN);
  Serial.printf("Register : %u holding (%u..%u), versi %d\n",
                (unsigned)REG_COUNT, (unsigned)REG_AX, (unsigned)REG_VERSION, FW_VERSION);

  updateRegisters();          // isi register sebelum master bertanya
  lastSensorMs = millis();
  Serial.println("▶️  Menunggu permintaan Modbus dari TX...");
}

// ── LOOP ────────────────────────────────────────────────────────────────────
void loop() {
  // Wajib dipanggil sesering mungkin: ini yang menjawab frame master.
  mb.task();

  // Init ulang sensor yang belum siap (dulu `while(1)` = slave mati total
  // hanya karena satu sensor lepas saat boot).
  if ((!adxlReady || !bnoReady) && millis() - lastRetryMs >= SENSOR_RETRY_MS) {
    lastRetryMs = millis();
    Serial.println("↻ Percobaan init ulang sensor...");
    if (!adxlReady) initAdxl();
    if (!bnoReady)  initBno();
  }

  if (millis() - lastSensorMs >= SENSOR_PERIOD_MS) {
    lastSensorMs = millis();
    updateRegisters();
  }

  // Log ringkas, di luar callback Modbus.
  if (requestCount != printedCount) {
    printedCount = requestCount;
    Serial.printf("📥 Master membaca %lu× | ax=%.2f ay=%.2f az=%.2f | pitch=%.2f roll=%.2f | soil=%u | flags=0x%04X\n",
                  requestCount, lastAx, lastAy, lastAz, lastPitch, lastRoll,
                  (unsigned)lastSoilRaw, (unsigned)flags);
  }

  delay(1);   // beri waktu core idle; tidak menghambat Modbus (buffer UART)
}
