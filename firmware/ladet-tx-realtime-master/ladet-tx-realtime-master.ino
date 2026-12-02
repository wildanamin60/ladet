/**
 * LADET TX MASTER — REALTIME + RS485 (Modbus RTU master)
 * =====================================================
 * Sama dengan `ladet-tx-realtime`: LoRa SF7 433 MHz, BW 125 kHz, CR 4/5,
 * watchdog 15 detik. Bedanya hanya sumber data: sensor tidak lagi di I2C board
 * ini, tetapi dibaca dari node lereng lewat RS485 (Modbus fungsi 0x03).
 *
 *   [ADXL345 + BNO055 + SEN0308] → ESP32 SLAVE → RS485 6 m → ESP32 INI → LoRa → RX
 *
 * Payload: `SAT=,DG=,DTH=,[RTT=,]SEQ=,STATUS=`. Setiap paket membawa nomor urut
 * (`SEQ`), dan RX membalas `ACK=<seq>`; selisih waktunya dipakai mengukur RTT
 * supaya kolom Delay di CSV berisi angka nyata (delay satu arah = RTT/2).
 * RTT paket ini ikut dikirim di paket BERIKUTNYA — jadi angka yang dicatat RX
 * selalu satu paket di belakang. TX tetap mengirim tiap 2 detik.
 *
 * Yang dihitung di sini tetap sama seperti firmware TX lama — baseline, Δg, Δθ
 * (EMA 0,15), pemanasan 15 detik, dan tupoksi status per sensor — supaya angka
 * yang diterima RX identik dengan hasil pengujian sebelumnya.
 *
 * Wiring board ini:
 *   LoRa SX1278 : SCK=18, MISO=19, MOSI=25, SS=5, RST=14, DIO0=4
 *   MAX485      : RO=16, DI=17, DE+RE=26   ← JANGAN 4 (dipakai DIO0 LoRa)
 *   Baud RS485  : 9600 8N1, slave ID 1
 *
 * Kalau gagal membaca slave, paket TIDAK dikirim. Lebih baik ada lubang di
 * grafik daripada RX menerima angka lama yang terlihat seperti data baru.
 *
 * Library: LoRa (sandeepmistry), ModbusMaster (4-20ma).
 */

#include <Arduino.h>
#include <SPI.h>
#include <LoRa.h>
#include <math.h>
#include <ModbusMaster.h>
#include <esp_system.h>
#include <esp_task_wdt.h>

// =====================================================
// PIN CONFIGURATION
// =====================================================
#define LORA_SCK      18
#define LORA_MISO     19
#define LORA_MOSI     25
#define LORA_SS       5
#define LORA_RST      14
#define LORA_DIO0     4

#define RS485_RX_PIN  16
#define RS485_TX_PIN  17
#define RS485_DE_PIN  26     // DE+RE disatukan; auto-direction: pakai -1
#define RS485_BAUD    9600UL
#define SLAVE_ID      1

// =====================================================
// LORA CONFIGURATION (SF7 PERMANEN UNTUK REALTIME)
// =====================================================
#define LORA_FREQUENCY    433E6
#define LORA_BW           125E3
#define LORA_CR           5
#define LORA_SF           7
#define LORA_SYNC_WORD    0x12
// 4 dBm terbukti stabil pada regulator AMS1117 tanpa brownout
#define LORA_TX_POWER     4

#define PACKET_INTERVAL   2000UL   // kirim setiap 2 detik
#define WDT_TIMEOUT_MS    15000    // watchdog 15 detik → reboot cepat jika hang

// Jendela tunggu ACK dari RX ("ACK=<seq>"), dibuka tepat setelah paket data
// terkirim. RX membalas dalam beberapa milidetik, jadi 500 ms longgar di
// SF7/125 kHz (bisa memuat ±10× airtime ACK). Kalau ACK tidak datang, delay
// tetap kosong — lebih baik kosong daripada angka karangan.
#define ACK_WINDOW_MS     500UL

// Telemetri baterai (opsional). Aktifkan setelah pembagi tegangan dipasang:
//   Baterai+ ── R1 100k ──┬── GPIO35
//                         └── R2 100k ── GND
#define BATTERY_MONITOR   0
#define BATTERY_PIN       35
#define BATTERY_RATIO     2.0f

// =====================================================
// KALIBRASI — SATU SUMBER: config/ladet-calibration.json
// =====================================================
// Header di bawah di-generate dari JSON itu (`npm run config:sync`) dan JSON
// yang sama juga dibaca web lewat lib/thresholds.ts. Jadi angka firmware dan
// angka dashboard tidak bisa lagi berbeda tanpa ketahuan.
//
// JANGAN menulis ulang angka di file ini — ubah JSON-nya, lalu sync.
#include "ladet-config.h"

