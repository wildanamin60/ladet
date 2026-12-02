# Link RS485 antar node (slave sensor ↔ TX)

Kabel sensor 6 m tidak bisa dibawa lewat I2C, jadi satu ESP32 dipasang di lereng
sebagai **slave** dan TX hanya membaca lewat **RS485 (Modbus RTU)**.

```
[ADXL345 + BNO055 + SEN0308] → ESP32 SLAVE → RS485 ─── 6 m ─── RS485 → ESP32 TX → LoRa → RX
```

- Baud **9600 8N1**, slave ID **1**, fungsi **0x03** (read holding registers).
- Data dibaca 1 transaksi (11 register), ±23 byte. Pada 9600 baud itu ±24 ms —
  di bawah 1,5 % dari `PACKET_INTERVAL` 2000 ms.
- Firmware master: `firmware/ladet-tx-realtime-master/` (mode realtime) dan
  `firmware/ladet-tx-skripsi-master/` (mode skripsi, LoRa 433 MHz + ACK).
  Firmware RX **tidak berubah**: payload LoRa tetap `SAT=,DG=,DTH=,STATUS=`.

## Peta register

| Alamat | Nama | Tipe | Skala | Isi |
|---|---|---|---|---|
| 0 | `REG_AX` | int16 | ×100 | akselerasi X, m/s² |
| 1 | `REG_AY` | int16 | ×100 | akselerasi Y, m/s² |
| 2 | `REG_AZ` | int16 | ×100 | akselerasi Z, m/s² |
| 3 | `REG_PITCH` | int16 | ×100 | pitch, derajat |
| 4 | `REG_ROLL` | int16 | ×100 | roll, derajat |
| 5 | `REG_SOIL_RAW` | uint16 | — | ADC 0..4095 (kering ≈2826, terendam ≈18) |
| 6 | `REG_SEQ` | uint16 | — | naik tiap 100 ms — bukti slave hidup |
| 7 | `REG_FLAGS` | uint16 | — | bit0 ADXL gagal, bit1 BNO gagal, bit2 tanah di luar batas |
| 8 | `REG_UPTIME` | uint16 | detik | dibungkus di 65535 |
| 9 | `REG_VERSION` | uint16 | — | versi firmware slave (`101` = v1.01) |
| 10 | `REG_YAW` | int16 | ×100 | putaran kiri–kanan (yaw BNO055), −180..+180° |

Nilai bertanda dikirim sebagai int16 di dalam register 16 bit, jadi master harus
membacanya `(int16_t)getResponseBuffer(n) / 100.0f`. Jangkauan ±327.67 cukup
untuk ±16 g dan ±180°.

> [!IMPORTANT]
> Peta register naik dari 10 → 11 saat `REG_YAW` ditambahkan. Slave dan master
> **harus di-flash berpasangan**. Slave lama (10 register) akan menjawab
> exception `0x02` (alamat register tidak valid) kalau master meminta 11.

## Pin

Sisi modul MAX485 (silkscreen) → sisi ESP32:

| Modul | Arti | Harus ke ESP32 |
|---|---|---|
| `RO` / `RXD` | output penerima | **GPIO RX** (16) |
| `DI` / `TXD` | input pemancar | **GPIO TX** (17) |
| `DE` + `RE` | arah kirim | GPIO kontrol DE (TX=26, slave=4) |
| `A` / `B` | saluran diferensial | A→A, B→B |
| `VCC` / `GND` | daya | 5 V (atau 3,3 V untuk modul 3,3 V) + GND |

> [!CAUTION]
> `RO` **tidak boleh** masuk ke GPIO TX, dan `DI` **tidak boleh** masuk ke
> GPIO RX. Kalau tertukar, node jadi bisu dua arah: tidak menerima permintaan
> dan tidak bisa menjawab. Gejalanya persis seperti bus mati — master
> `RX sunyi total`, slave tidak pernah mencatat permintaan.

> [!NOTE]
> Di board slave, kabelnya sudah disolder dengan `RO`→GPIO17 dan `DI`→GPIO16
> (terbalik dari kebiasaan). Karena tidak bisa ditukar, pin-nya dibalik di
> software: `RS485_RX_PIN 17`, `RS485_TX_PIN 16` pada sketch slave. Board TX
> tetap normal (`RO`→16, `DI`→17). Kalau nanti kabel slave diganti, kembalikan
> kedua define itu ke 16/17.

| Board | Fungsi | GPIO |
|---|---|---|
| Slave | I2C SDA / SCL | 21 / 22 |
| Slave | SEN0308 AOUT | 34 (ADC1_CH6, input saja) |
| Slave | MAX485 RO / DI / DE+RE | **17** / **16** / 4 |
| TX | MAX485 RO / DI / DE+RE | 16 / 17 / **26** |
| TX | LoRa SS / RST / DIO0 | 5 / 14 / **4** |

