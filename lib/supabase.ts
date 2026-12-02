/**
 * LADET — Supabase client
 * Pastikan env vars diset di .env.local:
 *   NEXT_PUBLIC_SUPABASE_URL=...
 *   NEXT_PUBLIC_SUPABASE_ANON_KEY=...
 */

import { createClient } from '@supabase/supabase-js';

const configuredUrl = process.env.NEXT_PUBLIC_SUPABASE_URL ?? '';
const configuredKey = process.env.NEXT_PUBLIC_SUPABASE_ANON_KEY ?? '';

/**
 * Supabase hanya dipakai bila URL & anon key benar-benar diisi (bukan
 * placeholder). Kalau tidak, client tetap dibuat dengan nilai dummy supaya
 * `createClient` tidak melempar error saat modul di-import — halaman yang
 * tidak memakai Supabase tetap bisa tampil (mis. deploy hanya dengan MQTT).
 */
export const SUPABASE_ENABLED =
  !!configuredUrl && !!configuredKey &&
  !configuredUrl.includes('your-project') &&
  !configuredKey.includes('your-anon-key');

const supabaseUrl     = SUPABASE_ENABLED ? configuredUrl : 'https://placeholder.supabase.co';
const supabaseAnonKey = SUPABASE_ENABLED ? configuredKey : 'placeholder-anon-key';

export const supabase = createClient(supabaseUrl, supabaseAnonKey);

// ── Types ─────────────────────────────────────────────────────────────────────

export interface SensorData {
  id?: number;
  created_at?: string;
  node_id: string;
  soil_saturation: number;          // % — SEN0308
  vibration_freq: number;           // Δg — ADXL345 (delta getaran)
  tilt_angle: number;               // ° — BNO055
  vbat?: number | null;             // V — hanya diisi jalur realtime
  rssi: number;
  snr: number;
  delay_ms: number;
  packet_id: number;
  is_received: boolean;
  status_level: 'aman' | 'hati-hati' | 'waspada' | 'bahaya';
  spreading_factor: 'SF7' | 'SF9' | 'SF12';
  bandwidth_khz?: number | null;
  distance_m: number;
}

// ── Helper sensor_data (halaman /data) ───────────────────────────────────────

/**
 * Batas satu hari menurut WIB (UTC+7, tanpa DST) dalam bentuk ISO/UTC, supaya
 * penyaringan di database tidak bergantung pada zona waktu perangkat.
 */
function wibDayBounds(dayIso: string): { fromIso: string; toIso: string } {
  const start = new Date(`${dayIso}T00:00:00+07:00`);
  const end = new Date(start.getTime() + 86_400_000);
  return { fromIso: start.toISOString(), toIso: end.toISOString() };
}

/**
 * Ambil SELURUH baris `sensor_data` pada satu hari (WIB).
 *
 * Supabase membatasi 1.000 baris per permintaan, sedangkan perekaman 10 detik
 * menghasilkan ± 8.640 baris/hari — jadi diambil bertahap sampai habis.
 * Batas 40 halaman (40.000 baris) hanya pengaman supaya tidak pernah berjalan
 * tanpa ujung kalau ada data nyasar.
 */
export async function fetchSensorDataForDay(dayIso: string): Promise<SensorData[]> {
  if (!SUPABASE_ENABLED) return [];
  const { fromIso, toIso } = wibDayBounds(dayIso);
  const out: SensorData[] = [];
  for (let page = 0; page < 40; page++) {
    const { data, error } = await supabase
      .from('sensor_data')
      .select('*')
      .gte('created_at', fromIso)
      .lt('created_at', toIso)
      .order('created_at', { ascending: true })
      .range(page * 1000, page * 1000 + 999);
    if (error) {
      console.warn('[Supabase] fetchSensorDataForDay:', error.message);
      break;
    }
    const rows = (data ?? []) as SensorData[];
    out.push(...rows);
    if (rows.length < 1000) break;
  }
  return out;
}

/**
 * Hapus seluruh baris `sensor_data` pada satu hari (WIB).
 *
 * Panggil hanya kalau harinya memang berisi baris: `delete` yang tidak
 * mengenai apa pun membalas "0 baris" persis seperti penolakan policy, jadi
 * pesan galatnya menyesatkan bila dipakai pada hari kosong.
 */
export async function deleteSensorDataForDay(dayIso: string): Promise<string | null> {
  if (!SUPABASE_ENABLED) return null;
  const { fromIso, toIso } = wibDayBounds(dayIso);
  const { data, error } = await supabase
    .from('sensor_data')
    .delete()
    .gte('created_at', fromIso)
    .lt('created_at', toIso)
    .select('id');
  if (error) {
    console.warn('[Supabase] deleteSensorDataForDay:', error.message);
    return error.message;
  }
  if (!data || data.length === 0) {
    return 'ditolak database (0 baris terhapus) — policy DELETE sensor_data belum ada, jalankan supabase/schema.sql';
  }
  return null;
}

// ── Riwayat peringatan (ditulis oleh firmware RX) ────────────────────────────

/** Satu baris tabel `ladet_alerts`. */
export interface AlertRow {
  id: number;
  created_at: string;
  /** 1 = HATI-HATI, 2 = WASPADA, 3 = BAHAYA */
  level: number;
  level_name: string;
  soil_saturation: number | null;
  delta_g: number | null;
  tilt_angle: number | null;
}

export async function fetchAlertHistory(limit = 200): Promise<AlertRow[]> {
  if (!SUPABASE_ENABLED) return [];
  const { data, error } = await supabase
    .from('ladet_alerts')
    .select('*')
    .order('created_at', { ascending: false })
    .limit(limit);
  if (error) {
    console.warn('[Supabase] fetchAlertHistory:', error.message);
    return [];
  }
  return (data ?? []) as AlertRow[];
}

/**
 * Hapus baris riwayat di database.
 *
 * Mengembalikan pesan galat, atau null kalau berhasil. `select('id')` dipakai
 * supaya jumlah baris yang benar-benar terhapus bisa diperiksa: kalau RLS
 * menolak DELETE, Supabase membalas 200 dengan 0 baris — tanpa pemeriksaan ini
 * UI akan mengira berhasil lalu polling mengembalikan barisnya 30 detik
 * kemudian.
 */
export async function deleteAlertRows(ids: number[]): Promise<string | null> {
  if (!SUPABASE_ENABLED || ids.length === 0) return null;
  const { data, error } = await supabase.from('ladet_alerts').delete().in('id', ids).select('id');
  if (error) {
    console.warn('[Supabase] deleteAlertRows:', error.message);
    return error.message;
  }
  if (!data || data.length === 0) {
    return 'ditolak database (0 baris terhapus) — policy DELETE belum ada, jalankan supabase/schema.sql';
  }
  return null;
}

/** Hapus seluruh riwayat di database. */
export async function deleteAllAlertRows(): Promise<string | null> {
  if (!SUPABASE_ENABLED) return null;
  const { data, error } = await supabase.from('ladet_alerts').delete().gte('id', 0).select('id');
  if (error) {
    console.warn('[Supabase] deleteAllAlertRows:', error.message);
    return error.message;
  }
  if (!data || data.length === 0) {
    return 'ditolak database (0 baris terhapus) — policy DELETE belum ada, jalankan supabase/schema.sql';
  }
  return null;
}