// Nama pendek supaya kode di bawah tetap terbaca.
#define DELTA_THETA      DELTA_THETA_THRESHOLD

// =====================================================
// PETA REGISTER SLAVE (harus sama dengan ladet-slave-sensor)
// =====================================================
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

#define FLAG_ADXL_FAIL  0x0001
#define FLAG_BNO_FAIL   0x0002
#define FLAG_SOIL_FAIL  0x0004

// =====================================================
// OBJECTS & BASELINE
// =====================================================
ModbusMaster node;

struct RemoteData {
  float    ax, ay, az;      // m/s²
  float    pitch, roll;     // deg
  float    yaw;             // deg (-180..+180)
  uint16_t soilRaw;
  uint16_t seq;
  uint16_t flags;
  uint16_t uptime;
  uint16_t version;
};

float gBaseline = 1.0f;
float pitchBaseline = 0.0f;
float rollBaseline  = 0.0f;
float yawBaseline   = 0.0f;
float pitchFiltered = 0.0f;
float rollFiltered  = 0.0f;
float yawFiltered   = 0.0f;
float lastSaturation = 0.0f;
bool  tiltFilterReady = false;
unsigned long tiltWarmupUntilMs = 0;
bool wdtArmed = false;

// Vektor gravitasi satuan saat baseline. Δθ dihitung sebagai sudut antara
// vektor sekarang dan vektor ini — satu angka untuk semua arah kemiringan
// (kiri/kanan, depan/belakang, atas/bawah), bukan hanya dua sumbu.
float baseUx = 0.0f, baseUy = 0.0f, baseUz = 1.0f;

// Deteksi slave berhenti memperbarui data (I2C macet / task hang).
uint16_t lastSlaveSeq = 0xFFFF;
uint8_t  sameSeqReads = 0;
uint16_t lastSlaveFlags = 0;
uint16_t lastSlaveVersion = 0;
uint8_t  lastMbError = 0;
uint16_t slaveFailCount = 0;         // gagal berturut-turut
unsigned long lastSlaveRecoverMs = 0;

// Nomor urut paket + RTT hasil ACK. RX membalas "ACK=<seq>"; selisih micros
// sejak paket dikirim itulah RTT (bolak-balik), jadi delay satu arah = RTT/2 —
// konvensi yang sama dengan TX skripsi supaya angka CSV bisa dibandingkan.
//
// Catatan: RTT paket ini baru bisa dikirim di paket BERIKUTNYA, jadi angka
// delay yang tersimpan di RX selalu satu paket (±2 dtk) di belakang.
uint32_t lastSentSeq         = 0;
unsigned long lastSentMicros = 0;
float lastRttMs              = -1.0f;

struct SensorData {
  float saturation;
  float deltaG;
  float deltaTheta;
  const char* status;
};

// =====================================================
// RS485 / MODBUS
// =====================================================
void preTransmission()  { digitalWrite(RS485_DE_PIN, HIGH); }
void postTransmission() { digitalWrite(RS485_DE_PIN, LOW);  }

void initRs485() {
  Serial2.begin(RS485_BAUD, SERIAL_8N1, RS485_RX_PIN, RS485_TX_PIN);
  pinMode(RS485_DE_PIN, OUTPUT);
  digitalWrite(RS485_DE_PIN, LOW);
  node.begin(SLAVE_ID, Serial2);
  node.preTransmission(preTransmission);
  node.postTransmission(postTransmission);
}

/** Pulihkan UART + ModbusMaster tanpa me-restart ESP32. */
void recoverRs485() {
  Serial.println("♻️  RS485: init ulang Serial2 + ModbusMaster");
  Serial2.end();
  delay(30);
  initRs485();
  sameSeqReads = 0;
  lastSlaveSeq = 0xFFFF;
}

/**
 * Baca 10 holding register mulai alamat 0 dalam satu transaksi.
 * ModbusMaster 2.0.1 memakai batas waktu tetap 2000 ms; kalau slave tidak
 * menjawab, satu panggilan ini memakan 2 detik — sama dengan PACKET_INTERVAL,
 * jadi tidak ada penumpukan percobaan.
 */