> [!WARNING]
> DE/RE di board TX **tidak boleh GPIO 4** — pin itu dipakai `LORA_DIO0`.
> Kalau DE dipasang di 4, Modbus dan LoRa saling mengganggu dan radio bisa
> macet. Contoh sketch `LADET_MASTER` di folder Arduino memakai 4 karena
> board-nya tanpa LoRa.

Modul MAX485 dengan auto-direction (tanpa pin DE) bisa dipakai: ganti
`RS485_DE_PIN` menjadi `-1` di kedua sketch.

## Kabel 6 m

Hanya 4 kawat: **VCC, GND, A, B**. A ke A, B ke B (kalau tertukar, slave tidak
menjawab — tukar saja). Pasang **resistor 120 Ω** di dua ujung (slave dan TX)
kalau kabel ≥5 m; tanpa terminasi, frame bisa rusak di 9600 baud saat kabel
panjang. Kabel twisted pair (UTP) lebih baik daripada kabel jumper.

## Perilaku saat gagal

| Kondisi | Yang dilakukan master |
|---|---|
| Slave tidak menjawab (`0xE2`) | **Paket LoRa tidak dikirim** — grafik RX berlubang, bukan angka lama. Sejak v1.02 TX **tidak restart**: baseline diulang tiap 3 detik sampai slave menjawab, supaya kabel bisa dibenahi tanpa board boot-loop |
| Gagal 10× berturut-turut | `recoverRs485()`: `Serial2.end()` lalu init ulang, maksimal sekali per 5 detik |
| `REG_SEQ` tidak berubah 2× baca | Slave hang / I2C macet → paket tidak dikirim + recover |
| `FLAG_BNO_FAIL` | Sudut terakhir dipakai, Δθ tidak melonjak |
| `FLAG_SOIL_FAIL` | Saturasi valid terakhir dipakai, bukan 100 % (yang akan memicu HATI-HATI palsu) |

Timeout ModbusMaster 2.0.1 tetap **2000 ms** (tidak ada setter), jadi satu
kegagalan ≈ satu siklus kirim. Tidak ada retry storm.

## Library yang dipakai

| Kebutuhan | Library benar | Catatan |
|---|---|---|
| `ModbusRTU.h` (slave) | **modbus-esp8266** v4.x — Alexander Emelianov | punya `addHreg`, `Hreg`, `onGetHreg`, `task` |
| `ModbusMaster.h` (TX) | **ModbusMaster** v2.0.1 | timeout tetap 2000 ms |

> [!WARNING]
> Jangan pakai library bernama **ModbusRTU** (peto-3210, v2.1.1). Header-nya juga
> `ModbusRTU.h` sehingga terpilih otomatis, tapi API-nya beda dan constructornya
> protected. Gejalanya di compile:
> `'ModbusRTU::ModbusRTU()' is protected within this context` dan
> `'class ModbusRTU' has no member named 'Hreg'`.
> Kalau ada folder `Documents\Arduino\libraries\ModbusRTU`, pindahkan keluar
> (mis. ke `Desktop\_libs_disabled`), lalu pastikan `modbus-esp8266` ada di
> `Documents\Arduino\libraries`.

## Arti kode galat ModbusMaster 2.0.1

Kode `0xE0`–`0xE3` di library ini **bukan** kode galat Modbus standar. Salah
terjemahan bikin diagnosis kacau (mis. `0xE2` sering disebut "ID salah",
padahal artinya tidak ada balasan).

| Kode | Arti sebenarnya | Biasanya karena |
|---|---|---|
| `0xE0` | balasan datang, tapi alamat slave-nya lain | ID slave beda dari `SLAVE_ID` |
| `0xE1` | balasan datang, tapi nomor fungsinya lain | register/fungsi tidak cocok |
| `0xE2` | **tidak ada balasan** sampai 2000 ms | A/B tertukar, DE/RE tidak aktif, GND tidak bersama, slave mati, baud beda |
| `0xE3` | balasan datang, tapi CRC salah | frame rusak: noise, terminasi 120 Ω belum ada, baud beda |
| `0x01`–`0x04` | exception dari slave | fungsi/alamat register/nilai tidak valid |

Cara membedakan "sunyi" vs "ada pengirim tapi framenya rusak": setelah transaksi
gagal, sketch TX mencetak sisa byte di RX.

- `↳ RX sunyi total` → benar-benar tidak ada sinyal masuk (kabel/DE/power)
- `↳ ada N byte di RX: ...` → ada sinyal, masalahnya di baud/ID/CRC

## Cek cepat di lapangan

1. Buka Serial Monitor 115200 pada slave. Harus muncul
   `📥 Master membaca N×` setiap TX bertanya.
2. Buka Serial Monitor TX. Saat boot harus muncul
   `SLAVE : OK (versi 101, seq ..., flags 0x0000)`.
3. Kalau slave log kosong tapi TX `timeout`: cek A/B tertukar, DE/RE, dan
   `Serial2` sudah `begin()` sebelum `mb.begin()`.
4. `flags 0x0003` = kedua I2C tidak terdeteksi → cek SDA/SCL dan 3V3.
