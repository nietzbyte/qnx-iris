# Checklist implementasi IRIS

Setiap centang membutuhkan bukti yang dapat diperiksa. Catat hasil dan lingkungan pengujian di [CONTEXT.md](CONTEXT.md). Urutan pekerjaan mengikuti roadmap [development.md](development.md).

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

- [ ] Tambahkan marker release/completion serta uji lateness, open violation, indeterminate, dan deduplikasi per job.
- [ ] Jalankan rules RCA offline dan ekspor Markdown/JSON deterministik dengan evidence ID, versi, dan revisi analisis.

## Scenario replay

- [ ] Siapkan orchestrator VM terisolasi, scenario manifest, allowlist, timeout, dan cleanup.
- [ ] Bandingkan baseline dengan skenario crash, IPC delay, deadline miss, CPU contention, dan trace loss. Impor result bundle dan tampilkan hasil perbandingan.

## AI opsional dan hardening

- [ ] Bila adapter AI diaktifkan, sanitasi evidence dan validasi ID bukti, counter-evidence, confidence kualitatif, serta langkah verifikasi.
- [ ] Jalankan stress test, recovery SQLite, dan uji keamanan IPC/bundle. Verifikasi retention serta backup konsisten.
- [ ] Ukur jitter dan overhead recorder di hardware yang disepakati. Tinjau budget performa dan batasan sebelum release candidate.
