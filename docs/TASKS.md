# Checklist implementasi IRIS

Setiap centang membutuhkan bukti yang dapat diperiksa. Catat hasil dan lingkungan pengujian di [CONTEXT.md](CONTEXT.md). Urutan pekerjaan mengikuti roadmap [development.md](development.md).

MVP lab sudah lulus, tetapi belum menjadi bukti kesiapan produksi. Setelah deteksi dan laporan, prioritas fitur berikutnya adalah scenario replay. Jika pilot produksi direncanakan, penetapan hardware dan workload benchmark dapat berjalan paralel.

## Kelayakan platform

- [x] Siapkan scaffold CMake dan definisi toolchain QNX x86_64 untuk probe awal.
- [x] Kompilasi dan jalankan probe platform, SQLite, dan ncurses pada host. Hasil tercatat di [CONTEXT.md](CONTEXT.md).
- [x] Cross-build lima probe dan workload baseline melalui driver GNU 12.2.0 di SDP. Verifikasi ELF x86-64, loader QNX, dan SHA-256 keenam executable.
- [x] Verifikasi build CMake pada Linux dan cross-build QNX, jalankan CTest pada host, dan catat versi paket SDP dari inventaris instalasi.
- [x] Boot QEMU dengan instrumented kernel dan SAT. Jalankan workload awal dan simpan output OS/release/arsitektur.
- [x] Jalankan pada guest QNX dan verifikasi hasil contoh ncurses dengan terminfo, SQLite, serta native IPC request/reply.
- [x] Rekam fixture native, simpan metadata dan checksum, lalu buktikan libtraceparser dapat mendekodenya pada platform yang dipilih.
- [x] Siapkan workload baseline dengan jumlah iterasi tetap dan verifikasi keluaran latensi pada host.
- [x] Ukur baseline workload dengan dan tanpa tracing. Catat event rate, overhead, drop, dan lingkungan ukur.

## Recorder

- [x] Implementasikan satu pemilik sesi SAT, capture ring, trigger manual/crash, post-trigger window, dan rearm.
- [x] Verifikasi exit normal dan abnormal dengan supervisor child. Simpan bukti klasifikasi.
- [x] Segel trace dan manifest ke bounded spool. Uji checksum, retry, disk penuh, drop counter, gap, dan kelangsungan workload saat exporter gagal.

## Core dan daemon

- [x] Versikan kontrak event, insiden, dan IPC. Uji validasi pesan, otorisasi, timeout, dan kompatibilitas codec.
- [x] Normalisasi clock, sequence, provenance, dan instance PID/TID. Uji event terlambat dan ID yang dipakai ulang.
- [x] Implementasikan migrasi SQLite, ingestion idempotent, deteksi konflik, serta recovery setelah restart.
- [x] Rekonstruksi scheduling dan IPC. Verifikasi pasangan ambigu, pulse, UNKNOWN, dan gap dengan fixture.

## TUI dan CLI

- [x] Tampilkan health, insiden, timeline per CPU/thread, IPC, dan detail evidence. Uji pencarian, zoom, filter, seek, dan playback.
- [x] Hubungkan CLI dan TUI ke layanan bersama. Uji bundle offline, import berulang, cursor pagination, exit code CLI, dan output JSON.
- [x] Tambahkan golden test grid sel dan ukur render, latensi input, serta idle CPU TUI pada VM referensi dengan satu juta event. Resize, monokrom, dan pemulihan terminal diuji melalui PTY host; disconnect/timeout diuji untuk CLI native. [Hasil dan cara mengulang](runbooks/tui-benchmark.md).
- [x] Sediakan launcher lab satu perintah tanpa rebuild atau recorder otomatis. Uji boot dashboard, persistensi capture setelah restart, dan isolasi mode snapshot. [Panduan launcher](runbooks/qnx-launcher.md).

## Gerbang MVP

- [x] Ulangi alur boot → capture crash → import → inspeksi timeline dari fixture dan workload terdokumentasi. Periksa provenance, gap, idempotensi, dan seluruh kriteria P0.
- [x] Dokumentasikan overhead terukur dan keterbatasan, pastikan kehilangan data terdeteksi, dan periksa ketiadaan deployment secret. Lihat [kriteria penerimaan](PRD.md).

## Deteksi dan laporan

