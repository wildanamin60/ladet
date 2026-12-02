'use client';

import { FIRMWARE_THRESHOLDS } from '@/lib/thresholds';

const LADET_TOPIC_LIST = [
  'ladet/data',              // RX → dashboard (JSON nested)
  'ladet/config/distance',   // web → RX (retained) — jarak metadata yang dilaporkan payload
  'ladet/config/status',     // RX → web (konfirmasi config)
  'ladet/config/cmd',        // web → RX (ENGINEER / RUN / MONITOR)
  'ladet/config/public_mode',// web → RX & halaman warga
  'ladet/rx/online',         // LWT / heartbeat RX
  'ladet/rx/status',         // RX → web (diagnostik: reset, boot count, uptime)
  'ladet/tx/online',         // bukti TX terlihat RX via LoRa
];

const AMBANG = [
  {
    icon: '💧',
    nama: 'Kelembapan Tanah (SEN0308)',
    nilai: `> ${FIRMWARE_THRESHOLDS.soilSaturationPct} %`,
    level: 'HATI-HATI',
    warna: 'text-yellow-700 bg-yellow-50 border-yellow-200',
  },
  {
    icon: '📳',
    nama: 'Getaran (ADXL345)',
    nilai: `> ${FIRMWARE_THRESHOLDS.deltaG} Δg`,
    level: 'WASPADA',
    warna: 'text-orange-700 bg-orange-50 border-orange-200',
  },
  {
    icon: '📐',
    nama: 'Kemiringan (BNO055)',
    nilai: `> ${FIRMWARE_THRESHOLDS.deltaThetaDeg}°`,
    level: 'BAHAYA',
    warna: 'text-red-700 bg-red-50 border-red-200',
  },
];

export default function ReferensiPage() {
  return (
    <main className="min-h-screen bg-gray-50 pb-8">
      <header className="bg-white border-b border-gray-200 px-4 py-3 sticky top-0 z-40 shadow-sm">
        <div className="max-w-lg mx-auto">
          <h1 className="text-base font-black text-gray-800">📚 Referensi Sistem</h1>
          <p className="text-[10px] text-gray-400">LADET — ambang sensor, topik MQTT & kanal Telegram</p>
        </div>
      </header>

      <div className="px-4 py-4 flex flex-col gap-5 max-w-lg mx-auto">

        {/* Ambang batas — read only */}
        <section className="bg-white rounded-2xl border border-gray-200 shadow-sm overflow-hidden">
          <div className="px-4 py-3 border-b border-gray-100 bg-gray-50">
            <h2 className="text-sm font-bold text-gray-700">📏 Ambang Sensor Aktif</h2>
            <p className="text-[10px] text-gray-400">Dibaca langsung dari config/ladet-calibration.json</p>
          </div>
          <div className="p-4 flex flex-col gap-2">
            {AMBANG.map(a => (
              <div key={a.nama} className="flex items-center justify-between gap-3 border-b border-gray-100 pb-2 last:border-0 last:pb-0">
                <div className="min-w-0">
                  <p className="text-xs font-semibold text-gray-700 truncate">{a.icon} {a.nama}</p>
                  <p className="text-[11px] text-gray-500 font-mono">{a.nilai}</p>
                </div>
                <span className={`shrink-0 text-[10px] font-bold px-2 py-1 rounded-full border ${a.warna}`}>
                  {a.level}
                </span>
              </div>
            ))}
            <p className="mt-2 text-[10px] leading-relaxed text-gray-500 bg-gray-50 rounded-xl p-3">
              Halaman ini <b>tidak bisa mengubah ambang</b>. Satu-satunya sumber angka adalah
              <code className="mx-1">config/ladet-calibration.json</code>:
              ubah di sana → <code>npm run config:sync</code> → flash ulang <b>TX</b>
              (dan <b>RX realtime</b> untuk label LCD). Web ikut saat push ke <code>main</code>.
              Status yang tampil tetap milik firmware (<code>STATUS=</code> di paket LoRa).
            </p>
          </div>
        </section>

        {/* Topics */}
        <section className="bg-white rounded-2xl border border-gray-200 shadow-sm overflow-hidden">
          <div className="px-4 py-3 border-b border-gray-100 bg-gray-50">
            <h2 className="text-sm font-bold text-gray-700">📡 Topik MQTT</h2>
            <p className="text-[10px] text-gray-400">Broker & topik diatur lewat environment, bukan dari halaman ini</p>
          </div>
          <div className="p-4">
            <div className="bg-gray-50 rounded-xl p-3 text-[10px] font-mono text-gray-600 space-y-0.5">
              {LADET_TOPIC_LIST.map(t => {
                const [topic, ...note] = t.split(',');
                return (
                  <p key={topic}>
                    {topic}
                    {note.length > 0 && <span className="text-gray-400">,{note.join(',')}</span>}
                  </p>
                );
              })}
            </div>
          </div>
        </section>

        {/* Telegram */}
        <section className="bg-white rounded-2xl border border-gray-200 shadow-sm overflow-hidden">
          <div className="px-4 py-3 border-b border-gray-100 bg-gray-50">
            <h2 className="text-sm font-bold text-gray-700">📨 Kanal Telegram</h2>
            <p className="text-[10px] text-gray-400">Notifikasi dikirim firmware RX, bukan dari browser</p>
          </div>
          <div className="p-4">
            <a href="https://t.me/ladetklungkungsigapcare" target="_blank" rel="noopener noreferrer"
              className="block text-center w-full py-3 rounded-2xl bg-blue-600 text-white font-bold text-sm shadow-md active:scale-95 transition-transform">
              Buka Kanal LADET Klungkung Sigap Care
            </a>
          </div>
        </section>

        <p className="text-center text-[10px] text-gray-400 pb-2">
          LADET v1.0 · Teknik Elektro · Universitas Jember
        </p>
      </div>
    </main>
  );
}