bool readSlave(RemoteData& r) {
  uint8_t res = node.readHoldingRegisters(REG_AX, REG_COUNT);
  if (res != node.ku8MBSuccess) {
    lastMbError = res;
    return false;
  }
  r.ax      = (int16_t)node.getResponseBuffer(REG_AX)      / 100.0f;
  r.ay      = (int16_t)node.getResponseBuffer(REG_AY)      / 100.0f;
  r.az      = (int16_t)node.getResponseBuffer(REG_AZ)      / 100.0f;
  r.pitch   = (int16_t)node.getResponseBuffer(REG_PITCH)   / 100.0f;
  r.roll    = (int16_t)node.getResponseBuffer(REG_ROLL)    / 100.0f;
  r.soilRaw =          node.getResponseBuffer(REG_SOIL_RAW);
  r.seq     =          node.getResponseBuffer(REG_SEQ);
  r.flags   =          node.getResponseBuffer(REG_FLAGS);
  r.uptime  =          node.getResponseBuffer(REG_UPTIME);
  r.version =          node.getResponseBuffer(REG_VERSION);
  r.yaw     = (int16_t)node.getResponseBuffer(REG_YAW)     / 100.0f;
  return true;
}

/**
 * Nama galat ModbusMaster 2.0.1. Kode 0xE0..0xE3 di library ini TIDAK sama
 * dengan kode galat Modbus standar, jadi jangan diterjemahkan asal:
 *   0xE0 = balasan datang tapi alamat slave-nya lain
 *   0xE1 = balasan datang tapi nomor fungsinya lain
 *   0xE2 = tidak ada balasan lengkap sampai 2000 ms (paling sering: kabel/DE)
 *   0xE3 = balasan datang tapi CRC salah (frame rusak / baud / noise)
 */
const char* mbErrorName(uint8_t code) {
  switch (code) {
    case 0xE0: return "balasan dari alamat lain (ID slave tidak cocok)";
    case 0xE1: return "balasan datang tapi fungsi tidak cocok";
    case 0xE2: return "tidak ada balasan (timeout 2000 ms)";
    case 0xE3: return "CRC balasan salah (frame rusak)";
    case 0x01: return "slave: fungsi tidak didukung";
    case 0x02: return "slave: alamat register tidak ada";
    case 0x03: return "slave: jumlah/nilai register tidak valid";
    case 0x04: return "slave: gagal internal";
    default:   return "galat Modbus tak dikenal";
  }
}

/**
 * ModbusMaster mengosongkan RX sebelum mengirim, jadi byte yang tersisa setelah
 * transaksi gagal = ada sesuatu yang benar-benar masuk lewat kabel.
 *   ada byte  → ada pengirim, tapi frame/baud/ID-nya tidak cocok
 *   nol byte  → jalur benar-benar sunyi: A/B, DE/RE, GND, atau slave mati
 */
void dumpLeftover() {
  int n = Serial2.available();
  if (n <= 0) {
    Serial.println("   ↳ RX sunyi total: cek A/B, DE/RE, GND bersama, slave menyala?");
    return;
  }
  Serial.printf("   ↳ ada %d byte di RX: ", n);
  for (int i = 0; i < n && i < 16; i++) Serial.printf("%02X ", Serial2.read());
  Serial.println();
  while (Serial2.available()) Serial2.read();
}

/**
 * Cek slave saat boot. Kalau ID 1 tidak menjawab, coba ID 2 dan 3 — supaya
 * kelihatan kalau slave ter-flash dengan ID lain, bukan langsung dituduh kabel.
 */
void probeSlave() {
  for (uint8_t id = 1; id <= 3; id++) {
    node.begin(id, Serial2);
    RemoteData r;
    if (readSlave(r)) {
      lastSlaveVersion = r.version;
      Serial.printf("SLAVE           : OK di ID %u (versi %u, seq %u, flags 0x%04X)\n",
                    (unsigned)id, (unsigned)r.version, (unsigned)r.seq, (unsigned)r.flags);
      if (id != SLAVE_ID) {
        Serial.printf("⚠️  Slave memakai ID %u, sketch ini mengharapkan %u — samakan SLAVE_ID\n",
                      (unsigned)id, (unsigned)SLAVE_ID);
      }
      if (id != SLAVE_ID) node.begin(SLAVE_ID, Serial2);
      return;
    }
    Serial.printf("SLAVE ID %u      : tidak menjawab (%s)\n", (unsigned)id, mbErrorName(lastMbError));
    dumpLeftover();
  }
  node.begin(SLAVE_ID, Serial2);
  Serial.println("SLAVE           : tidak ada balasan — baseline akan mengulang terus");
}

