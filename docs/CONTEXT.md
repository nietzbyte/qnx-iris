# Progres pengembangan IRIS

**Update 2 Desember 2026.** Gerbang MVP lulus. Deteksi deadline berbasis marker, RCA offline, dan ekspor laporan deterministik telah diuji pada host dan guest QNX. Scenario replay masih terbuka.

**Hackathon handoff, December 11, 2026.** The [English judge quickstart](runbooks/judge-quickstart.md) was exercised from the working tree in a licensed Linux x86_64 SDP environment. The documented manual build produced a fresh guest image with SDP 8.0/GCC 12.2.0 (`build/qnx-validation/build-5FgR4k`). The launcher and IPC recovery tests passed against that image; the deadline-marker and offline-report test passed on the separately prepared, equivalent verified lab image. Local logs: `build/qnx-validation/judge-{build,launcher,tui-ipc,deadlines}.log`. Publication of the complete judged revision and a public demo video are still open; see the [submission checklist](HACKATHON.md#before-submitting).

| Bukti yang tersedia | Yang dapat disimpulkan |
|---|---|
| [development.md](development.md) | Memuat usulan requirement, kontrak data dan IPC, budget, dan roadmap. |
| [tests/smoke/platform.c](../tests/smoke/platform.c) | Probe membaca OS, release, dan arsitektur melalui uname(). Kegagalan syscall menghasilkan exit code 1. |
| [main-arm64](../lab/qnx/prebuilt/main-arm64) dan [main-x86](../lab/qnx/prebuilt/main-x86) | Inspeksi dengan file mengidentifikasi ELF 64-bit AArch64 dan x86-64 dengan interpreter /usr/lib/ldqnx-64.so.2. String compiler di main-x86 menyebut GCC 12.2.0 dan QNX8.0.0 build 1008. Kedua biner lama disimpan sebagai referensi. Pengujian guest menggunakan probe hasil build baru. |
| [README](../README.md), [PRD](PRD.md), [arsitektur](ARCHITECTURE.md), [checklist](TASKS.md), [instruksi agen](../AGENTS.md), dan [contoh environment](../.env.example) | Dokumentasi kerja telah diturunkan dari spesifikasi. |

## Deteksi deadline per job

- Pada macOS arm64, `cmake --build build/phase-ui-host -j 4` berhasil dan `ctest --test-dir build/phase-ui-host --output-on-failure` lulus 5/5. [Uji core](../tests/analysis/core.cpp) mencakup batas deadline tepat, lateness, open violation, gap, timestamp hilang, overflow, dan marker duplikat. [Integrasi klien](../tests/client/integration.py) memeriksa pembacaan v1/v2 dan temuan v3 lewat `irisctl`.
- Pada QNX 8.0.0 x86_64 (SDP `8.0.0.00141T202311271501L`, GCC 12.2.0 build 1008, QEMU TCG satu vCPU), [smoke test](../lab/qnx/test-deadlines.exp) merekam dan mengimpor `incident-MhB8Wt`, SHA-256 `da2b14c17a47ec37119a4762a6798f54134baaf8712da6c1e514de3d4b4a4ca0`. Untuk task 42, job 1 (record 5183–5184) selesai dalam 60.036 ns dengan budget 5 detik: `on_time`. Job 2 (5185–5240) selesai dalam 22.531.519 ns dengan budget 1 ms: `late`, selisih 21.531.519 ns. Empat marker tidak valid tetap `USER_MARKER` tanpa temuan. Guest shutdown normal.
- [Cara mengulang dan membaca hasil](runbooks/deadlines.md). Capture guest membuktikan dua job selesai, bukan open violation pada target, trigger otomatis, atau jitter hardware.

## RCA offline dan laporan

- macOS arm64: `cmake --build build/phase-ui-host -j 4` berhasil dan `ctest --test-dir build/phase-ui-host --output-on-failure` lulus 5/5. [Integrasi klien](../tests/client/integration.py) memeriksa hasil aturan, referensi bukti, timestamp di atas 2^53, batas sampel, dan output identik saat ekspor diulang pada kedua format.
- QNX 8.0.0 x86_64, SDP 8.0/GCC 12.2.0, QEMU TCG satu vCPU: [smoke test](../lab/qnx/test-deadlines.exp) lulus pada image `guest-H5SCyb`. Capture `incident-W6lKJD` menghasilkan temuan `deadline_violation` dengan bukti record 4972 dan 5007, serta lateness 22.255.325 ns. Hash masing-masing format sama antara laporan dari database dan laporan dari bundle offline. Log lokal: `opencode/qnx-deadlines.kSQkeV/run.hAGqDe/serial.log` di direktori temporer sesi.
- [Cara pakai, kontrak, dan batas aturan](runbooks/reports.md). READY panjang atau IPC lambat adalah petunjuk investigasi, bukan diagnosis starvation, deadlock, atau priority inversion. Replay dan AI tidak dipakai.

## Verifikasi TUI dan CLI

`iris` dan `irisctl` memakai query bersama lewat IPC QNX atau SQLite read-only. Mode bundle membaca capture tersegel v1 melalui parser native. [Panduan operasi](runbooks/clients.md) dan [kontrak IPC](../contracts/ipc.md).

| Pengujian | Hasil |
|---|---|
| Host | CTest macOS arm64 lulus 5/5. Suite integrasi mencakup JSON, exit code, cursor timestamp sama dan null, serta PTY VT100 monokrom, resize, search, filter, zoom, seek, playback, dan pemulihan terminal saat quit/SIGTERM. Suite integrasi juga lulus pada Ubuntu 24.04. |
| Build QNX | Cross-build direct SDP 8.0/GCC 12.2.0 membangun `iris`, `irisctl`, dan `iris-analyzerd`. Bukti build guest awal: `build/qnx-validation/build-AKdRGr`; cross-build setelah perubahan serialisasi cursor: `build/qnx-validation/build-yc79I5`. |
| Guest QNX | Capture manual `incident-2KU4Xo` berisi 15.217 event; ukuran 251.927 byte dan checksum cocok. Query live health, detail, event, timeline dan IPC berhasil. Halaman event memberikan sequence 0–2 lalu 3–5; IPC tanpa korelasi tetap `incomplete`. |
| Offline dan timeout | Impor CLI pertama menghasilkan `imported: true`, pengulangan menghasilkan `false`, keduanya exit 0. Halaman pertama dari `--offline`, `--db`, dan IPC identik. Daemon yang dijeda menghasilkan timeout 1,08 detik dengan exit 3; query kembali berhasil setelah daemon dilanjutkan. Saat daemon berhenti, CLI juga keluar dengan kode 3. |
| Terminal guest | Mode live dan offline berhasil menampilkan capture pada serial QNX menggunakan `TERM=qansi`. Keduanya keluar dengan kode 0 dan memulihkan `stty`. Bukti guest: `build/qnx-validation/native-clients.pCLZSm/serial.log` dan `driver.log` di direktori yang sama. |
| Navigasi TUI baru | CTest macOS 5/5 setelah perubahan; PTY VT100 menguji resize ke 64x20, alur Overview/Incidents/Timeline dengan Enter, dan Esc dari IPC. Cross-build SDP 8.0: `build/qnx-validation/build-VGjjca`. Guest QNX `TERM=qansi` memverifikasi alur Enter, IPC, evidence, quit dan pemulihan `stty` pada mode live dan offline. Bukti: `build/qnx-validation/redesign-smoke.sBtss9/serial-attempt1.log`. |
| Timeline satu timestamp | 29 November 2026: CTest macOS lulus 5/5, termasuk regresi PTY. Cross-build SDP 8.0: `build/qnx-validation/build-oOeKdr`. Guest QNX 8.0.0 x86_64 (`TERM=qansi`, 80x24) membaca fixture SQLite dengan satu observasi `NANOSLEEP` dan menampilkan `Single timestamp (ns)` serta satu `B` tanpa deretan `?`. Exit 0 dan konfigurasi `stty` pulih. Bukti: `build/qnx-validation/single-timestamp/driver.log`. |
| Timeline terpaginasikan | Tampilan awal mengikuti rentang halaman aktif; `w` kembali ke rentang seluruh capture. CTest macOS lulus 5/5 pada pengujian ulang, termasuk PTY untuk gap, batas halaman, zoom dan seek lintas halaman. Cross-build SDP 8.0: `build/qnx-validation/build-TJBRk7`. Di QNX 8.0.0 dengan `TERM=qansi`, fixture 40 event dalam capture 5,7 detik menampilkan interval `R` dan gap `?` pada halaman awal 310 ms. Pergantian skala dan pemulihan terminal lulus. Bukti: `build/qnx-validation/page-window/driver.log`. |
| Dashboard timeline | CTest macOS lulus 5/5, termasuk PTY 120x30 untuk penggaris relatif, pemilihan event, dan inspector. Cross-build SDP 8.0: `build/qnx-validation/build-Qhnvei`. Di QNX 8.0.0 dengan `TERM=qansi`, blok warna dan inspector diverifikasi pada 120x30, serta simbol monokrom pada 80x24. Kedua mode keluar dengan kode 0 dan memulihkan `stty`. Bukti: `build/qnx-validation/timeline-dashboard/driver.log`. |
| Satu juta event sintetis | Pada Apple M2 arm64, p95 CLI offline per proses: timeline awal 5,97 ms; viewport pada 90% trace tanpa cursor 113,89 ms, dengan cursor 5,68 ms; IPC pada jendela yang sama 5,82 ms. Ulangi dengan `python3 tests/client/benchmark.py build/phase-ui-host/irisctl`. Angka ini bukan latensi input atau render TUI. |
| Golden grid dan performa TUI | CTest macOS lulus 5/5, termasuk golden grid 120x30. Pada guest QNX 8.0.0 x86_64, native IPC dan satu juta event sintetis: render p95 19,24 ms, input p95 45,41 ms, idle 0,24% dari satu vCPU. Semua memenuhi budget VM referensi. [Metode, batasan, dan bukti](runbooks/tui-benchmark.md). |
| Launcher lab | Smoke test QNX 8.0.0 x86_64 membuka dashboard otomatis tanpa recorder, merekam insiden manual, dan memeriksa ID serta SHA-256 yang sama setelah reboot dari disk persisten. Boot snapshot tidak melihat capture sebelumnya. Bukti: `build/qnx-validation/launcher-smoke-final.log`. [Panduan launcher](runbooks/qnx-launcher.md). |
| Seeder launcher | 11 Desember 2026: cross-build langsung QNX SDP 8.0/GCC 12.2.0 (`build/qnx-validation/build-yDLr0B`). Smoke test QNX x86_64 memverifikasi `incident-Demo01` tampil di dashboard dan event bisa di-query, boot ulang tidak menduplikasi demo dan mempertahankan checksum capture manual, serta snapshot hanya menampilkan demo. Bukti: `build/qnx-validation/launcher-seed.log`. Image lab lama perlu disiapkan ulang di direktori terpisah untuk memakai seeder. |
| Ringkasan rekonstruksi | 11 Desember 2026: CTest macOS arm64 5/5; PTY menguji narasi crash, UTC perangkat, offset SAT presisi, dan akses bukti mentah. Cross-build QNX SDP 8.0/GCC 12.2.0 (`build/qnx-validation/build-4BPnja`) dan smoke test launcher QNX x86_64 (`build/qnx-validation/launcher-reconstruction.log`) memverifikasi narasi demo lewat IPC native dan timestamp pemicu pada capture manual. Jam SAT belum diselaraskan dengan jam perangkat. |
| Demo deadline | 11 Desember 2026: trace `incident-Demo02` berasal dari workload terkontrol pada QNX 8.0.0 x86_64/QEMU. Job 1 tepat waktu; job 2 terlambat 21.695.347 ns (record 4332 dan 4367). CTest macOS 5/5 pada rerun; smoke test QNX (`build/qnx-validation/launcher-demos.log`, build SDP 8.0/GCC 12.2.0 `build/qnx-validation/build-XSHPlu`) memverifikasi narasi demo dan dua seed tanpa duplikasi setelah reboot. Demo ini bukan scenario replay. |
| Activity Timeline | 11 Desember 2026: CTest macOS arm64 5/5, termasuk golden grid 120x30, layout ringkas, dan perbedaan gap `!` vs waktu tidak diketahui `?`. Cross-build SDP 8.0/GCC 12.2.0 (`build/qnx-validation/build-cL0dsl`) dan smoke test QNX x86_64 `TERM=qansi` memverifikasi layout lebar, penggaris, legenda dan inspector, serta pemulihan terminal (`build/qnx-validation/launcher-timeline-refresh.log`). Budget performa belum diukur ulang. |
| Navigasi bukti | 11 Desember 2026: CTest macOS arm64 5/5, termasuk membuka manifest, membuka record di luar halaman pertama, dan kembali ke tautan ringkasan yang sama. Cross-build SDP 8.0/GCC 12.2.0 (`build/qnx-validation/build-fJhmZc`), smoke test QNX x86_64 `TERM=qansi` lulus dan membuka `incident-Demo02:4332` langsung dari ringkasan (`build/qnx-validation/launcher-investigate.log`). Harness dapat mengulang query bila IPC timeout di emulator. |
| Backup dan recovery | 11 Desember 2026: CTest macOS arm64 5/5 pada rerun; satu percobaan paralel dengan build sempat gagal pada shutdown recorder lifecycle. Uji backup macOS membuktikan transaksi WAL yang sudah commit masuk backup dan transaksi yang belum commit tidak ikut. Cross-build SDP 8.0/GCC 12.2.0 (`build/qnx-validation/build-vNrnLV`); QNX x86_64 memulihkan backup dan membandingkan JSON insiden dengan IPC live (`build/qnx-validation/launcher-verified.log`). Core host dan QNX menjalankan regresi 31 capture/7.936 event dengan pembaca aktif dan tiga penghentian writer. Uji QNX TUI timeout, disconnect, dan recovery lulus (`build/qnx-validation/tui-ipc-verified.log`). Belum mengukur throughput berkelanjutan atau ketahanan listrik padam. |

Pengujian UI saat disconnect/timeout native masih terbuka; timeout dan disconnect bagi CLI native sudah diuji. Timeline tidak mengisi interval yang tidak tercakup oleh halaman aktif. Bundle berupa direktori capture tersegel; ekspor arsip dan trigger via CLI belum tersedia.

## Verifikasi core dan daemon

Implementasi mencakup parser SAT 2.01, kontrak v1, impor transaksional ke SQLite, rekonstruksi scheduling/IPC dan layanan lokal `iris.analysis`. Satu capture recorder v1 menjadi satu sesi analisis. Penanganan event terlambat dilakukan dalam batch sebelum publikasi. Marker korelasi eksplisit diperlukan untuk mengaitkan pertukaran IPC yang identitas native-nya tidak cukup. [Panduan operasi](runbooks/analysis.md)

| Pengujian | Hasil |
|---|---|
| Build dan regresi | CMake membangun target Linux dan QNX x86_64 dengan SDP yang tercatat di bawah. CTest Linux lulus 4/4, termasuk recorder dan analysis-core. Uji core langsung di macOS arm64 juga lulus dengan AddressSanitizer dan UndefinedBehaviorSanitizer. Log build lokal di `build/qnx-validation/cmake-nT4qTB/build.log`. |
| Fixture native | Guest mendekode 2.111 record dalam profil parser dari fixture platform. Kelima buffer dikenali dan 1.913 event state thread mempunyai timestamp terkalibrasi. Uji ini mendeteksi regresi ketika event BUFFER membuang kalibrasi TIME dari record sebelumnya. |
| Capture crash ke SQLite | Child mati dengan SIGKILL. Insiden `incident-OQBjus` menghasilkan trace 39.837 byte, SHA-256 `190ae60412a3a6afec241ec636f789fac79d8955c69efecf79151605bcaddd3a`, dan 1.724 event ber-timestamp. Scan kedua setelah proses dimulai ulang tetap menghasilkan satu insiden. Pemeriksaan integritas SQLite melaporkan `ok`. |
| Rekonstruksi | Pada capture crash, database memuat 435 interval CPU RUNNING dengan batas sumber, 9 observasi pulse dan 276 observasi IPC dengan korelasi belum lengkap. Uji sintetis memeriksa urutan event terlambat, penggunaan ulang PID/TID, edge dengan korelasi lengkap, ID ambigu, dan interval terbuka di batas gap. |
| Impor dan recovery | Uji core pada host dan guest memeriksa checksum yang salah, symlink, konflik identitas, rollback setelah indeks event duplikat, dan pemulihan setelah penghentian paksa writer di tengah transaksi. |
| IPC native | Klien dengan UID layanan membaca health. UID 65534 mendapat penolakan akses. Ketika daemon dijeda, klien menerima timeout setelah 1,06 detik. Permintaan berikutnya berhasil setelah daemon dilanjutkan. |

Bukti guest lokal tersimpan di `build/qnx-validation/analysis-final-PLnoao/serial.log`. Database v1 menyimpan revisi untuk capture tersegel. Boot ID lintas capture dan penyelarasan clock recorder dengan SAT masih terbuka. [Pengujian core](../tests/analysis/core.cpp)

## Rekonstruksi IPC native — update 1 Desember 2026

Parser native QNX 8.0 memisahkan identitas owner dari peer COMM dan memberi scope pada kunci native. `pid`/`tid` event selalu merujuk proses/thread pemilik; peer disimpan sebagai `peer_pid` dan scope `native_key` dicatat sebagai `native_scope` (`rcvid` untuk SND/REC_MESSAGE, `tid` untuk REPLY/ERROR, `scoid` untuk pulse). `native_key` tidak pernah dijadikan `correlation_id`; IPC tanpa marker eksplisit tetap `incomplete`/`ambiguous`. `PROCTHREAD_NAME` dipetakan ke `THREAD_NAME` dengan `pid,tid` sehingga berbagi instance lifecycle thread. Varian pulse `SPULSE_EXE/DIS/DEA/UN` dikenali; `SPULSE_QUN` sengaja tidak dipetakan karena tidak terdokumentasi pada tabel event SAT 8.0. Owner event sisi RECEIVE tidak dapat dibuktikan dari trace dan dibiarkan kosong, bukan ditebak dari PID peer.

Skema SQLite naik ke v2 dengan kolom nullable `peer_pid` dan `native_scope`. Database v1 dimigrasi melalui `ALTER TABLE` di dalam transaksi tanpa mengubah baris lama, dan `irisctl` tetap membaca database v1 dengan field baru bernilai null. Kontrak `contracts/event.schema.json` dan contoh event pada [development.md](development.md) diperbarui.

| Pengujian | Hasil |
|---|---|
| Unit core | `iris-analysis-test` pada guest memuat fixture COMM native (SEND/RECEIVE/REPLY/ERROR, pulse dua arah, peer≠owner, receive tanpa atribusi) dan uji migrasi v1→v2 pada database berisi data: baris lama utuh dengan kolom baru NULL, tulis pasca-migrasi mengisi `peer_pid`. |
| Decode trace native | `iris-analysis-test <trace.kev>` pada capture `iris-ipc-smoke crash`: 10.201 record, 1.813 event IPC, 1.810 scoped key, 1.810 peer pid, 158 thread name. Histogram: IPC_SEND=565, IPC_RECEIVE=565, IPC_REPLY=507, IPC_ERROR=57, IPC_PULSE=119, PROCESS_CREATE=51, PROCESS_EXIT=5, THREAD_NAME=158, THREAD_CREATE=228. Fixture `platform-smoke.kev`: 2.212 record, IPC_ERROR=6, IPC_PULSE=68. |
| Gate QNX | `lab/qnx/test-comm.exp` PASS (rekonstruksi COMM, marker `marker-1` matched/observed, invariant scoped key) dan `lab/qnx/test-mvp.exp` PASS (capture crash → import → inspeksi window IPC) masing-masing diakhiri `shutdown` normal. `test-comm.exp` dijalankan pada image `guest-BuPpbc`; `test-mvp.exp` pada image `guest-2yVcyz` dengan binary sumber yang sama. |
| Cross-build | `lab/qnx/build-probes.sh` tanpa CMake (driver `q++` langsung, fallback `build/qnx-direct`) membangun seluruh probe; log `build/qnx-validation/build-xdbR39` bebas error, semua ELF x86-64. |

Cara mengulang: `bash lab/qnx/build-probes.sh ~/qnx800/qnxsdp-env.sh`, lalu `QNX_TARGET=<sdk>/target/qnx QNX_HOST=<sdk>/host/linux/x86_64 bash lab/qnx/build-vm.sh <direktori-output>` untuk membangun image, kemudian `expect lab/qnx/test-comm.exp <image>/output <image>/output/disk-qemu` dan perintah yang sama untuk `test-mvp.exp`.

Belum diverifikasi: `tests/client/integration.py` memerlukan binary host yang tidak dapat dibangun di mesin ini (tidak ada compiler host), sehingga suite tersebut belum dijalankan; verifikasi ekuivalen dilakukan melalui `iris-analysis-test` dan gate QNX. Halaman IPC TUI belum diverifikasi manual; jalur data yang dipakai TUI sama dengan `irisctl ipc` yang sudah PASS. Owner pid event COMM sisi receive, korelasi IPC_ERROR, dan pulse tetap tidak dapat dipastikan dari trace karena tidak ada kunci universal, sehingga tetap `incomplete`.

## Verifikasi recorder

CMake berhasil membangun `iris-recorder` untuk Linux dan QNX x86_64. CTest pada Linux lulus 3/3, termasuk lima skenario lifecycle recorder. SHA-256 executable yang dijalankan di guest cocok dengan hasil cross-build, yaitu `e3289bf628e82fecf8e33dbe0607469d7accd6066d4033b920e164ab4efe84ae`. Log build lokal tersimpan di `build/qnx-validation/cmake-CzKXf4/build.log`. [Tes lifecycle](../tests/recorder/lifecycle.py)

| Skenario pada guest QNX | Hasil |
|---|---|
| Kepemilikan SAT | Saat recorder pertama aktif, instance kedua gagal mengambil lock dan keluar dengan kode 1. |
| Trigger manual dan rearm | Dua sinyal dalam satu window menghasilkan satu insiden. Sinyal setelah rearm menghasilkan insiden kedua. Jarak trigger ke permintaan stop masing-masing sekitar 1,01 detik untuk konfigurasi 1 detik. Kedua SHA-256 cocok dengan manifest dan libtraceparser membaca 18 serta 17 buffer. |
| Exit workload | Child yang memanggil exit dengan kode 7 tercatat sebagai exit normal. Child yang mati oleh SIGKILL memicu satu insiden dengan PID, status wait 9, dan sinyal 9. Trace dapat dibaca dan checksum cocok. |
| Disk penuh dan pemulihan | Setelah penulisan pada disk uji gagal dengan ENOSPC, recorder masuk `Degraded`. Workload tetap berjalan dan keluar dengan kode 0. Satu trigger terlewat. Setelah ruang tersedia, recorder kembali `Armed`. Kegagalan sementara saat menulis manifest memicu retry yang berhasil. Manifest mencatat `missed_triggers_total=1` dan SHA-256 cocok dengan trace. |

Transkrip guest lokal tersimpan di `build/qnx-validation/recorder-verified-BBSIXM/serial.log`. Target retensi pra-trigger adalah 30 detik. Durasi aktual bergantung pada laju event dan kapasitas ring. Overhead dan jitter pada hardware produksi serta ketahanan terhadap listrik padam masih perlu diuji. [Panduan pengoperasian recorder](runbooks/recorder.md)

## Hasil pengujian host

Apple Clang 21.0.0 mengompilasi probe secara langsung pada Darwin arm64. Berikut hasil eksekusinya.

| Probe | Hasil |
|---|---|
| Platform | OS Darwin, release 27.2.0, arsitektur arm64 |
| SQLite | Library 3.54.0 berhasil membuat tabel, menulis, dan membaca nilai 42 di database memori |
| ncurses | Dengan PTY dan TERM=xterm, render teks dan pemulihan terminal berhasil |

QEMU emulator x86_64 11.1.3 tersedia. Environment SDP aktif tersedia di container Linux. Image guest dibangun di luar repo dengan mkqnximage. QNX Software Center tersedia. Socket Docker hanya dapat diakses dari terminal pengguna. CMake 3.28.3 pada container Linux berhasil membangun target host dan keenam executable QNX. CTest pada host lulus 2/2 (platform dan SQLite). Log lokal berada di `build/qnx-validation/cmake-KhiWFH/build.log`.

Workload [pipe POSIX](../workloads/baseline/pipe.cpp) berhasil diuji dengan Clang pada Darwin arm64. Lima eksekusi masing-masing memakai 100 iterasi pemanasan dan 10.000 sampel terukur. P99 per eksekusi tercatat 1417, 1166, 834, 709, dan 625 ns. Hasil JSON lokal tersimpan di `build/host-direct/pipe-80e2kpvv.json`. Hasil pengukuran di guest tercatat di bawah.

## Hasil pengujian QNX

Guest menggunakan kernel `procnto-smp-instr`, QEMU 11.1.3 dengan emulasi TCG, dua vCPU, 1024 MiB RAM, console serial, dan jaringan dinonaktifkan. `uname -a` melaporkan QNX 8.0.0, build `2026/10/30-09:10:05EDT`, mesin x86pc dan arsitektur x86_64.

| Pemeriksaan | Bukti penerimaan |
|---|---|
| Runtime | Pada image dengan dependensi ICU, SQLite 3.50.4 berhasil menulis dan membaca kembali nilai 42. IPC send/receive/reply dan ncurses render/restore berhasil. Keempat probe termasuk identitas platform keluar dengan kode 0. Log lokal di `build/qnx-validation/guest-FSXa8B/serial.log`. |
| SAT | Capture asli sebesar 66.553 byte menghasilkan lima event CONTROLBUFFER. Probe libtraceparser dan traceprinter 1.02 membacanya. SHA-256 hasil ekspor cocok dengan nilai yang dihitung dalam guest. [Fixture](../tests/fixtures/qnx-x86_64/platform-smoke.kev) dan [metadata](../tests/fixtures/qnx-x86_64/platform-smoke.json) tersedia untuk pengujian ulang. |
| Overhead | Lima pasangan pengukuran pipe, masing-masing 100 iterasi pemanasan dan 10.000 sampel. Perubahan p99 berurutan −36,5%, −51,1%, +36,5%, +32,8%, dan +28,6%. Median perubahan berpasangan +28,6%. Data per pasangan ada di `build/qnx-validation/guest-kwMfpr/measurements.json`. |

Setiap run tracing berdurasi nominal 4 detik, dengan workload dijalankan saat collector aktif. Traceprinter mendekode 449.841–452.418 event per run (sekitar 112–113 ribu event/detik). Sebanyak 548–551 penanda buffer per run cocok dengan laporan collector, tanpa diskontinuitas sequence yang teramati per CPU. Angka ini mengukur capture di emulator. Budget overhead recorder pada hardware masih memerlukan pengujian terpisah.

## Lingkungan build

Pengguna memberikan perintah untuk membuka host build Docker dari root repo. Image bernama `qnx-host`, volume `qnx-home` dipasang di `/root`, dan repo dipasang di `/workspace`. Log build dari terminal pengguna mengonfirmasi image Linux amd64, skrip `/root/qnx800/qnxsdp-env.sh`, sysroot `/root/qnx800/target/qnx`, dan compiler GCC 12.2.0 dengan target default `gcc_ntox86_64`. QNX Software Center mencatat baseline `com.qnx.qnx800/8.0.0.00141T202311271501L`, GCC `12.2.0.01008T202610011452L`, dan microkernel core `2.8.0.00047T202610300907L`. Daftar versi per paket tersimpan di `build/qnx-validation/cmake-KhiWFH/packages.txt`. Inventaris VM awal tersimpan di `build/qnx-validation/vm-inventory-ZiODBf`.

```sh
docker run --rm --pull=never -it -v qnx-home:/root -v "$PWD":/workspace -w /workspace qnx-host bash
```

Percobaan `build/qnx-validation/build-ee7TQJ` menghasilkan `iris-platform` dan `iris-sqlite-smoke`. Keduanya terverifikasi ELF x86-64 dengan interpreter `/usr/lib/ldqnx-64.so.2`. Kompilasi terminal berhenti pada deklarasi `isatty()`. Konfigurasi build kini mendefinisikan `_QNX_SOURCE` untuk mengekspos fungsi POSIX dan native QNX saat menggunakan C++17.

Build ulang pada log `build/qnx-validation/build-qyLPuN` berhasil untuk kelima probe dan workload baseline. Pemeriksaan independen di workspace mencocokkan keenam SHA-256 dengan log serta memverifikasi setiap ELF x86-64 memakai interpreter `/usr/lib/ldqnx-64.so.2`. Eksekusi probe di guest tercatat pada tabel hasil pengujian QNX.

Skrip [build probe QNX](../lab/qnx/build-probes.sh) menulis log lintas sesi ke volume workspace di `build/qnx-validation/`. Jalankan [panduan validasi platform](runbooks/platform-validation.md) di host build yang memiliki CMake dan SDP 8.0 x86_64. Image pertama berhasil boot tetapi probe SQLite membutuhkan ICU. Skrip image kini menyertakan dependensi ELF secara rekursif, termasuk tiga library ICU 67 yang terverifikasi pada image kedua.

## Keputusan terbuka

- Tentukan lokasi deployment parser untuk produksi. Kompatibilitas libtraceparser sudah diverifikasi pada guest QNX x86_64.
- Pilih hardware akhir, workload benchmark, dan ambang penerimaan real-time bersama pemilik workload.
- Tetapkan kebijakan otorisasi IPC dan retention produksi. Pilihan provider LLM dapat menunggu pengembangan adapter AI.
