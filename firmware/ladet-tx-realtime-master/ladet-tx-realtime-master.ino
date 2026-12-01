/**
 * LADET TX MASTER — REALTIME + RS485 (Modbus RTU master)
 * =====================================================
 * Sama dengan `ladet-tx-realtime`: LoRa SF7 433 MHz, BW 125 kHz, CR 4/5,
 * payload ringkas `SAT=,DG=,DTH=,STATUS=`, watchdog 15 detik. Bedanya hanya
 * sumber data: sensor tidak lagi di I2C board ini, tetapi dibaca dari node
 * lereng lewat RS485 (Modbus fungsi 0x03).
 *
 *   [ADXL345 + BNO055 + SEN0308] → ESP32 SLAVE → RS485 6 m → ESP32 INI → LoRa → RX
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

// Telemetri baterai (opsional). Aktifkan setelah pembagi tegangan dipasang:
//   Baterai+ ── R1 100k ──┬── GPIO35
//                         └── R2 100k ── GND
#define BATTERY_MONITOR   0
#define BATTERY_PIN       35
#define BATTERY_RATIO     2.0f

// =====================================================
// SENSOR THRESHOLD (TUPOKSI) — sama dengan TX lama
// =====================================================
#define SOIL_THRESHOLD          0.60f
#define DELTA_G_THRESHOLD       0.50f
#define DELTA_THETA_THRESHOLD   5.0f
#define TILT_EMA_ALPHA          0.15f
#define TILT_WARMUP_MS          15000UL

// =====================================================
// SOIL CALIBRATION — sama dengan TX lama
// =====================================================
const float SOIL_ADC_DRY = 2826.0f;
const float SOIL_ADC_WET = 18.0f;
const float THETA_R      = 0.05f;
const float THETA_S      = 0.45f;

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
  uint16_t soilRaw;
  uint16_t seq;
  uint16_t flags;
  uint16_t uptime;
  uint16_t version;
};

float gBaseline = 1.0f;
float pitchBaseline = 0.0f;
float rollBaseline  = 0.0f;
float pitchFiltered = 0.0f;
float rollFiltered  = 0.0f;
float lastSaturation = 0.0f;
bool  tiltFilterReady = false;
unsigned long tiltWarmupUntilMs = 0;
bool wdtArmed = false;

// Deteksi slave berhenti memperbarui data (I2C macet / task hang).
uint16_t lastSlaveSeq = 0xFFFF;
uint8_t  sameSeqReads = 0;
uint16_t lastSlaveFlags = 0;
uint16_t lastSlaveVersion = 0;
uint8_t  lastMbError = 0;
uint16_t slaveFailCount = 0;         // gagal berturut-turut
unsigned long lastSlaveRecoverMs = 0;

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
    float gSum = 0.0f, pSum = 0.0f, rSum = 0.0f;
    int ok = 0, tiltOk = 0;

    for (int i = 0; i < samples; i++) {
      RemoteData r;
      if (readSlave(r)) {
        ok++;
        gSum += vectorToG(r.ax, r.ay, r.az);
        if (!(r.flags & FLAG_BNO_FAIL)) { pSum += r.pitch; rSum += r.roll; tiltOk++; }
      }
      delay(50);
    }

    if (ok >= samples / 2 && tiltOk > 0) {
      gBaseline     = gSum / ok;
      pitchBaseline = pSum / tiltOk;
      rollBaseline  = rSum / tiltOk;
      pitchFiltered = pitchBaseline;
      rollFiltered  = rollBaseline;
      tiltFilterReady = true;
      Serial.printf("Baseline terkunci: G0=%.3f g | pitch=%.2f roll=%.2f derajat (%d sampel)\n",
                    gBaseline, pitchBaseline, rollBaseline, ok);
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
      tiltFilterReady = true;
    } else {
      pitchFiltered += TILT_EMA_ALPHA * (r.pitch - pitchFiltered);
      rollFiltered  += TILT_EMA_ALPHA * (r.roll  - rollFiltered);
    }
  }

  float dp = pitchFiltered - pitchBaseline;
  float dr = rollFiltered  - rollBaseline;
  data.deltaTheta = sqrt(dp * dp + dr * dr);
  if (isnan(data.deltaTheta)) data.deltaTheta = 0.0f;

  if (millis() < tiltWarmupUntilMs) data.deltaTheta = 0.0f;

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
bool sendRealtimePacket(const SensorData& d) {
  char pkt[112];
#if BATTERY_MONITOR
  snprintf(pkt, sizeof(pkt), "SAT=%.3f,DG=%.3f,DTH=%.2f,VBAT=%.2f,STATUS=%s",
           d.saturation, d.deltaG, d.deltaTheta, readBatteryVolts(), d.status);
#else
  snprintf(pkt, sizeof(pkt), "SAT=%.3f,DG=%.3f,DTH=%.2f,STATUS=%s",
           d.saturation, d.deltaG, d.deltaTheta, d.status);
#endif

  LoRa.idle();
  if (!LoRa.beginPacket()) {
    Serial.println("❌ LoRa beginPacket gagal");
    return false;
  }
  LoRa.print(pkt);
  int ok = LoRa.endPacket();

  Serial.printf("📤 TX [SF7 %dB, slave#%u v%u]: %s → %s\n",
                (int)strlen(pkt), (unsigned)lastSlaveSeq, (unsigned)lastSlaveVersion,
                pkt, ok == 1 ? "OK" : "GAGAL");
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