// =====================================================
// HELPERS
// =====================================================
const char* resetReasonName() {
  switch (esp_reset_reason()) {
    case ESP_RST_POWERON:   return "POWERON";
    case ESP_RST_EXT:       return "EXT_RESET";
    case ESP_RST_SW:        return "SW_RESTART";
    case ESP_RST_PANIC:     return "PANIC";
    case ESP_RST_INT_WDT:   return "INT_WDT";
    case ESP_RST_TASK_WDT:  return "TASK_WDT";
    case ESP_RST_WDT:       return "WDT";
    case ESP_RST_BROWNOUT:  return "BROWNOUT";
    default:                return "UNKNOWN";
  }
}

void setupWatchdog() {
  esp_task_wdt_config_t cfg = {};
  cfg.timeout_ms     = WDT_TIMEOUT_MS;
  cfg.idle_core_mask = 0;
  cfg.trigger_panic  = true;

  esp_err_t err = esp_task_wdt_reconfigure(&cfg);
  if (err != ESP_OK) err = esp_task_wdt_init(&cfg);
  esp_err_t addErr = esp_task_wdt_add(NULL);
  wdtArmed = (err == ESP_OK) && (addErr == ESP_OK || addErr == ESP_ERR_INVALID_ARG);
  Serial.printf("Watchdog TX     : %s (%d detik)\n", wdtArmed ? "aktif" : "nonaktif", WDT_TIMEOUT_MS / 1000);
}

uint8_t loraRegRead(uint8_t reg) {
  SPI.beginTransaction(SPISettings(8000000, MSBFIRST, SPI_MODE0));
  digitalWrite(LORA_SS, LOW);
  SPI.transfer(reg & 0x7F);
  uint8_t val = SPI.transfer(0x00);
  digitalWrite(LORA_SS, HIGH);
  SPI.endTransaction();
  return val;
}

bool initLoRaRadio() {
  LoRa.end();
  delay(20);
  SPI.begin(LORA_SCK, LORA_MISO, LORA_MOSI, LORA_SS);
  LoRa.setPins(LORA_SS, LORA_RST, LORA_DIO0);

  for (int i = 1; i <= 3; i++) {
    if (LoRa.begin(LORA_FREQUENCY)) {
      LoRa.setSpreadingFactor(LORA_SF);
      LoRa.setSignalBandwidth(LORA_BW);
      LoRa.setCodingRate4(LORA_CR);
      LoRa.setTxPower(LORA_TX_POWER);
      LoRa.setSyncWord(LORA_SYNC_WORD);
      LoRa.enableCrc();
      LoRa.idle();
      return true;
    }
    delay(100);
  }
  return false;
}

void ensureRadioHealthy() {
  uint8_t ver = loraRegRead(0x42);
  uint8_t op  = loraRegRead(0x01);
  if (ver != 0x12 || (op & 0x80) == 0) {
    Serial.printf("♻️  TX RADIO tidak sehat (VER=0x%02X OP=0x%02X) → re-init\n", ver, op);
    if (initLoRaRadio()) {
      Serial.println("   ✅ TX RADIO pulih (SF7)");
    } else {
      Serial.println("❌ TX RADIO gagal pulih → restart ESP32");
      Serial.flush();
      delay(200);
      ESP.restart();
    }
  }
}

// =====================================================
// SENSOR (dari slave) & BASELINE
// =====================================================
float calculateSaturation(int raw) {
  float ratio = (SOIL_ADC_DRY - raw) / (SOIL_ADC_DRY - SOIL_ADC_WET);
  ratio = constrain(ratio, 0.0f, 1.0f);
  float theta = THETA_R + ratio * (THETA_S - THETA_R);
  return constrain((theta - THETA_R) / (THETA_S - THETA_R), 0.0f, 1.0f);
}

/** Magnitudo vektor accel dalam satuan g. */
float vectorToG(float ax, float ay, float az) {
  return sqrt(ax * ax + ay * ay + az * az) / 9.80665f;
}

