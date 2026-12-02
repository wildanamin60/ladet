# LADET RX — Realtime Gateway

Dokumentasi lengkap ada di **[`../README.md`](../README.md)** (satu sumber untuk
TX & RX, supaya tidak ada dua versi yang saling bertentangan).

Isi singkat folder ini:

| File | Keterangan |
|---|---|
| `ladet-rx-realtime.ino` | Gateway: LoRa → relay + LCD 20×4 + MQTT + Telegram + arsip sampel |
| `secrets.h` | Token bot & chat id Telegram. **Tidak ikut Git.** |
| `secrets.example.h` | Contoh format `secrets.h` |

Yang perlu diingat khusus RX:

- LoRa **MOSI = GPIO23** (bukan 25 seperti TX, karena GPIO25 dipakai relay merah).
- RX memancar **satu paket pendek saja**: `ACK=<seq>` (±40 ms di SF7/125 kHz, tiap
  2 detik) supaya TX bisa mengukur RTT → kolom `Delay (ms)` di CSV berisi angka
  nyata. Sesudah mengirim, RX **wajib** kembali `LoRa.receive()`; kalau tidak,
  radio tetap di mode standby dan jadi tuli.
- ACK dikirim **sebelum** aktuator/MQTT/Supabase — ketiganya bisa menahan loop
  sampai detik-an, dan RTT yang diukur TX akan ikut membengkak.
- Kalau board RX sempat brownout saat mengirim ACK, turunkan `ACK_TX_POWER`
  (14 → 4, sama seperti TX) di baris atas sketch.
- `RELAY_ACTIVE_LOW` di baris atas file: `0` untuk modul relay aktif HIGH,
  `1` untuk modul relay aktif LOW.
- LCD opsional. Kalau alamat I2C tidak ditemukan, RX tetap jalan tanpa LCD.
