'use client';

import { useEffect, useState } from 'react';
import {
  SUPABASE_ENABLED,
  fetchSensorDataForDay,
  deleteSensorDataForDay,
  type SensorData,
} from '@/lib/supabase';

/** Tanggal hari ini menurut WIB dalam bentuk 'YYYY-MM-DD'. */
function todayWib(): string {
  const p = wibParts(Date.now());
  return p.date;
}

const WIB = { timeZone: 'Asia/Jakarta' } as const;
const WIB_FMT = new Intl.DateTimeFormat('en-CA', {
  ...WIB,
  year: 'numeric', month: '2-digit', day: '2-digit',
  hour: '2-digit', minute: '2-digit', second: '2-digit',
  fractionalSecondDigits: 3,
  hourCycle: 'h23',
});

/**
 * Pecah waktu menjadi tanggal `YYYY-MM-DD` dan jam `HH:MM:SS.mmm` menurut WIB.
 *
 * Milidetik wajib ada: delay di jalur realtime hanya puluhan–ratusan ms, jadi
 * dengan resolusi detik `t_kirim` dan `t_terima` tampil sama persis dan kolom
 * Delay seolah-olah tidak nyambung. Format ini sama dengan CSV skripsi
 * (`12:31:42.220 WIB`) — csvRow() tetap menambah sufiks " WIB" ke tiap jam.
 *
 * Sengaja memakai formatToParts, bukan toLocaleString: keluaran locale id-ID
 * berbentuk `07/12/2025, 15.41.29` — mengandung koma, yang kalau ditulis ke
 * CSV memecah barisnya jadi kolom tambahan dan seluruh tabel jadi tidak lurus.
 */
function wibParts(t: number | string | Date): { date: string; clock: string } {
  const p: Record<string, string> = {};
  for (const part of WIB_FMT.formatToParts(new Date(t))) p[part.type] = part.value;
  return {
    date: `${p.year}-${p.month}-${p.day}`,
    clock: `${p.hour}:${p.minute}:${p.second}.${p.fractionalSecond ?? '000'}`,
  };
}

/** Angka dengan jumlah desimal tetap; kosong kalau bukan bilangan. */
function dec(v: number | null | undefined, digits: number): string {
  return typeof v === 'number' && Number.isFinite(v) ? v.toFixed(digits) : '';
}

/** Delay dibulatkan ke ms terdekat; kosong kalau RTT belum terukur.
 *  0 ms bukan hasil ukur di jalur ini (airtime LoRa 30–70 ms), jadi diperlakukan
 *  sama seperti belum ada: sel dikosongkan, rata-rata pun tidak ikut menghitung. */
function delayMs(r: SensorData): string {
  return typeof r.delay_ms === 'number' && Number.isFinite(r.delay_ms) && r.delay_ms > 0
    ? String(Math.round(r.delay_ms))
    : '';
}

/** Jam kirim = jam terima − delay. Kosong kalau delay tidak diketahui. */
function txClock(r: SensorData): string {
  const d = r.delay_ms;
  if (typeof d !== 'number' || !Number.isFinite(d) || d <= 0 || !r.created_at) return '';
  return wibParts(new Date(r.created_at).getTime() - d).clock;
}

const CSV_HEADER = [
  'Tanggal (WIB)', 't_kirim (WIB)', 't_terima (WIB)', 'Delay (ms)',
  'Kelembapan (%)', 'Delta getaran (g)', 'Delta sudut (deg)', 'Status',
];

/**
 * Satu baris CSV — urutannya wajib sama dengan CSV_HEADER.
 *
 * Jam diberi sufiks " WIB" (persis seperti CSV skripsi: `12:31:42.220 WIB`).
 * Bukan hiasan: tanpa teks tambahan, Excel mengubah `21:42:49.259` menjadi
 * nilai waktu lalu menampilkannya sebagai `9:42:49 PM` — milidetiknya hilang
 * dan beda 79 ms antar kolom tidak terlihat sama sekali.
 */