// =====================================================
// KEMIRINGAN 3 SUMBU + TITIK NOL ADAPTIF
// =====================================================
// Slave hanya mengirim pitch & roll (dari vektor gravitasi BNO055). Dua sudut
// itu SUDAH mewakili arah vektor gravitasi di ruang 3D, jadi bisa dibalik
// menjadi vektor satuan:
//
//   pitch = atan2(-x, sqrt(y²+z²))  →  ux = -sin(p)
//   roll  = atan2(y, z)             →  uy =  cos(p)·sin(r),  uz = cos(p)·cos(r)
//
// Δθ = sudut antara vektor sekarang dan vektor baseline. Ini menangkap
// kemiringan ke SEMUA arah (kiri/kanan, depan/belakang, atas/bawah) dalam satu
// angka, bukan penjumlahan dua sumbu seperti sebelumnya (sqrt(dp²+dr²)) yang
// melebih-lebihkan dan buta terhadap kombinasi arah.
//
// Catatan fisika: akselerometer mengukur PERUBAHAN ORIENTASI, bukan
// perpindahan. Pergeseran datar tanpa kemiringan tidak akan terlihat oleh
// sensor apa pun di node ini — bukan keterbatasan kode.
void tiltUnitFromPR(float pitch, float roll, float& ux, float& uy, float& uz) {
  float p = pitch * DEG_TO_RAD;
  float r = roll  * DEG_TO_RAD;
  ux = -sinf(p);
  uy =  cosf(p) * sinf(r);
  uz =  cosf(p) * cosf(r);
}

/** Sudut (derajat) antara arah sekarang dan arah baseline. */
float tiltAngleDeg(float pitch, float roll) {
  float ux, uy, uz;
  tiltUnitFromPR(pitch, roll, ux, uy, uz);
  float dot = ux * baseUx + uy * baseUy + uz * baseUz;
  if (dot >  1.0f) dot =  1.0f;
  if (dot < -1.0f) dot = -1.0f;
  return acosf(dot) * RAD_TO_DEG;
}

/** Bungkus selisih sudut ke -180..+180° agar tidak melompat di batas ±180°. */
float wrapDeg180(float d) {
  while (d >  180.0f) d -= 360.0f;
  while (d < -180.0f) d += 360.0f;
  return d;
}

/** Jadikan posisi terfilter saat ini sebagai titik nol baru. */
void rebaseTilt() {
  pitchBaseline = pitchFiltered;
  rollBaseline  = rollFiltered;
  yawBaseline   = yawFiltered;
  tiltUnitFromPR(pitchBaseline, rollBaseline, baseUx, baseUy, baseUz);
}

// ── Titik nol adaptif (5 menit stabil) ─────────────────────────────────
// Kalau lereng bergeser lalu BERHENTI di posisi baru dan bertahan
// TILT_AUTOZERO_STABLE_MS tanpa perubahan berarti, posisi itu dijadikan
// titik nol supaya pergeseran lama tidak terus dihitung sebagai bahaya.
//
// Pengaman:
//   - hanya untuk simpangan antara autoZeroMin..ambang BAHAYA, jadi kondisi
//     yang sedang BAHAYA tidak pernah dihapus;
//   - "stabil" berarti sebaran Δθ dalam jendela <= autoZeroBand. Creep yang
//     terus bertambah tidak pernah memenuhi syarat ini, jadi gerakan lambat
//     tapi berkelanjutan tetap terdeteksi.
bool  azTracking = false;
unsigned long azSinceMs = 0;
float azMin = 0.0f, azMax = 0.0f;
uint16_t azApplied = 0;
float azLastAbsorbed = 0.0f;

void autozeroTick(float dth) {
#if TILT_AUTOZERO_ENABLED
  if (millis() < tiltWarmupUntilMs) { azTracking = false; return; }
  // Mulai lacak kalau simpangan >= autoZeroMin (termasuk > 5° BAHAYA):
  // setelah bergeser lalu diam stabil selama 5 menit, posisi baru jadi 0°.
  if (dth < TILT_AUTOZERO_MIN) { azTracking = false; return; }

  if (!azTracking) {
    azTracking = true;
    azSinceMs  = millis();
    azMin = azMax = dth;
    return;
  }

  if (dth < azMin) azMin = dth;
  if (dth > azMax) azMax = dth;

  // Masih bergerak melebihi pita → jendela mulai ulang dari titik sekarang.
  if (azMax - azMin > TILT_AUTOZERO_BAND) {
    azSinceMs = millis();
    azMin = azMax = dth;
    return;
  }

  if (millis() - azSinceMs >= TILT_AUTOZERO_STABLE_MS) {
    azLastAbsorbed = azMax;
    azApplied++;
    rebaseTilt();
    azTracking = false;
    Serial.printf("🎯 Titik nol diperbarui: %.2f° diserap setelah %.0f menit stabil "
                  "(ke-%u). Baseline baru: pitch=%.2f roll=%.2f\n",
                  azLastAbsorbed, TILT_AUTOZERO_STABLE_MS / 60000.0f,
                  (unsigned)azApplied, pitchBaseline, rollBaseline);
  }
#else
  (void)dth;
#endif
}

