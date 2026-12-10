/*
 * LADET CONFIG — FILE OTOMATIS, JANGAN DIEDIT TANGAN.
 *
 * Sumber : config/ladet-calibration.json (versi 2)
 * Generate: npm run config:sync
 * Cek    : npm run config:check
 *
 * File yang sama dipakai web lewat lib/thresholds.ts, jadi angka di
 * dashboard selalu ikut berubah saat JSON diubah.
 */
#pragma once

#define LADET_CFG_VERSION        2

// ── Ambang biner firmware (tupoksi sensor) ─────────────────────────────
// tanah > SOIL_THRESHOLD        → HATI-HATI
// getaran > DELTA_G_THRESHOLD   → WASPADA
// kemiringan > DELTA_THETA      → BAHAYA
#define SOIL_THRESHOLD           0.90f
#define DELTA_G_THRESHOLD        0.05f
#define DELTA_THETA_THRESHOLD    5.00f

// ── Kalibrasi tanah (SEN0308) ──────────────────────────────────────────
// Diukur dengan firmware/tools/ladet-sensor-calibration (tombol d / w).
#define SOIL_ADC_DRY             2826.0f
#define SOIL_ADC_WET             18.0f
#define THETA_R                  0.05f
#define THETA_S                  0.45f

// ── Kemiringan (BNO055) ────────────────────────────────────────────────
#define TILT_EMA_ALPHA           0.15f
#define TILT_WARMUP_MS           10000UL
#define TILT_AUTOZERO_ENABLED    1
#define TILT_AUTOZERO_STABLE_MS  300000UL
#define TILT_AUTOZERO_BAND       1.00f
#define TILT_AUTOZERO_MIN        1.50f
