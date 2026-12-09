/**
 * LADET TX MASTER — MODE SKRIPSI + RS485 (Modbus RTU master)
 * ============================================================
 * Salinan `ladet-tx-skripsi` (LoRa 433 MHz, BW 500 kHz, 14 dBm, protokol
 * TYPE=DATA,SEQ=...,RTT=...,STATUS=...,SF=..., ACK window, loraTransmitTimed)
 * dengan sumber data dari node lereng lewat RS485 (Modbus fungsi 0x03).
 *
 *   [ADXL345 + BNO055 + SEN0308] → ESP32 SLAVE → RS485 6 m → ESP32 INI → LoRa → RX
 *
 * Wiring board ini:
 *   LoRa SX1278 : SCK=18, MISO=19, MOSI=25, SS=5, RST=14, DIO0=4
 *   MAX485      : RO=16, DI=17, DE+RE=26   ← JANGAN 4 (dipakai DIO0 LoRa)
 *   Baud RS485  : 9600 8N1, slave ID 1
 *
 * Ganti LORA_SF (7 / 9 / 12) lalu upload ulang untuk tiap skenario pengujian.
 * Firmware `ladet-rx-skripsi` TIDAK berubah.
 */

#include <Arduino.h>
#include <SPI.h>
#include <LoRa.h>
#include <math.h>
#include <ModbusMaster.h>
#include <esp_system.h>
#include <esp_task_wdt.h>
#include "ladet-config.h"

// Mode skripsi: pakai 5 detik seperti ladet-tx-skripsi asli. Config global
// memakai 10 detik untuk mode realtime.
#undef  TILT_WARMUP_MS
#define TILT_WARMUP_MS 5000UL

#define LADET_PROFILE_THESIS 1
#define DELTA_THETA          DELTA_THETA_THRESHOLD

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
// LORA CONFIGURATION (SKRIPSI — identik dengan ladet-tx-skripsi)
// =====================================================
#define LORA_FREQUENCY    433E6
#define LORA_BW           500E3
#define LORA_CR           5
#define LORA_SF           9      // 7 / 9 / 12 sesuai skenario
#define LORA_SYNC_WORD    0x12
#define LORA_TX_POWER     14

#define PACKET_INTERVAL   2000UL
#define ACK_WINDOW_SF7    500UL
#define ACK_WINDOW_SF12   3200UL
#define WDT_TIMEOUT_MS    25000
#define TX_DONE_TIMEOUT_MS 12000UL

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
float tiltBaseline  = 0.0f;

float pitchFiltered = 0.0f;
float rollFiltered  = 0.0f;
float yawFiltered   = 0.0f;
float tiltFiltered  = 0.0f;
float lastSaturation = 0.0f;
bool  tiltFilterReady = false;
unsigned long tiltWarmupUntilMs = 0;

float baseUx = 0.0f, baseUy = 0.0f, baseUz = 1.0f;

uint16_t lastSlaveSeq = 0xFFFF;
uint8_t  sameSeqReads = 0;
uint16_t lastSlaveFlags = 0;
uint16_t lastSlaveVersion = 0;
uint8_t  lastMbError = 0;
uint16_t slaveFailCount = 0;
unsigned long lastSlaveRecoverMs = 0;

bool wdtArmed = false;
int  activeSF = LORA_SF;

int  nextSeq = 0;
int  lastSentSeq = -1;
unsigned long lastSentMicros = 0;
float lastRttMs = -1.0f;

