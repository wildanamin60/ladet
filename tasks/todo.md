# Todo: Remote SF Switching (Skripsi)

## Task 1: Buat firmware `ladet-rx-skripsi-sf`
**Description:** Salin `firmware/ladet-rx-skripsi/ladet-rx-skripsi.ino` ke `firmware/ladet-rx-skripsi-sf/ladet-rx-skripsi-sf.ino` dan lengkapi alur subscribe `ladet/config/sf`, kirim `CONF:SF=<7|9|12>` ke TX, tunggu `ACK=CONF`, lalu pindah SF dan lapor ke `ladet/config/status`.
**Acceptance criteria:**
- [ ] Folder `firmware/ladet-rx-skripsi-sf/` berisi `.ino` dan `ladet-config.h` yang sinkron.
- [ ] RX tidak pindah SF sebelum `ACK=CONF` diterima dari TX.
- [ ] `firmware/ladet-rx-skripsi/` tidak dimodifikasi.
**Verification:**
- [ ] `arduino-cli compile --fqbn esp32:esp32:esp32 ... firmware\ladet-rx-skripsi-sf` → `EXIT=0`
**Dependencies:** None
**Files likely touched:** `firmware/ladet-rx-skripsi-sf/ladet-rx-skripsi-sf.ino`
**Estimated scope:** Small (1-2 files)

## Task 2: Buat firmware `ladet-tx-skripsi-master-sf`
**Description:** Salin `firmware/ladet-tx-skripsi-master/ladet-tx-skripsi-master.ino` ke `firmware/ladet-tx-skripsi-master-sf/ladet-tx-skripsi-master-sf.ino` dan tambahkan parsing `CONF:SF=<7|9|12>` pada window RX setelah kirim paket, kirim `ACK=CONF` di SF lama, lalu terapkan SF baru.
**Acceptance criteria:**
- [ ] TX membalas `ACK=CONF` di SF lama sebelum memanggil `LoRa.setSpreadingFactor(newSf)`.
- [ ] Nilai SF yang diterima divalidasi hanya `7`, `9`, atau `12`.
- [ ] `firmware/ladet-tx-skripsi-master/` tidak dimodifikasi.
**Verification:**
- [ ] `arduino-cli compile --fqbn esp32:esp32:esp32 ... firmware\ladet-tx-skripsi-master-sf` → `EXIT=0`
**Dependencies:** Task 1 (kontrak format `CONF:SF=...` / `ACK=CONF`)
**Files likely touched:** `firmware/ladet-tx-skripsi-master-sf/ladet-tx-skripsi-master-sf.ino`
**Estimated scope:** Small (1-2 files)

## Checkpoint: After Tasks 1-2
- [ ] Kedua sketch baru lolos `arduino-cli compile` (`EXIT=0`)
- [ ] Sketch default dan realtime tidak berubah

## Task 3: Lengkapi helper MQTT SF di `lib/mqtt.ts`
**Description:** Pastikan ada fungsi publish perintah SF ke `ladet/config/sf` dan parsing pesan status dari `ladet/config/status` tanpa mengubah handler `ladet/data` atau realtime.
**Acceptance criteria:**
- [ ] Fungsi publish hanya mengirim `'SF7' | 'SF9' | 'SF12'`.
- [ ] Logic `parsePayload` dan `ladet/data` tidak berubah.
**Verification:**
- [ ] `npx tsc --noEmit` → `EXIT=0`
**Dependencies:** None
**Files likely touched:** `lib/mqtt.ts`
**Estimated scope:** XS (1 file)

## Task 4: Tambahkan UI kontrol ganti SF di web
**Description:** Tambahkan kontrol pilih SF (`SF7`, `SF9`, `SF12`) dan tampilan status konfirmasi dari `ladet/config/status` pada UI pengujian, tanpa menyentuh komponen realtime warga atau ML.
**Acceptance criteria:**
- [ ] User dapat memilih `SF7`, `SF9`, atau `SF12` dan melihat status (`queued` / `applied` / `tx_unconfirmed` / `rejected`).
- [ ] Tidak ada perubahan pada logic dashboard realtime, threshold, atau ML.
**Verification:**
- [ ] `npx tsc --noEmit` → `EXIT=0`
- [ ] `npm run build` → `EXIT=0`
**Dependencies:** Task 3
**Files likely touched:** 1 komponen/halaman pengujian di `components/` atau `app/`
**Estimated scope:** Small (1-2 files)

## Checkpoint: Complete
- [ ] `npx tsc --noEmit` dan `npm run build` lolos
- [ ] Siap di-flash ke TX & RX skripsi-sf dan diuji per jarak
