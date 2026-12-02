#!/usr/bin/env node
/**
 * Generate ladet-config.h untuk sketch Arduino dari
 * config/ladet-calibration.json — satu sumber angka untuk firmware + web.
 *
 *   npm run config:sync     tulis ulang header
 *   npm run config:check    gagal (exit 1) kalau header ketinggalan
 *
 * `config:check` dipanggil otomatis sebelum `next build`, jadi kalau JSON
 * diubah tapi header belum di-generate, deploy ditolak. Tujuannya: angka
 * dashboard dan angka firmware tidak bisa lagi berbeda tanpa ketahuan.
 */

import { readFileSync, writeFileSync, existsSync } from 'node:fs';
import { dirname, join } from 'node:path';
import { fileURLToPath } from 'node:url';

const root = join(dirname(fileURLToPath(import.meta.url)), '..');
const cfgPath = join(root, 'config', 'ladet-calibration.json');

const TARGETS = [
  join(root, 'firmware', 'ladet-tx-realtime-master', 'ladet-config.h'),
  join(root, 'firmware', 'ladet-tx-skripsi-master', 'ladet-config.h'),
  join(root, 'firmware', 'ladet-rx-realtime', 'ladet-config.h'),
  join(root, 'firmware', 'tools', 'ladet-sensor-calibration', 'ladet-config.h'),
];

const f = (n, d = 2) => `${Number(n).toFixed(d)}f`;
const u = (n) => `${Math.round(Number(n))}UL`;

function render(c) {
  const soilPct = c.firmware.soilSaturationPct / 100;
  return `/*
 * LADET CONFIG — FILE OTOMATIS, JANGAN DIEDIT TANGAN.
 *
 * Sumber : config/ladet-calibration.json (versi ${c.version})
 * Generate: npm run config:sync
 * Cek    : npm run config:check
 *
 * File yang sama dipakai web lewat lib/thresholds.ts, jadi angka di
 * dashboard selalu ikut berubah saat JSON diubah.
 */
#pragma once

#define LADET_CFG_VERSION        ${c.version}

// ── Ambang biner firmware (tupoksi sensor) ─────────────────────────────
// tanah > SOIL_THRESHOLD        → HATI-HATI
// getaran > DELTA_G_THRESHOLD   → WASPADA
// kemiringan > DELTA_THETA      → BAHAYA
#define SOIL_THRESHOLD           ${f(soilPct)}
#define DELTA_G_THRESHOLD        ${f(c.firmware.deltaG)}
#define DELTA_THETA_THRESHOLD    ${f(c.firmware.deltaThetaDeg)}

// ── Kalibrasi tanah (SEN0308) ──────────────────────────────────────────
// Diukur dengan firmware/tools/ladet-sensor-calibration (tombol d / w).
#define SOIL_ADC_DRY             ${f(c.soil.adcDry, 1)}
#define SOIL_ADC_WET             ${f(c.soil.adcWet, 1)}
#define THETA_R                  ${f(c.soil.thetaR)}
#define THETA_S                  ${f(c.soil.thetaS)}

// ── Kemiringan (BNO055) ────────────────────────────────────────────────
#define TILT_EMA_ALPHA           ${f(c.tilt.emaAlpha)}
#define TILT_WARMUP_MS           ${u(c.tilt.warmupMs)}
#define TILT_AUTOZERO_ENABLED    ${c.tilt.autoZeroEnabled ? 1 : 0}
#define TILT_AUTOZERO_STABLE_MS  ${u(c.tilt.autoZeroStableMs)}
#define TILT_AUTOZERO_BAND       ${f(c.tilt.autoZeroBandDeg)}
#define TILT_AUTOZERO_MIN        ${f(c.tilt.autoZeroMinDeg)}
`;
}

function main() {
  const check = process.argv.includes('--check');
  const cfg = JSON.parse(readFileSync(cfgPath, 'utf8'));
  const content = render(cfg);

  const stale = [];
  for (const target of TARGETS) {
    const current = existsSync(target) ? readFileSync(target, 'utf8') : null;
    if (current === content) continue;
    stale.push(target);
    if (!check) writeFileSync(target, content);
  }

  const rel = (p) => p.slice(root.length + 1).replace(/\\/g, '/');

  if (check) {
    if (stale.length === 0) {
      console.log(`config:check OK — ${TARGETS.length} header sinkron dengan JSON (versi ${cfg.version}).`);
      return;
    }
    console.error('config:check GAGAL — header firmware tidak sinkron dengan config/ladet-calibration.json:');
    for (const t of stale) console.error(`  - ${rel(t)}`);
    console.error('Jalankan `npm run config:sync`, lalu commit header hasilnya.');
    process.exit(1);
  }

  if (stale.length === 0) {
    console.log(`config:sync — sudah sinkron (versi ${cfg.version}), tidak ada yang ditulis.`);
  } else {
    for (const t of stale) console.log(`config:sync — ditulis: ${rel(t)}`);
  }
}

main();
