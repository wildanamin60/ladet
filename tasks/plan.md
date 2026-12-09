# Implementation Plan: Remote SF Switching (Skripsi)

## Overview
Menambahkan kemampuan mengganti Spreading Factor (`SF7`, `SF9`, `SF12`) secara remote dari website ke board RX dan TX tanpa re-upload di lapangan. Firmware default (`ladet-rx-skripsi`, `ladet-tx-skripsi-master`) dan jalur realtime warga (`ladet-rx-realtime`, `ladet-tx-realtime`) tidak diubah. Perubahan website dibatasi hanya pada kontrol dan status pergantian SF.

## Architecture Decisions
- **Sketch terpisah:** Buat `firmware/ladet-rx-skripsi-sf/ladet-rx-skripsi-sf.ino` dan `firmware/ladet-tx-skripsi-master-sf/ladet-tx-skripsi-master-sf.ino` dari versi default agar firmware default tetap utuh sebagai cadangan.
- **Protokol handshake SF:**
  1. Web publish `"SF7"` / `"SF9"` / `"SF12"` ke `ladet/config/sf` (retained).
  2. RX menerima perintah, mengirim `CONF:SF=<7|9|12>` ke TX di **SF lama** pada window terima TX.
  3. TX membalas `ACK=CONF` di **SF lama**, lalu menerapkan `LoRa.setSpreadingFactor(newSf)`.
  4. RX menerima `ACK=CONF`, menerapkan `LoRa.setSpreadingFactor(newSf)`, dan mem-publish status ke `ladet/config/status` (`applied` / `queued` / `tx_unconfirmed` / `rejected`).
- **Isolasi website:** Hanya menambahkan pemilih SF (`SF7` / `SF9` / `SF12`) dan pembaca status `ladet/config/status` di UI pengujian, memanfaatkan konstanta/tipe yang sudah ada di `lib/mqtt.ts` tanpa menyentuh logic realtime warga, threshold, atau ML.

## Task List

### Phase 1: Firmware RX & TX Skripsi SF
- [ ] Task 1: Buat `firmware/ladet-rx-skripsi-sf/ladet-rx-skripsi-sf.ino` dengan handler `ladet/config/sf`, pengiriman `CONF:SF=...`, dan status `ladet/config/status`.
- [ ] Task 2: Buat `firmware/ladet-tx-skripsi-master-sf/ladet-tx-skripsi-master-sf.ino` dengan listener `CONF:SF=...`, balasan `ACK=CONF`, dan perpindahan `LoRa.setSpreadingFactor()`.

### Checkpoint: Firmware Build
- [ ] Kedua sketch baru (`ladet-rx-skripsi-sf` & `ladet-tx-skripsi-master-sf`) lolos `arduino-cli compile` (`EXIT=0`).
- [ ] Sketch default & realtime tidak berubah.

### Phase 2: Website SF Control (Scoped)
- [ ] Task 3: Tambahkan helper publish `ladet/config/sf` dan subscribe `ladet/config/status` di `lib/mqtt.ts` (jika belum lengkap).
- [ ] Task 4: Tambahkan UI tombol/pemilih SF (`SF7`, `SF9`, `SF12`) + badge status konfirmasi di halaman pengujian.

### Checkpoint: Complete
- [ ] `npx tsc --noEmit` dan `npm run build` lolos tanpa error.
- [ ] Uji end-to-end di lapangan/meja: ganti SF dari web → TX & RX berpindah SF bersama tanpa putus permanen.

## Risks and Mitigations
| Risk | Impact | Mitigation |
|---|---|---|
| RX pindah SF tapi TX gagal terima `CONF:SF` (atau sebaliknya) | High | RX hanya pindah SF setelah menerima `ACK=CONF` dari TX; jika timeout, lapor `tx_unconfirmed` dan tetap di SF lama |
| Perintah `CONF:SF` bentrok dengan window tidur/kirim TX | Med | Kirim `CONF:SF` tepat setelah RX menerima paket data dari TX (saat TX sedang membuka window RX untuk `ACK`) |
| Perubahan web berdampak ke dashboard realtime/ML | High | Batasi edit web hanya pada fungsi/komponen kontrol SF; verifikasi `git diff` sebelum commit |
