/**
 * TES UJI KABEL RS485 — mentah, tanpa Modbus
 * ==========================================
 * Dipakai kalau master Modbus "RX sunyi total" dan slave tidak mencatat
 * permintaan. Sketch ini hanya mengirim/menerima byte polos, jadi kalau pun
 * masih sunyi, masalahnya pasti kabel/modul — bukan kode Modbus.
 *
 * Cara pakai:
 *   1) Board TX   : set ROLE = ROLE_MASTER, DE_PIN = 26  → upload
 *   2) Board slave: set ROLE = ROLE_SLAVE,  DE_PIN = 4   → upload
 *      (modul auto-direction tanpa pin DE: DE_PIN = -1 di kedua board)
 *   3) Buka Serial Monitor 115200 di dua-duanya.
 *
 *   Master mencetak:  TX #1 kirim 14 byte: LADET-PING-1
 *   Slave  mencetak:  RX: 4C 41 44 45 54 2D 50 49 4E 47 2D 31 0A
 *
 * Hasil:
 *   slave menampilkan RX       → jalur TX→slave bagus, masalah di Modbus/ID
 *   slave kosong, master kosong→ tidak ada yang lewat: RXD/TXD tertukar,
 *                                DE/RE tidak aktif, GND tidak bersama, atau
 *                                modul tidak dapat daya
 *   slave kosong, master "echo"→ A dan B tersambung tapi polaritas/DE salah
 *
 * Pin (sama dengan sketch produksi):
 *   ESP32 TX  : RS485 RX=16, TX=17, DE=26
 *   ESP32 slave: RS485 RX=16, TX=17, DE=4
 */

#include <Arduino.h>

#define ROLE_MASTER 0
#define ROLE_SLAVE  1
#define ROLE        ROLE_MASTER      // ← ganti ROLE_SLAVE untuk board slave

#define RS485_RX_PIN 16
#define RS485_TX_PIN 17
#ifndef DE_PIN
#define DE_PIN       26              // TX = 26, slave = 4, auto-direction = -1
#endif
#define RS485_BAUD   9600UL

void setup() {
  Serial.begin(115200);
  unsigned long t0 = millis();
  while (!Serial && millis() - t0 < 1200UL) delay(10);

  Serial2.begin(RS485_BAUD, SERIAL_8N1, RS485_RX_PIN, RS485_TX_PIN);
  if (DE_PIN >= 0) {
    pinMode(DE_PIN, OUTPUT);
    digitalWrite(DE_PIN, LOW);
  }

  Serial.println();
  Serial.println("==================================================");
#if ROLE == ROLE_MASTER
  Serial.println("   RS485 RAW TEST — MASTER (mengirim tiap 1 dtk)");
#else
  Serial.println("   RS485 RAW TEST — SLAVE (mendengar)");
#endif
  Serial.printf("   %lu baud 8N1 | ESP32 RX=GPIO%d TX=GPIO%d | DE=GPIO%d\n",
                (unsigned long)RS485_BAUD, RS485_RX_PIN, RS485_TX_PIN, DE_PIN);
  Serial.println("==================================================");
}

void loop() {
#if ROLE == ROLE_MASTER
  static unsigned long n = 0;
  static unsigned long lastMs = 0;
  if (millis() - lastMs < 1000UL) return;
  lastMs = millis();

  char msg[32];
  int len = snprintf(msg, sizeof(msg), "LADET-PING-%lu\n", ++n);

  if (DE_PIN >= 0) digitalWrite(DE_PIN, HIGH);
  Serial2.write((const uint8_t*)msg, len);
  Serial2.flush();
  if (DE_PIN >= 0) digitalWrite(DE_PIN, LOW);

  int got = 0;
  while (Serial2.available()) {           // echo = A/B tersambung balik ke diri sendiri
    if (got == 0) Serial.print("   echo di RX: ");
    Serial.printf("%02X ", Serial2.read());
    got++;
  }
  Serial.printf("TX #%lu kirim %d byte: %s", n, len, msg);
  if (got == 0) Serial.println("   (tidak ada byte masuk)");
#else
  int got = 0;
  while (Serial2.available()) {
    uint8_t b = Serial2.read();
    if (got == 0) Serial.print("RX: ");
    Serial.printf("%02X ", b);
    got++;
  }
  if (got) Serial.println();
#endif
}
