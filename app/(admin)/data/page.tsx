'use client';

import { useEffect, useState } from 'react';
import { formatTimeWIB } from '@/lib/calculations';
import {
  SUPABASE_ENABLED,
  fetchSensorDataForDay,
  deleteSensorDataForDay,
  type SensorData,
} from '@/lib/supabase';

/** Tanggal hari ini menurut WIB dalam bentuk 'YYYY-MM-DD' (en-CA = ISO). */
function todayWib(): string {
  return new Date().toLocaleDateString('en-CA', { timeZone: 'Asia/Jakarta' });
}

function num(v: number | null | undefined, digits: number): string {
  return typeof v === 'number' && Number.isFinite(v) ? v.toFixed(digits) : '';
}

function average(values: number[]): number | null {
  if (values.length === 0) return null;
  return values.reduce((a, b) => a + b, 0) / values.length;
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
    // Muat ulang otomatis saat tanggal berganti atau tombol 🔄 ditekan.
    // setState terjadi di dalam callback async, bukan di badan efek.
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
    const header = [
      'Waktu (WIB)', 'Level', 'Kelembapan (%)', 'Delta G (g)', 'Tilt (deg)',
      'Baterai (V)', 'RSSI (dBm)', 'SNR (dB)', 'SF', 'Bandwidth (kHz)',
    ].join(',');
    const lines = rows.map((r) => [
      new Date(r.created_at ?? '').toLocaleString('id-ID', {
        timeZone: 'Asia/Jakarta',
        year: 'numeric', month: '2-digit', day: '2-digit',
        hour: '2-digit', minute: '2-digit', second: '2-digit', hour12: false,
      }),
      r.status_level ?? '',
      num(r.soil_saturation, 2),
      num(r.vibration_freq, 3),
      num(r.tilt_angle, 2),
      num(r.vbat, 2),
      num(r.rssi, 0),
      num(r.snr, 2),
      r.spreading_factor ?? '',
      num(r.bandwidth_khz, 0),
    ].join(','));
    const csv = '\ufeff' + [header, ...lines].join('\r\n');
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

  const avgRssi = average(rows.map((r) => r.rssi).filter((v) => typeof v === 'number'));
  const avgSnr  = average(rows.map((r) => r.snr).filter((v) => typeof v === 'number'));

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
            RX tetap menyimpan sendiri saat env-nya diisi.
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
                  {formatTimeWIB(rows[0].created_at ?? '')}
                </p>
                <p className="text-[10px] text-gray-500">sampel pertama</p>
              </div>
              <div>
                <p className="text-lg font-black text-gray-800">
                  {avgRssi == null ? '-' : avgRssi.toFixed(0)}
                </p>
                <p className="text-[10px] text-gray-500">rata-rata RSSI (dBm)</p>
              </div>
              <div>
                <p className="text-lg font-black text-gray-800">
                  {avgSnr == null ? '-' : avgSnr.toFixed(2)}
                </p>
                <p className="text-[10px] text-gray-500">rata-rata SNR (dB)</p>
              </div>
            </div>
          </section>
        )}

        {/* Cuplikan */}
        {loaded && rows.length > 0 && (
          <section className="bg-white rounded-2xl border border-gray-200 shadow-sm overflow-hidden">
            <div className="px-4 py-3 border-b border-gray-100 bg-gray-50">
              <h2 className="text-sm font-bold text-gray-700">
                20 sampel pertama <span className="text-gray-400 font-normal">(dari {rows.length})</span>
              </h2>
            </div>
            <div className="overflow-x-auto">
              <table className="w-full text-[11px]">
                <thead className="bg-gray-50 text-gray-500">
                  <tr>
                    <th className="text-left px-3 py-2 font-semibold">Waktu</th>
                    <th className="text-right px-3 py-2 font-semibold">%</th>
                    <th className="text-right px-3 py-2 font-semibold">Δg</th>
                    <th className="text-right px-3 py-2 font-semibold">Tilt</th>
                    <th className="text-right px-3 py-2 font-semibold">RSSI</th>
                    <th className="text-right px-3 py-2 font-semibold">SNR</th>
                    <th className="text-left px-3 py-2 font-semibold">Status</th>
                  </tr>
                </thead>
                <tbody className="text-gray-700">
                  {rows.slice(0, 20).map((r) => (
                    <tr key={r.id} className="border-t border-gray-100">
                      <td className="px-3 py-1.5 font-mono whitespace-nowrap">{formatTimeWIB(r.created_at ?? '')}</td>
                      <td className="px-3 py-1.5 text-right font-mono">{num(r.soil_saturation, 1)}</td>
                      <td className="px-3 py-1.5 text-right font-mono">{num(r.vibration_freq, 3)}</td>
                      <td className="px-3 py-1.5 text-right font-mono">{num(r.tilt_angle, 2)}</td>
                      <td className="px-3 py-1.5 text-right font-mono">{num(r.rssi, 0)}</td>
                      <td className="px-3 py-1.5 text-right font-mono">{num(r.snr, 1)}</td>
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