/**
 * Ambil baseline dari node lereng. Kalau slave belum menjawab, coba lagi —
 * TIDAK me-restart ESP32. Dulu restart membuat board masuk boot-loop dan
 * justru menyulitkan mencari masalah kabel.
 */
void takeBaseline() {
  Serial.println("Mengkalibrasi baseline dari sensor lereng (RS485)...");
  delay(1500);   // beri slave waktu menyala + sensor stabil

  const int samples = 20;

  for (int attempt = 1; ; attempt++) {
    float gSum = 0.0f, pSum = 0.0f, rSum = 0.0f, ySum = 0.0f, yRef = 0.0f;
    int ok = 0, tiltOk = 0;

    for (int i = 0; i < samples; i++) {
      RemoteData r;
      if (readSlave(r)) {
        ok++;
        gSum += vectorToG(r.ax, r.ay, r.az);
        if (!(r.flags & FLAG_BNO_FAIL)) {
          if (tiltOk == 0) yRef = r.yaw;
          pSum += r.pitch;
          rSum += r.roll;
          ySum += wrapDeg180(r.yaw - yRef);
          tiltOk++;
        }
      }
      delay(50);
    }

    if (ok >= samples / 2 && tiltOk > 0) {
      gBaseline     = gSum / ok;
      pitchBaseline = pSum / tiltOk;
      rollBaseline  = rSum / tiltOk;
      yawBaseline   = wrapDeg180(yRef + ySum / tiltOk);
      pitchFiltered = pitchBaseline;
      rollFiltered  = rollBaseline;
      yawFiltered   = yawBaseline;
      tiltFilterReady = true;
      rebaseTilt();          // hitung vektor satuan baseline
      azTracking = false;    // mulai hitung ulang jendela auto-zero
      Serial.printf("Baseline terkunci: G0=%.3f g | pitch=%.2f roll=%.2f yaw=%.2f derajat (%d sampel)\n",
                    gBaseline, pitchBaseline, rollBaseline, yawBaseline, ok);
      return;
    }

    if (ok == 0) {
      Serial.printf("Percobaan %d: slave tidak menjawab (%s)\n", attempt, mbErrorName(lastMbError));
      dumpLeftover();
    } else if (tiltOk == 0) {
      Serial.printf("Percobaan %d: %d sampel terbaca tapi BNO055 di slave gagal (flags 0x%04X)\n",
                    attempt, ok, (unsigned)lastSlaveFlags);
    } else {
      Serial.printf("Percobaan %d: hanya %d/%d sampel terbaca\n", attempt, ok, samples);
    }

    if (attempt % 3 == 0) {
      Serial.println("   Cek: slave menyala & Serial Monitor-nya menampilkan "
                     "'Master membaca N×'? A/B tertukar? DE/RE tersambung? GND bersama?");
    }
    Serial.println("   Ulangi dalam 3 detik...");
    delay(3000);
  }
}

SensorData buildSensorData(const RemoteData& r) {
  SensorData data;

  float gNow = vectorToG(r.ax, r.ay, r.az);
  data.deltaG = fabs(gNow - gBaseline);
  if (isnan(data.deltaG)) data.deltaG = 0.0f;

  // BNO gagal dibaca → pertahankan nilai filter terakhir, sama seperti TX lama
  // (lompatan ke 0° akan terbaca sebagai BAHAYA palsu).
  if (!(r.flags & FLAG_BNO_FAIL)) {
    if (!tiltFilterReady) {
      pitchFiltered = r.pitch;
      rollFiltered  = r.roll;
      yawFiltered   = r.yaw;
      tiltFilterReady = true;
    } else {
      pitchFiltered += TILT_EMA_ALPHA * (r.pitch - pitchFiltered);
      rollFiltered  += TILT_EMA_ALPHA * (r.roll  - rollFiltered);
      yawFiltered    = wrapDeg180(yawFiltered + TILT_EMA_ALPHA * wrapDeg180(r.yaw - yawFiltered));
    }
  }

  // Δθ = gabungan kemiringan 3D (pitch/roll) + putaran horizontal (yaw).
  if (isnan(pitchFiltered) || isnan(rollFiltered) || isnan(yawFiltered)) {
    data.deltaTheta = 0.0f;
  } else {
    auto combinedDelta = [&]() {
      float dt = tiltAngleDeg(pitchFiltered, rollFiltered);
      float dy = fabsf(wrapDeg180(yawFiltered - yawBaseline));
      return sqrtf(dt * dt + dy * dy);
    };
    float dth = combinedDelta();
    autozeroTick(dth);                               // mungkin memindah titik nol
    dth = combinedDelta();                           // hitung ulang setelah rebase
    data.deltaTheta = (millis() < tiltWarmupUntilMs) ? 0.0f : dth;
  }

  // Probe tanah lepas (ADC 0 / 4095) tidak boleh berubah jadi "tanah jenuh":
  // pakai saturasi valid terakhir.
  if (r.flags & FLAG_SOIL_FAIL) {
    data.saturation = lastSaturation;
  } else {
    data.saturation = calculateSaturation(r.soilRaw);
    lastSaturation  = data.saturation;
  }

  if (data.deltaTheta > DELTA_THETA_THRESHOLD) {
    data.status = "BAHAYA";
  } else if (data.deltaG > DELTA_G_THRESHOLD) {
    data.status = "WASPADA";
  } else if (data.saturation > SOIL_THRESHOLD) {
    data.status = "HATI-HATI";
  } else {
    data.status = "AMAN";
  }

  return data;
}

