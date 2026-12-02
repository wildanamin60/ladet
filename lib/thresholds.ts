/**
 * LADET — ambang batas sensor
 *
 * SEMUA angka berasal dari satu file: `config/ladet-calibration.json`.
 * File itu juga di-generate menjadi `ladet-config.h` untuk firmware, jadi
 * mengubah JSON (lalu `npm run config:sync`) memperbarui dashboard DAN alat
 * sekaligus — tidak ada dua sumber yang bisa berbeda.
 *
 * Web tidak punya editor ambang sendiri: status yang tampil adalah status
 * firmware (`STATUS=` di paket LoRa). Fungsi di sini hanya menerjemahkan
 * angka firmware untuk label per-sensor di dashboard.
 */

import calibration from '@/config/ladet-calibration.json';

export type Level = 'aman' | 'hati-hati' | 'waspada' | 'bahaya';

/** Urutan level dari paling ringan ke paling berat. */
export const LEVEL_ORDER = ['aman', 'hati-hati', 'waspada', 'bahaya'] as const;

/**
 * Ambang biner milik firmware TX, dibaca dari `config/ladet-calibration.json`
 * bagian `firmware` — angka yang sama yang di-generate ke `ladet-config.h`.
 *
 *   tanah > soilSaturationPct  → HATI-HATI
 *   Δg    > deltaG             → WASPADA
 *   Δθ    > deltaThetaDeg      → BAHAYA
 *
 * Status global = yang PALING BERAT di antara ketiganya — itulah string
 * `STATUS=` di paket LoRa, dan itulah yang harus tampil di dashboard apa adanya.
 */
export const FIRMWARE_THRESHOLDS = {
  soilSaturationPct: calibration.firmware.soilSaturationPct,
  deltaG:            calibration.firmware.deltaG,
  deltaThetaDeg:     calibration.firmware.deltaThetaDeg,
} as const;

/** Status milik sensor kelembapan tanah saja — tupoksi: HATI-HATI. */
export function soilLevel(saturationPct: number): Level {
  return saturationPct > FIRMWARE_THRESHOLDS.soilSaturationPct ? 'hati-hati' : 'aman';
}

/** Status milik sensor getaran saja — tupoksi: WASPADA. */
export function vibrationLevel(deltaG: number): Level {
  return deltaG > FIRMWARE_THRESHOLDS.deltaG ? 'waspada' : 'aman';
}

/** Status milik sensor kemiringan saja — tupoksi: BAHAYA. */
export function tiltLevel(deltaThetaDeg: number): Level {
  return deltaThetaDeg > FIRMWARE_THRESHOLDS.deltaThetaDeg ? 'bahaya' : 'aman';
}

/**
 * Normalisasi string status dari firmware (bisa "HATI-HATI", "hati hati",
 * "BAHAYA") menjadi Level yang dikenal UI. String yang tidak dikenal
 * (mis. payload kosong) diperlakukan sebagai 'aman' supaya UI tidak rusak.
 */
export function normalizeLevel(status: string | undefined | null): Level {
  const s = (status ?? '')
    .trim()
    .toLowerCase()
    .replace(/[\s_]+/g, '-')
    .replace(/-+/g, '-');
  return (LEVEL_ORDER as readonly string[]).includes(s) ? (s as Level) : 'aman';
}

/** Konversi string level ke angka untuk UI. */
export function levelToNumber(level: Level): 0 | 1 | 2 | 3 {
  const map = { aman: 0, 'hati-hati': 1, waspada: 2, bahaya: 3 } as const;
  return map[level];
}
