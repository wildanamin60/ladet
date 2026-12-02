/**
 * Riwayat peringatan LADET.
 *
 * Tanpa database, riwayat disimpan di localStorage perangkat yang membuka
 * situs. Supaya riwayat tetap ada walau tidak ada browser yang terbuka saat
 * kejadian, RX mengirim log terakhirnya ke topik retained `ladet/alert/log`
 * dan `AlertRecorder` menyalinnya ke sini begitu ada halaman yang dibuka.
 */

export type AlertLevel = 'aman' | 'hati-hati' | 'waspada' | 'bahaya';

export interface AlertEntry {
  level: AlertLevel;
  message: string;
  /** ISO 8601 */
  created_at: string;
}

const HISTORY_KEY = 'ladet_alert_history_v2';
const LAST_LEVEL_KEY = 'ladet_alert_last_level';
const DELETED_KEY = 'ladet_alert_deleted_v1';

export const HISTORY_MAX = 200;

/** Event lokal supaya semua halaman ikut ter-update tanpa reload. */
export const HISTORY_EVENT = 'ladet-alert-history';

export const ALERT_MESSAGE: Record<AlertLevel, string> = {
  aman: 'Kondisi aman.',
  'hati-hati': 'Kelembapan tanah meningkat.',
  waspada: 'Getaran terdeteksi pada lereng.',
  bahaya: 'LERENG BERGERAK — segera evakuasi!',
};

const LEVELS: AlertLevel[] = ['aman', 'hati-hati', 'waspada', 'bahaya'];

function isEntry(v: unknown): v is AlertEntry {
  const o = v as AlertEntry;
  return !!o && LEVELS.includes(o.level) && typeof o.created_at === 'string';
}

function dedupeKey(e: AlertEntry): string {
  return `${e.level}|${e.created_at}`;
}

/**
 * Kunci peringatan yang sudah DIHAPUS user.
 *
 * Tanpa daftar ini, entri yang dihapus akan muncul lagi: RX mem-publish ulang
 * topik retained `ladet/alert/log` setiap kali MQTT tersambung, dan
 * `AlertRecorder` menyalinnya kembali ke localStorage. Jadi penghapusan harus
 * meninggalkan "tombstone", bukan cuma membuang barisnya.
 */
function entryKey(e: { level: string; created_at: string }): string {
  const t = new Date(e.created_at).getTime();
  return `${e.level}|${Number.isFinite(t) ? Math.floor(t / 60_000) : e.created_at}`;
}

export function loadDeletedKeys(): string[] {
  if (typeof window === 'undefined') return [];
  try {
    const arr = JSON.parse(localStorage.getItem(DELETED_KEY) ?? '[]');
    return Array.isArray(arr) ? arr.filter((x): x is string => typeof x === 'string') : [];
  } catch {
    return [];
  }
}

function saveDeletedKeys(keys: string[]): void {
  if (typeof window === 'undefined') return;
  try {
    localStorage.setItem(DELETED_KEY, JSON.stringify(keys.slice(-400)));
  } catch {
    /* kuota penuh — penghapusan tetap berlaku untuk sesi ini */
  }
}

export function isAlertDeleted(e: { level: string; created_at: string }): boolean {
  return loadDeletedKeys().includes(entryKey(e));
}

/**
 * Hapus sebagian/semua riwayat di perangkat ini + tandai agar tidak kembali
 * dari log retained RX. `entries` kosong = hapus semua yang tersimpan.
 * Mengembalikan jumlah entri yang dibuang.
 */
export function deleteAlertHistory(entries?: AlertEntry[]): number {
  if (typeof window === 'undefined') return 0;
  const current = loadAlertHistory();
  const targets = entries ?? current;
  if (targets.length === 0 && entries === undefined) {
    // Tetap tandai semua yang ada di localStorage (kalau loadAlertHistory
    // menyaring tombstone lama, current bisa kosong).
    const raw = (() => {
      try { return JSON.parse(localStorage.getItem(HISTORY_KEY) ?? '[]') as AlertEntry[]; } catch { return []; }
    })();
    saveDeletedKeys([...loadDeletedKeys(), ...raw.map(entryKey)]);
  } else {
    saveDeletedKeys([...loadDeletedKeys(), ...targets.map(entryKey)]);
  }

  const drop = new Set(targets.map(entryKey));
  const kept = current.filter((e) => !drop.has(entryKey(e)));
  try {
    localStorage.setItem(HISTORY_KEY, JSON.stringify(kept));
  } catch {
    /* abaikan */
  }
  window.dispatchEvent(new CustomEvent(HISTORY_EVENT));
  return current.length - kept.length;
}