- [x] Tambahkan marker release/completion serta uji lateness, open violation, indeterminate, dan deduplikasi per job. [Bukti host dan QNX](CONTEXT.md#deteksi-deadline-per-job).
- [x] Implementasikan rules RCA offline. Setiap temuan merujuk ID bukti sumber dan versi aturan, serta membedakan fakta teramati, inferensi, dan kondisi yang tidak diketahui karena bukti kurang.
- [x] Ekspor laporan Markdown dan JSON yang menyertakan ID bukti, versi parser/aturan, dan revisi analisis. Uji bahwa ekspor berulang dari input dan revisi yang sama menghasilkan output identik. [Bukti host dan QNX](CONTEXT.md#rca-offline-dan-laporan).

## Scenario replay

- [ ] Siapkan orchestrator VM terisolasi, scenario manifest, allowlist, timeout, dan cleanup.
- [ ] Jalankan baseline dan skenario crash, IPC delay, deadline miss, CPU contention, serta trace loss hanya di VM lab terisolasi.
- [ ] Impor result bundle dan tampilkan perbandingan tiap skenario dengan baseline beserta keterbatasan bukti.

## Tindak lanjut operasional

- [x] Uji timeout dan putus koneksi native pada TUI QNX. Status kegagalan, input TUI, pemulihan query, dan pengembalian konfigurasi terminal diverifikasi dengan `lab/qnx/test-tui-ipc.exp`.
- [ ] Tambahkan trigger manual dari CLI dengan kontrol akses dan uji bahwa recorder menyegel capture. Trigger melalui sinyal sudah tersedia.
- [ ] Tambahkan ekspor bundle sebagai arsip. Uji bahwa manifest dan checksum trace tetap cocok setelah arsip dibuka kembali. Saat ini bundle berupa direktori capture tersegel.
- [ ] Tambahkan boot ID untuk membedakan capture dari boot yang sama dan berbeda. Verifikasi dengan capture sebelum dan setelah reboot.
- [ ] Kalibrasi penyelarasan clock monotonik recorder dengan SAT dan dokumentasikan ketidakpastiannya. Jangan menyamakan timestamp kedua domain tanpa kalibrasi.

Korelasi IPC native tetap `incomplete` atau `ambiguous` bila trace tidak menyediakan identitas yang cukup. Jangan menebak pasangan event hanya dari kedekatan timestamp.

## Hardening dan penerimaan produksi

- [ ] Sepakati hardware target, workload representatif, dan kontrak deadline bersama pemilik workload sebelum menjalankan benchmark penerimaan.
- [ ] Ukur overhead recorder dan jitter pada hardware target dengan baseline tanpa tracing. Verifikasi tambahan CPU maksimal 5 poin persentase, kenaikan p99 latensi workload maksimal 5%, dan tidak ada kehilangan data tanpa indikator. Catat hasil terhadap kontrak deadline workload dan [target penerimaan](PRD.md#target-kualitas-awal).
- [x] Uji regresi Store dengan pembaca aktif dan tiga penghentian writer berulang sebelum commit. Verifikasi integritas, impor ulang, dan indikator kehilangan data pada host dan QNX.
- [ ] Jalankan stress test ingestion dan query sesuai budget dengan workload berkelanjutan yang representatif; regresi Store berukuran tetap belum memenuhi gate ini.
- [ ] Tetapkan kebijakan otorisasi IPC produksi. Perluas uji penolakan akses dan verifikasi bahwa bundle tidak valid atau melebihi batas ditolak.
- [ ] Tetapkan kebijakan retention dan uji pembersihan spool sesuai batas, termasuk pengarsipan bundle mentah.
- [x] Buat backup SQLite yang konsisten saat WAL aktif dan uji restore serta integritas data. Lihat [runbook](runbooks/analysis.md#backup-and-restore).
- [ ] Verifikasi ketahanan spool dan database saat listrik padam pada hardware uji. Setelah boot ulang, periksa bahwa capture tersegel tetap valid dan kehilangan data tidak tersembunyi.
- [ ] Tinjau hasil hardening, budget performa, dan batasan yang belum tertutup sebelum menetapkan release candidate.

## AI opsional

- [ ] Bila adapter AI diaktifkan, sanitasi evidence dan validasi ID bukti, counter-evidence, confidence kualitatif, serta langkah verifikasi. Adapter ini bukan syarat MVP atau RCA offline.