#if BATTERY_MONITOR
float readBatteryVolts() {
  uint32_t total = 0;
  for (int i = 0; i < 8; i++) {
    total += analogReadMilliVolts(BATTERY_PIN);
    delay(2);
  }
  return (total / 8.0f) / 1000.0f * BATTERY_RATIO;
}
#endif

// =====================================================
// PENGIRIMAN LoRa (format identik dengan TX realtime)
// =====================================================
/**
 * Buka jendela dengar setelah paket data terkirim dan hitung RTT dari ACK RX.
 *
 * Hanya menyentuh lastRttMs; tidak pernah menahan loop lebih lama dari
 * windowMs, dan watchdog tetap di-reset di dalamnya. ACK dengan seq yang tidak
 * cocok diabaikan (bisa jadi sisa paket sebelumnya).
 */
void listenForAck(unsigned long windowMs) {
  LoRa.receive();
  unsigned long start = millis();
  while (millis() - start < windowMs) {
    if (wdtArmed) esp_task_wdt_reset();
    if (LoRa.parsePacket() > 0) {
      String in = "";
      while (LoRa.available()) in += (char)LoRa.read();
      in.trim();
      if (in.startsWith("ACK=") && lastSentMicros > 0) {
        uint32_t seq = (uint32_t)in.substring(4).toInt();
        if (seq == lastSentSeq) lastRttMs = (micros() - lastSentMicros) / 1000.0f;
      }
    }
    delay(5);
  }
}

bool sendRealtimePacket(const SensorData& d) {
  char pkt[112];
  char vbatFrag[16] = "";
  char rttFrag[16]  = "";

#if BATTERY_MONITOR
  snprintf(vbatFrag, sizeof(vbatFrag), "VBAT=%.2f,", readBatteryVolts());
#endif
  // RTT paket sebelumnya. Kalau ACK belum pernah masuk, field ini sengaja tidak
  // dikirim supaya RX tahu delay masih kosong (bukan 0 ms).
  if (lastRttMs >= 0.0f) snprintf(rttFrag, sizeof(rttFrag), "RTT=%.1f,", lastRttMs);

  // SEQ wajib: RX memakainya untuk membalas ACK=<seq>. Tanpa itu TX tidak bisa
  // tahu ACK mana milik paket mana, dan RTT tidak terukur.
  int len = snprintf(pkt, sizeof(pkt), "SAT=%.3f,DG=%.3f,DTH=%.2f,%s%sSEQ=%u,STATUS=%s",
                     d.saturation, d.deltaG, d.deltaTheta,
                     vbatFrag, rttFrag, (unsigned)lastSentSeq, d.status);
  if (len <= 0 || len >= (int)sizeof(pkt)) {
    Serial.println("❌ Payload TX terpotong — paket tidak dikirim");
    return false;
  }

  LoRa.idle();
  if (!LoRa.beginPacket()) {
    Serial.println("❌ LoRa beginPacket gagal");
    return false;
  }
  LoRa.print(pkt);
  lastSentMicros = micros();
  int ok = LoRa.endPacket();

  Serial.printf("📤 TX [SF7 %dB, slave#%u v%u, seq %u]: %s → %s\n",
                (int)strlen(pkt), (unsigned)lastSlaveSeq, (unsigned)lastSlaveVersion,
                (unsigned)lastSentSeq, pkt, ok == 1 ? "OK" : "GAGAL");

  if (ok == 1) {
    listenForAck(ACK_WINDOW_MS);
    lastSentSeq++;                       // RTT paket ini dipakai di paket berikutnya
  }
  return ok == 1;
}