struct SensorData {
  float theta;
  float sat;
  float g0;
  float g;
  float dg;
  float tiltX;
  float tiltY;
  float tiltZ;
  float dTiltX;
  float dTiltY;
  float dTiltZ;
  float dTheta;
  float theta0;
  float thetaM;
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

void recoverRs485() {
  Serial.println("♻️  RS485: init ulang Serial2 + ModbusMaster");
  Serial2.end();
  delay(30);
  initRs485();
  sameSeqReads = 0;
  lastSlaveSeq = 0xFFFF;
}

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

void probeSlave() {
  for (uint8_t id = 1; id <= 3; id++) {
    node.begin(id, Serial2);
    RemoteData r;
    if (readSlave(r)) {
      lastSlaveVersion = r.version;
      Serial.printf("SLAVE           : OK di ID %u (versi %u, seq %u, flags 0x%04X)\n",
                    (unsigned)id, (unsigned)r.version, (unsigned)r.seq, (unsigned)r.flags);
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
// HELPERS & LORA (identik dengan ladet-tx-skripsi)
// =====================================================
const char* resetReasonName() {
  switch (esp_reset_reason()) {
    case ESP_RST_POWERON:  return "POWERON";
    case ESP_RST_EXT:      return "EXT_RESET";
    case ESP_RST_SW:       return "SW_RESTART";
    case ESP_RST_PANIC:    return "PANIC";
    case ESP_RST_INT_WDT:  return "INT_WDT";
    case ESP_RST_TASK_WDT: return "TASK_WDT";
    case ESP_RST_WDT:      return "WDT";
    case ESP_RST_BROWNOUT: return "BROWNOUT";
    default:               return "UNKNOWN";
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
  Serial.printf("Watchdog        : %s (%d detik)\n", wdtArmed ? "aktif" : "nonaktif", WDT_TIMEOUT_MS / 1000);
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

void loraRegWrite(uint8_t reg, uint8_t value) {
  SPI.beginTransaction(SPISettings(8000000, MSBFIRST, SPI_MODE0));
  digitalWrite(LORA_SS, LOW);
  SPI.transfer(reg | 0x80);
  SPI.transfer(value);
  digitalWrite(LORA_SS, HIGH);
  SPI.endTransaction();
}

#define SX_OP_MODE     0x01
#define SX_IRQ_FLAGS   0x12
#define SX_MODE_TX     0x83
#define SX_IRQ_TX_DONE 0x08

bool loraTransmitTimed(unsigned long maxWaitMs) {
  loraRegWrite(SX_IRQ_FLAGS, 0xFF);
  loraRegWrite(SX_OP_MODE, SX_MODE_TX);
  unsigned long t0 = millis();
  while ((loraRegRead(SX_IRQ_FLAGS) & SX_IRQ_TX_DONE) == 0) {
    if (millis() - t0 > maxWaitMs) return false;
    if (wdtArmed) esp_task_wdt_reset();
    delay(1);
  }
  loraRegWrite(SX_IRQ_FLAGS, SX_IRQ_TX_DONE);
  return true;
}

bool initLoRaRadio() {
  LoRa.end();
  delay(20);
  SPI.begin(LORA_SCK, LORA_MISO, LORA_MOSI, LORA_SS);
  LoRa.setPins(LORA_SS, LORA_RST, LORA_DIO0);

  for (int i = 1; i <= 3; i++) {
    if (LoRa.begin(LORA_FREQUENCY)) {
      LoRa.setSpreadingFactor(activeSF);
      LoRa.setSignalBandwidth(LORA_BW);
      LoRa.setCodingRate4(LORA_CR);
      LoRa.setTxPower(LORA_TX_POWER);
      LoRa.setSyncWord(LORA_SYNC_WORD);
      LoRa.enableCrc();
      LoRa.receive();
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
    Serial.printf("TX RADIO tidak sehat (VER=0x%02X OP=0x%02X) -> re-init\n", ver, op);
    if (initLoRaRadio()) {
      Serial.printf("   radio pulih (SF%d)\n", activeSF);
    } else {
      Serial.println("radio gagal pulih -> restart ESP32");
      Serial.flush();
      delay(200);
      ESP.restart();
    }
  }
}

// =====================================================
// SENSOR & KEMIRINGAN 3 SUMBU + TITIK NOL ADAPTIF
// =====================================================
float calculateSaturation(int raw) {
  float ratio = (SOIL_ADC_DRY - raw) / (SOIL_ADC_DRY - SOIL_ADC_WET);
  ratio = constrain(ratio, 0.0f, 1.0f);
  float theta = THETA_R + ratio * (THETA_S - THETA_R);
  return constrain((theta - THETA_R) / (THETA_S - THETA_R), 0.0f, 1.0f);
}

float vectorToG(float ax, float ay, float az) {
  return sqrt(ax * ax + ay * ay + az * az) / 9.80665f;
}

float wrapDeg180(float d) {
  while (d >  180.0f) d -= 360.0f;
  while (d < -180.0f) d += 360.0f;
  return d;
}

void tiltUnitFromPR(float pitch, float roll, float& ux, float& uy, float& uz) {
  float p = pitch * DEG_TO_RAD;
  float r = roll  * DEG_TO_RAD;
  ux = -sinf(p);
  uy =  cosf(p) * sinf(r);
  uz =  cosf(p) * cosf(r);
}

float tiltAngleDeg(float pitch, float roll) {
  float ux, uy, uz;
  tiltUnitFromPR(pitch, roll, ux, uy, uz);
  float dot = ux * baseUx + uy * baseUy + uz * baseUz;
  if (dot >  1.0f) dot =  1.0f;
  if (dot < -1.0f) dot = -1.0f;
  return acosf(dot) * RAD_TO_DEG;
}

float tiltFromVerticalDeg(float pitch, float roll) {
  float cosT = cosf(pitch * DEG_TO_RAD) * cosf(roll * DEG_TO_RAD);
  if (cosT >  1.0f) cosT =  1.0f;
  if (cosT < -1.0f) cosT = -1.0f;
  return acosf(cosT) * RAD_TO_DEG;
}

void rebaseTilt() {
  pitchBaseline = pitchFiltered;
  rollBaseline  = rollFiltered;
  yawBaseline   = yawFiltered;
  tiltUnitFromPR(pitchBaseline, rollBaseline, baseUx, baseUy, baseUz);
}

bool  azTracking = false;
unsigned long azSinceMs = 0;
float azMin = 0.0f, azMax = 0.0f;

void autozeroTick(float dth) {
#if TILT_AUTOZERO_ENABLED
  if (millis() < tiltWarmupUntilMs) { azTracking = false; return; }
  if (dth < TILT_AUTOZERO_MIN) { azTracking = false; return; }

  if (!azTracking) {
    azTracking = true;
    azSinceMs  = millis();
    azMin = azMax = dth;
    return;
  }

  if (dth < azMin) azMin = dth;
  if (dth > azMax) azMax = dth;

  if (azMax - azMin > TILT_AUTOZERO_BAND) {
    azSinceMs = millis();
    azMin = azMax = dth;
    return;
  }

  if (millis() - azSinceMs >= TILT_AUTOZERO_STABLE_MS) {
    rebaseTilt();
    azTracking = false;
    Serial.printf("🎯 Titik nol diperbarui setelah %.0f menit stabil. Baseline baru: pitch=%.2f roll=%.2f yaw=%.2f\n",
                  TILT_AUTOZERO_STABLE_MS / 60000.0f, pitchBaseline, rollBaseline, yawBaseline);
  }
#else
  (void)dth;
#endif
}

void takeBaseline() {
  Serial.println("Kalibrasi baseline dari sensor lereng (RS485)...");
  delay(1500);

  const int samples = 20;

  for (int attempt = 1; ; attempt++) {
    float gSum = 0.0f, pSum = 0.0f, rSum = 0.0f, ySum = 0.0f, yRef = 0.0f, tSum = 0.0f;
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
          tSum += tiltFromVerticalDeg(r.pitch, r.roll);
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
      tiltBaseline  = tSum / tiltOk;
      pitchFiltered = pitchBaseline;
      rollFiltered  = rollBaseline;
      yawFiltered   = yawBaseline;
      tiltFiltered  = tiltBaseline;
      tiltFilterReady = true;
      rebaseTilt();
      azTracking = false;
      Serial.printf("Baseline        : G0=%.3f g | pitch=%.2f roll=%.2f yaw=%.2f sudut=%.2f\n",
                    gBaseline, pitchBaseline, rollBaseline, yawBaseline, tiltBaseline);
      return;
    }

    Serial.printf("Percobaan %d: gagal baca baseline (%d/%d sampel, tiltOk=%d) — ulangi 3 dtk...\n",
                  attempt, ok, samples, tiltOk);
    if (ok == 0) dumpLeftover();
    delay(3000);
  }
}

SensorData buildSensorData(const RemoteData& r) {
  SensorData d;

  if (r.flags & FLAG_SOIL_FAIL) {
    d.sat = lastSaturation;
  } else {
    d.sat = calculateSaturation(r.soilRaw);
    lastSaturation = d.sat;
  }
  d.theta = THETA_R + d.sat * (THETA_S - THETA_R);

  float gNow = vectorToG(r.ax, r.ay, r.az);
  d.g  = gNow;
  d.g0 = gBaseline;
  d.dg = fabs(gNow - gBaseline);
  if (isnan(d.dg)) d.dg = 0.0f;

  if (!(r.flags & FLAG_BNO_FAIL)) {
    float tRaw = tiltFromVerticalDeg(r.pitch, r.roll);
    if (!tiltFilterReady) {
      pitchFiltered = r.pitch;
      rollFiltered  = r.roll;
      yawFiltered   = r.yaw;
      tiltFiltered  = tRaw;
      tiltFilterReady = true;
    } else {
      pitchFiltered += TILT_EMA_ALPHA * (r.pitch - pitchFiltered);
      rollFiltered  += TILT_EMA_ALPHA * (r.roll  - rollFiltered);
      yawFiltered    = wrapDeg180(yawFiltered + TILT_EMA_ALPHA * wrapDeg180(r.yaw - yawFiltered));
      tiltFiltered  += TILT_EMA_ALPHA * (tRaw - tiltFiltered);
    }
  }

  d.tiltX = pitchFiltered;
  d.tiltY = rollFiltered;
  d.tiltZ = tiltFiltered;

  d.dTiltX = pitchFiltered - pitchBaseline;
  d.dTiltY = rollFiltered  - rollBaseline;
  d.dTiltZ = tiltFiltered  - tiltBaseline;

  if (isnan(pitchFiltered) || isnan(rollFiltered) || isnan(yawFiltered)) {
    d.dTheta = 0.0f;
  } else {
    auto combinedDelta = [&]() {
      float dt = tiltAngleDeg(pitchFiltered, rollFiltered);
      float dy = fabsf(wrapDeg180(yawFiltered - yawBaseline));
      return sqrtf(dt * dt + dy * dy);
    };
    float dth = combinedDelta();
    autozeroTick(dth);
    dth = combinedDelta();
    d.dTheta = (millis() < tiltWarmupUntilMs) ? 0.0f : dth;
  }

  d.theta0 = tiltBaseline;
  d.thetaM = tiltFiltered;

  if (d.dTheta > DELTA_THETA_THRESHOLD) {
    d.status = "BAHAYA";
  } else if (d.dg > DELTA_G_THRESHOLD) {
    d.status = "WASPADA";
  } else if (d.sat > SOIL_THRESHOLD) {
    d.status = "HATI-HATI";
  } else {
    d.status = "AMAN";
  }

  return d;
}

unsigned long ackWindowMs() {
  if (activeSF == 12) return (LORA_BW >= 500E3) ? 900UL : ACK_WINDOW_SF12;
  return ACK_WINDOW_SF7;
}

void handleIncoming(String in) {
  in.trim();
  if (in.length() == 0) return;

  if (in.startsWith("ACK=")) {
    int seq = in.substring(4).toInt();
    if (seq == lastSentSeq && lastSentMicros > 0) {
      lastRttMs = (micros() - lastSentMicros) / 1000.0f;
    }
    int sfIdx = in.indexOf(",SF=");
    if (sfIdx > 0) {
      int newSf = in.substring(sfIdx + 4).toInt();
      if ((newSf == 7 || newSf == 9 || newSf == 12) && newSf != activeSF) {
        delay(20);
        LoRa.idle();
        if (LoRa.beginPacket()) {
          LoRa.print("ACK=CONF");
          loraTransmitTimed(1500);
        }
        activeSF = newSf;
        LoRa.setSpreadingFactor(activeSF);
        Serial.printf("⚙️ CONFIG: SF aktif -> SF%d\n", activeSF);
      }
    }
    return;
  }
}

void radioListen(unsigned long windowMs) {
  LoRa.receive();
  unsigned long start = millis();
  while (millis() - start < windowMs) {
    if (wdtArmed) esp_task_wdt_reset();
    int size = LoRa.parsePacket();
    if (size > 0) {
      String in = "";
      while (LoRa.available()) in += (char)LoRa.read();
      handleIncoming(in);
    }
    delay(5);
  }
}

bool sendPacket(const SensorData& d, int packetSeq) {
  char pkt[240];

  int len = snprintf(pkt, sizeof(pkt),
    "TYPE=DATA,SEQ=%d,THETA=%.3f,SAT=%.3f,"
    "G0=%.3f,G=%.3f,DG=%.3f,"
    "TX=%.2f,TY=%.2f,TZ=%.2f,DTX=%.2f,DTY=%.2f,DTZ=%.2f,DTH=%.2f,"
    "THETA0=%.2f,MS=%lu,",
    packetSeq, d.theta, d.sat,
    d.g0, d.g, d.dg,
    d.tiltX, d.tiltY, d.tiltZ,
    d.dTiltX, d.dTiltY, d.dTiltZ, d.dTheta,
    d.theta0, millis());

  if (len < 0 || len >= (int)sizeof(pkt)) {
    Serial.println("payload terpotong, paket tidak dikirim");
    return false;
  }

  if (lastRttMs >= 0.0f) {
    len += snprintf(pkt + len, sizeof(pkt) - len, "RTT=%.1f,", lastRttMs);
  }
  len += snprintf(pkt + len, sizeof(pkt) - len, "STATUS=%s,SF=%d", d.status, activeSF);

  if (len < 0 || len >= (int)sizeof(pkt)) {
    Serial.println("payload terpotong, paket tidak dikirim");
    return false;
  }

  LoRa.idle();
  if (!LoRa.beginPacket()) {
    Serial.println("LoRa beginPacket gagal");
    return false;
  }
  LoRa.print(pkt);

  lastSentSeq    = packetSeq;
  lastSentMicros = micros();
  bool ok = loraTransmitTimed(TX_DONE_TIMEOUT_MS);

  Serial.printf("TX SEQ=%d SF%d %dB | sat=%.1f%% dg=%.3f dth=%.2f %s -> %s\n",
                packetSeq, activeSF, len, d.sat * 100.0f, d.dg, d.dTheta, d.status,
                ok ? "OK" : "GAGAL/TIMEOUT");
  return ok;
}

void setup() {
  Serial.begin(115200);
  unsigned long t0 = millis();
  while (!Serial && millis() - t0 < 1200UL) delay(10);

  Serial.println();
  Serial.println("==================================================");
  Serial.println("   LADET TX MASTER — SKRIPSI + RS485 MODBUS");
  Serial.println("==================================================");
  Serial.printf("Reset terakhir  : %s\n", resetReasonName());
  Serial.printf("SF awal         : %d\n", activeSF);

  initRs485();
  Serial.printf("RS485           : %lu baud, slave ID %u, DE/RE=GPIO%d\n",
                (unsigned long)RS485_BAUD, (unsigned)SLAVE_ID, RS485_DE_PIN);
  probeSlave();

  if (!initLoRaRadio()) {
    Serial.println("LoRa SX1278 tidak merespons -> restart");
    Serial.flush();
    delay(200);
    ESP.restart();
  }
  Serial.printf("LoRa SX1278     : OK (433 MHz, SF%d, %d dBm)\n", activeSF, LORA_TX_POWER);

  takeBaseline();
  tiltWarmupUntilMs = millis() + TILT_WARMUP_MS;

  setupWatchdog();
  Serial.println("TX THESIS MASTER siap - SEQ=0 (kalibrasi), lalu SEQ=1,2,3,...");
}

void loop() {
  unsigned long start = millis();
  if (wdtArmed) esp_task_wdt_reset();

  ensureRadioHealthy();

  RemoteData r;
  if (!readSlave(r)) {
    slaveFailCount++;
    Serial.printf("⚠️  Slave gagal dibaca (%s) — paket tidak dikirim [#%u]\n",
                  mbErrorName(lastMbError), (unsigned)slaveFailCount);
    if (slaveFailCount == 1) dumpLeftover();
    if (slaveFailCount >= 10 && millis() - lastSlaveRecoverMs >= 5000UL) {
      lastSlaveRecoverMs = millis();
      recoverRs485();
    }
    while (millis() - start < PACKET_INTERVAL) radioListen(50);
    return;
  }
  slaveFailCount = 0;
  lastSlaveVersion = r.version;
  lastSlaveFlags = r.flags;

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
      while (millis() - start < PACKET_INTERVAL) radioListen(50);
      return;
    }
  } else {
    sameSeqReads = 0;
    lastSlaveSeq = r.seq;
  }

  SensorData d = buildSensorData(r);
  if (!sendPacket(d, nextSeq)) initLoRaRadio();

  nextSeq = (nextSeq >= 60000) ? 1 : nextSeq + 1;

  radioListen(ackWindowMs());

  while (millis() - start < PACKET_INTERVAL) {
    radioListen(50);
  }
}