export function loadAlertHistory(): AlertEntry[] {
  if (typeof window === 'undefined') return [];
  try {
    const raw = localStorage.getItem(HISTORY_KEY);
    if (!raw) return [];
    const arr = JSON.parse(raw);
    if (!Array.isArray(arr)) return [];
    const deleted = new Set(loadDeletedKeys());
    return arr.filter(isEntry).filter((e) => !deleted.has(entryKey(e)));
  } catch {
    return [];
  }
}

export function saveAlertHistory(list: AlertEntry[]): void {
  if (typeof window === 'undefined') return;
  const sorted = [...list].sort(
    (a, b) => new Date(b.created_at).getTime() - new Date(a.created_at).getTime()
  ).slice(0, HISTORY_MAX);
  try {
    localStorage.setItem(HISTORY_KEY, JSON.stringify(sorted));
  } catch {
    /* kuota penuh / mode privat — daftar tetap tampil di sesi ini */
  }
  window.dispatchEvent(new CustomEvent(HISTORY_EVENT));
}

/**
 * Catat peringatan dari data live. Hanya level yang berubah yang dicatat,
 * supaya status BAHAYA selama 10 menit tidak menjadi ratusan baris.
 * Mengembalikan true kalau ada entri baru.
 */
export function recordLevel(level: AlertLevel, createdAt = new Date().toISOString()): boolean {
  if (typeof window === 'undefined') return false;
  if (localStorage.getItem(LAST_LEVEL_KEY) === level) return false;
  localStorage.setItem(LAST_LEVEL_KEY, level);
  if (level === 'aman') return false;
  saveAlertHistory([{ level, message: ALERT_MESSAGE[level], created_at: createdAt }, ...loadAlertHistory()]);
  return true;
}

/**
 * Gabungkan log dari RX (topik `ladet/alert/log`) ke riwayat perangkat ini.
 * Entri yang sudah ada dilewati, jadi aman dipanggil berulang.
 */
export function ingestAlerts(entries: AlertEntry[]): number {
  if (typeof window === 'undefined' || entries.length === 0) return 0;
  const existing = loadAlertHistory();
  const seen = new Set(existing.map(dedupeKey));
  const deleted = new Set(loadDeletedKeys());
  const added = entries.filter(
    (e) => !seen.has(dedupeKey(e)) && !deleted.has(entryKey(e))
  );
  if (added.length === 0) return 0;
  saveAlertHistory([...added, ...existing]);
  // Samakan penanda level supaya data live berikutnya tidak mencatat ulang
  // peringatan yang sama dengan yang baru diimpor.
  const newest = [...added, ...existing].sort(
    (a, b) => new Date(b.created_at).getTime() - new Date(a.created_at).getTime()
  )[0];
  if (newest) localStorage.setItem(LAST_LEVEL_KEY, newest.level);
  return added.length;
}

export function clearAlertHistory(): void {
  if (typeof window === 'undefined') return;
  deleteAlertHistory();
  localStorage.removeItem(LAST_LEVEL_KEY);
  window.dispatchEvent(new CustomEvent(HISTORY_EVENT));
}

/** 1 = HATI-HATI, 2 = WASPADA, 3 = BAHAYA (format log dari RX). */
export function levelFromNumber(n: number): AlertLevel | null {
  if (n === 1) return 'hati-hati';
  if (n === 2) return 'waspada';
  if (n === 3) return 'bahaya';
  return null;
}

/** "2026-11-26 18:42:11" (WIB dari RX) → ISO 8601. */
export function wibToIso(s: string): string {
  const m = s.match(/^(\d{4})-(\d{2})-(\d{2})[ T](\d{2}):(\d{2}):(\d{2})$/);
  if (!m) return s;
  return `${m[1]}-${m[2]}-${m[3]}T${m[4]}:${m[5]}:${m[6]}+07:00`;
}
