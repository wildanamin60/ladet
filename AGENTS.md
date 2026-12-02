<!-- BEGIN:nextjs-agent-rules -->

# This is NOT the Next.js you know

This version has breaking changes — APIs, conventions, and file structure may all differ from your training data. Read the relevant guide in `node_modules/next/dist/docs/` (resolved from this file's directory; in monorepos the `next` package may not be visible from the repo root) before writing any code. Heed deprecation notices.

This block is written and re-added by `next dev` — verify at `node_modules/next/dist/server/lib/generate-agent-files.js`. Removing it from a diff only re-creates the uncommitted change; committing it with your work keeps the tree clean.

<!-- END:nextjs-agent-rules -->


## Ambang sensor — satu sumber, semua sistem ikut

Kalau diminta mengubah ambang (getaran Δg, kemiringan Δθ, kelembapan):

1. Ubah **hanya** `config/ladet-calibration.json`. Jangan menulis angka ambang di
   sketch atau komponen web.
2. Jalankan `npm run config:sync` → menulis `ladet-config.h` ke setiap sketch yang
   butuh (TX realtime, TX skripsi master, RX realtime, tools kalibrasi).
3. Rantai efeknya:
   - **Web** (`ladet.vercel.app`): `lib/thresholds.ts` mengimpor JSON; ikut deploy
     saat push ke `main`.
   - **TX** skripsi & realtime: `ladet-config.h` (STATUS paket + auto-zero).
   - **RX realtime**: LCD `kondisiLerengLabel()` pakai `ladet-config.h`; relay,
     LED, buzzer memakai field `STATUS=` dari TX.
   - **RX skripsi**: relay/buzzer/MQTT juga memakai `STATUS=` dari TX, tanpa angka
     lokal.
4. Board yang perlu di-flash ulang setelah ambang berubah: **TX** dan
   **RX realtime**. Slave tidak perlu (kecuali peta register berubah).