/** Sisa waktu jendela kirim; watchdog tetap di-reset di sini. */
void waitRest(unsigned long startMs) {
  while (millis() - startMs < PACKET_INTERVAL) {
    if (wdtArmed) esp_task_wdt_reset();
    delay(50);
  }
}

// =====================================================
// SETUP & LOOP
// =====================================================
void setup() {
  Serial.begin(115200);
  unsigned long t0 = millis();
  while (!Serial && millis() - t0 < 1200UL) delay(10);

  Serial.println();
  Serial.println("==================================================");
  Serial.println("   LADET TX MASTER — REALTIME + RS485 MODBUS");
  Serial.println("==================================================");
  Serial.printf("Reset terakhir  : %s\n", resetReasonName());

#if BATTERY_MONITOR
  analogReadResolution(12);
  analogSetPinAttenuation(BATTERY_PIN, ADC_11db);
#endif

  initRs485();
  Serial.printf("RS485           : %lu baud, slave ID %u, DE/RE=GPIO%d\n",
                (unsigned long)RS485_BAUD, (unsigned)SLAVE_ID, RS485_DE_PIN);

  // Cek slave sekali di awal supaya masalah kabel/ID langsung terlihat.
  probeSlave();

  if (!initLoRaRadio()) {
    Serial.println("❌ LoRa SX1278 tidak merespons → restart");
    Serial.flush();
    delay(200);
    ESP.restart();
  }
  Serial.printf("LoRa SX1278     : OK (433 MHz, SF7, BW %lu kHz, %d dBm)\n",
                (unsigned long)(LORA_BW / 1000), LORA_TX_POWER);

  takeBaseline();
  tiltWarmupUntilMs = millis() + TILT_WARMUP_MS;
  Serial.printf("Pemanasan kemiringan %lu detik (DTH diabaikan sementara)\n",
                TILT_WARMUP_MS / 1000);

  setupWatchdog();
  Serial.println("▶️  Streaming realtime dimulai...");
}

void loop() {
  if (wdtArmed) esp_task_wdt_reset();

  ensureRadioHealthy();

  unsigned long startMs = millis();

  RemoteData r;
  if (!readSlave(r)) {
    slaveFailCount++;
    Serial.printf("⚠️  Slave gagal dibaca (%s) — paket tidak dikirim [#%u]\n",
                  mbErrorName(lastMbError), (unsigned)slaveFailCount);
    if (slaveFailCount == 1) dumpLeftover();   // sekali saja, jangan spam tiap 2 dtk

    // 10 kali gagal berturut-turut (±20 dtk): coba pulihkan UART, maksimal
    // sekali per 5 detik supaya tidak mengulang terus saat kabel benar-benar lepas.
    if (slaveFailCount >= 10 && millis() - lastSlaveRecoverMs >= 5000UL) {
      lastSlaveRecoverMs = millis();
      recoverRs485();
    }
    waitRest(startMs);
    return;
  }
  slaveFailCount = 0;
  lastSlaveVersion = r.version;
  lastSlaveFlags = r.flags;

  // SEQ slave naik tiap 100 ms. Sama terus = slave hang / I2C macet: data lama
  // tidak boleh dikirim sebagai data baru.
  if (r.seq == lastSlaveSeq) {
    sameSeqReads++;
    if (sameSeqReads >= 2) {
      Serial.printf("⚠️  Slave tidak memperbarui data (seq %u tetap) — paket tidak dikirim\n",
                    (unsigned)r.seq);
      lastSlaveSeq = r.seq;
      sameSeqReads = 0;
      if (millis() - lastSlaveRecoverMs >= 5000UL) {
        lastSlaveRecoverMs = millis();
        recoverRs485();
      }
      waitRest(startMs);
      return;
    }
  } else {
    sameSeqReads = 0;
    lastSlaveSeq = r.seq;
  }

  if (r.flags) {
    Serial.printf("ℹ️  Flag slave 0x%04X%s%s%s\n", (unsigned)r.flags,
                  (r.flags & FLAG_ADXL_FAIL) ? " ADXL_GAGAL" : "",
                  (r.flags & FLAG_BNO_FAIL)  ? " BNO_GAGAL"  : "",
                  (r.flags & FLAG_SOIL_FAIL) ? " SOIL_GAGAL" : "");
  }

  SensorData d = buildSensorData(r);
  if (!sendRealtimePacket(d)) {
    initLoRaRadio();
  }

  waitRest(startMs);
}