function csvRow(r: SensorData): string[] {
  const terima = r.created_at ? wibParts(r.created_at) : null;
  const kirim = txClock(r);
  return [
    terima?.date ?? '',
    kirim ? `${kirim} WIB` : '',
    terima ? `${terima.clock} WIB` : '',
    delayMs(r),
    dec(r.soil_saturation, 2),
    dec(r.vibration_freq, 3),
    dec(r.tilt_angle, 2),
    r.status_level ?? '',
  ];
}

/** Kutip setiap field supaya nilai berkoma tidak memecah kolom. */
function csvLine(fields: string[]): string {
  return fields.map((f) => `"${f.replace(/"/g, '""')}"`).join(',');
}

export default function DataPage() {
  const [day, setDay] = useState(todayWib);
  const [rows, setRows] = useState<SensorData[]>([]);
  // Tanpa database tidak ada yang perlu dimuat, jadi state awalnya sudah selesai.
  const [loaded, setLoaded] = useState(!SUPABASE_ENABLED);
  const [busy, setBusy] = useState(false);
  const [refreshKey, setRefreshKey] = useState(0);
  const [notice, setNotice] = useState('');
  const [confirmDelete, setConfirmDelete] = useState(false);

  useEffect(() => {
    if (!SUPABASE_ENABLED) return;
    let cancelled = false;
    // Muat ulang saat tanggal berganti atau tombol 🔄 ditekan. setState terjadi
    // di dalam callback async, bukan di badan efek.
    void (async () => {
      setBusy(true);
      const data = await fetchSensorDataForDay(day);
      if (cancelled) return;
      setRows(data);
      setLoaded(true);
      setBusy(false);
      setNotice(data.length === 0
        ? 'Tidak ada sampel pada tanggal ini. Pastikan RX realtime menyala dan sudah di-flash firmware terbaru.'
        : '');
    })();
    return () => { cancelled = true; };
  }, [day, refreshKey]);

  function exportCSV() {
    if (rows.length === 0) return;
    const lines = [csvLine(CSV_HEADER), ...rows.map((r) => csvLine(csvRow(r)))];
    const csv = '\ufeff' + lines.join('\r\n') + '\r\n';
    const link = document.createElement('a');
    link.href = URL.createObjectURL(new Blob([csv], { type: 'text/csv;charset=utf-8' }));
    link.download = `ladet-sampel-${day}.csv`;
    link.click();
    URL.revokeObjectURL(link.href);
  }

  async function runDelete() {
    if (busy) return;
    setBusy(true);
    setNotice('');
    const err = await deleteSensorDataForDay(day);
    setConfirmDelete(false);
    if (err) {
      setBusy(false);
      setNotice(`Gagal menghapus: ${err}`);
      return;
    }
    const n = rows.length;
    setRows([]);
    setBusy(false);
    setNotice(`${n} sampel pada ${day} dihapus dari database. Simpan CSV-nya dulu kalau belum.`);
  }

  const withDelay = rows.filter((r) => delayMs(r) !== '').length;
  const avgDelay = withDelay > 0
    ? rows.reduce((a, r) => a + (Number(delayMs(r)) || 0), 0) / withDelay
    : null;

  return (
    <main className="min-h-screen bg-gray-50 pb-8">
      <header className="bg-white border-b border-gray-200 px-4 py-3 sticky top-0 z-40 shadow-sm">
        <div className="max-w-2xl mx-auto">
          <h1 className="text-base font-black text-gray-800">🗂 Data Sampel</h1>
          <p className="text-[10px] text-gray-400">
            Arsip 10 detik dari RX — unduh CSV harian, lalu hapus supaya database tetap kurus
          </p>
        </div>
      </header>

      <div className="px-4 py-4 flex flex-col gap-4 max-w-2xl mx-auto">

        {!SUPABASE_ENABLED && (
          <p className="text-[11px] font-semibold text-amber-800 bg-amber-50 border border-amber-200 rounded-xl px-3 py-2">
            Database belum aktif (env Supabase kosong), jadi tidak ada sampel yang bisa dibaca di sini.
          </p>
        )}

        {/* Kontrol */}
        <section className="bg-white rounded-2xl border border-gray-200 shadow-sm overflow-hidden">
          <div className="p-4 flex flex-col gap-3">
            <div className="flex items-end gap-2">
              <div className="flex flex-col gap-1 flex-1">
                <label htmlFor="tanggal" className="text-xs font-semibold text-gray-600">Tanggal (WIB)</label>
                <input
                  id="tanggal"
                  type="date"
                  value={day}
                  max={todayWib()}
                  onChange={(e) => { if (e.target.value) setDay(e.target.value); }}
                  className="rounded-xl border border-gray-200 bg-gray-50 px-3 py-2.5 text-sm text-gray-800
                    focus:outline-none focus:ring-2 focus:ring-gray-400"
                />
              </div>
              <button
                type="button"
                onClick={() => setRefreshKey((k) => k + 1)}
                disabled={busy}
                className="rounded-xl bg-gray-800 text-white font-bold text-sm px-4 py-2.5
                  shadow-md active:scale-95 transition-transform disabled:opacity-40"
              >
                {busy ? 'Memuat…' : '🔄 Muat'}
              </button>
            </div>

            <div className="grid grid-cols-2 gap-2">
              <button
                type="button"
                onClick={exportCSV}
                disabled={rows.length === 0}
                className="rounded-xl bg-gray-100 hover:bg-gray-200 disabled:opacity-40 disabled:cursor-not-allowed
                  px-3 py-2.5 text-xs font-bold text-gray-700 transition-colors"
              >
                ⬇ Unduh CSV ({rows.length})
              </button>
              <button
                type="button"
                onClick={() => setConfirmDelete(true)}
                disabled={rows.length === 0 || busy}
                className="rounded-xl bg-red-600 hover:bg-red-500 disabled:opacity-40 disabled:cursor-not-allowed
                  px-3 py-2.5 text-xs font-bold text-white transition-colors"
              >
                🗑 Hapus tanggal ini
              </button>
            </div>
          </div>
        </section>

        {notice && (
          <p className="text-[11px] font-semibold text-amber-800 bg-amber-50 border border-amber-200 rounded-xl px-3 py-2">
            {notice}
          </p>
        )}

        {/* Ringkasan */}
        {rows.length > 0 && (
          <section className="bg-white rounded-2xl border border-gray-200 shadow-sm overflow-hidden">
            <div className="px-4 py-3 border-b border-gray-100 bg-gray-50">
              <h2 className="text-sm font-bold text-gray-700">Ringkasan {day}</h2>
            </div>
            <div className="p-4 grid grid-cols-2 sm:grid-cols-4 gap-3 text-center">
              <div>
                <p className="text-lg font-black text-gray-800">{rows.length}</p>
                <p className="text-[10px] text-gray-500">sampel</p>
              </div>
              <div>
                <p className="text-lg font-black text-gray-800">
                  {rows[0].created_at ? wibParts(rows[0].created_at).clock : '-'}
                </p>
                <p className="text-[10px] text-gray-500">t_terima pertama</p>
              </div>
              <div>
                <p className="text-lg font-black text-gray-800">
                  {avgDelay == null ? '-' : avgDelay.toFixed(0)}
                </p>
                <p className="text-[10px] text-gray-500">rata-rata delay (ms)</p>
              </div>
              <div>
                <p className="text-lg font-black text-gray-800">
                  {withDelay}<span className="text-xs text-gray-400">/{rows.length}</span>
                </p>
                <p className="text-[10px] text-gray-500">sampel punya delay</p>
              </div>
            </div>
          </section>
        )}

        {/* Cuplikan */}
        {loaded && rows.length > 0 && (
          <section className="bg-white rounded-2xl border border-gray-200 shadow-sm overflow-hidden">
            <div className="px-4 py-3 border-b border-gray-100 bg-gray-50">
              <h2 className="text-sm font-bold text-gray-700">
                20 baris pertama <span className="text-gray-400 font-normal">(dari {rows.length})</span>
              </h2>
              <p className="text-[10px] text-gray-400">Isi CSV persis seperti ini, 8 kolom</p>
            </div>
            <div className="overflow-x-auto">
              <table className="w-full text-[11px]">
                <thead className="bg-gray-50 text-gray-500">
                  <tr>
                    <th className="text-left px-3 py-2 font-semibold whitespace-nowrap">t_kirim</th>
                    <th className="text-left px-3 py-2 font-semibold whitespace-nowrap">t_terima</th>
                    <th className="text-right px-3 py-2 font-semibold whitespace-nowrap">Delay</th>
                    <th className="text-right px-3 py-2 font-semibold whitespace-nowrap">%</th>
                    <th className="text-right px-3 py-2 font-semibold whitespace-nowrap">Δg</th>
                    <th className="text-right px-3 py-2 font-semibold whitespace-nowrap">Δsudut</th>
                    <th className="text-left px-3 py-2 font-semibold whitespace-nowrap">Status</th>
                  </tr>
                </thead>
                <tbody className="text-gray-700">
                  {rows.slice(0, 20).map((r) => (
                    <tr key={r.id} className="border-t border-gray-100">
                      <td className="px-3 py-1.5 font-mono whitespace-nowrap">{txClock(r) || '—'}</td>
                      <td className="px-3 py-1.5 font-mono whitespace-nowrap">
                        {r.created_at ? wibParts(r.created_at).clock : '—'}
                      </td>
                      <td className="px-3 py-1.5 text-right font-mono">{delayMs(r) || '—'}</td>
                      <td className="px-3 py-1.5 text-right font-mono">{dec(r.soil_saturation, 2)}</td>
                      <td className="px-3 py-1.5 text-right font-mono">{dec(r.vibration_freq, 3)}</td>
                      <td className="px-3 py-1.5 text-right font-mono">{dec(r.tilt_angle, 2)}</td>
                      <td className="px-3 py-1.5 whitespace-nowrap">{r.status_level}</td>
                    </tr>
                  ))}
                </tbody>
              </table>
            </div>
          </section>
        )}

        <p className="text-center text-[10px] text-gray-400">
          Perekaman dijalankan firmware RX realtime (1 sampel / 10 detik) — tidak perlu dashboard terbuka.
        </p>
      </div>

      {/* Konfirmasi hapus */}
      {confirmDelete && (
        <div
          className="fixed inset-0 z-50 flex items-center justify-center bg-black/50 px-4"
          onClick={() => { if (!busy) setConfirmDelete(false); }}
        >
          <div
            className="w-full max-w-xs rounded-2xl border border-gray-200 bg-white p-5 shadow-2xl"
            onClick={(e) => e.stopPropagation()}
          >
            <h3 className="text-sm font-bold text-gray-800 mb-1">Hapus data {day}?</h3>
            <p className="text-[11px] text-gray-500 mb-4 leading-relaxed">
              {rows.length} sampel dihapus dari database untuk semua perangkat. Pastikan CSV-nya sudah diunduh —
              tindakan ini tidak bisa dibatalkan.
            </p>
            <div className="flex gap-2">
              <button
                type="button"
                onClick={() => setConfirmDelete(false)}
                disabled={busy}
                className="flex-1 rounded-xl py-2 text-sm font-bold bg-gray-100 hover:bg-gray-200 text-gray-700 disabled:opacity-40 transition-colors"
              >
                Batal
              </button>
              <button
                type="button"
                onClick={() => void runDelete()}
                disabled={busy}
                className="flex-1 rounded-xl py-2 text-sm font-bold bg-red-600 hover:bg-red-500 text-white disabled:opacity-40 transition-colors"
              >
                {busy ? 'Menghapus…' : 'Ya, hapus'}
              </button>
            </div>
          </div>
        </div>
      )}
    </main>
  );
}
