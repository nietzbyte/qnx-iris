# Incident Reconstruction & Inspection System | IRIS

> Real-Time Incident Replay & Analysis for QNX RTOS

| Metadata | Value |
|---|---|
| Version | 0.2.0 — Native TUI development specification |
| Status | Proposed / not yet implemented |
| Target | QNX SDP 8.0, x86_64 QEMU |
| Language | C++17; Python opsional pada host |
| Architecture | QNX-native recorder + analysis daemon + TUI/CLI |

## 1. Tujuan dan ruang lingkup

IRIS merupakan black box untuk embedded software: merekam aktivitas sistem sebelum dan sesudah insiden, menyusun ulang hubungan antar-event, menampilkan timeline, dan menghasilkan hipotesis akar masalah yang dapat diverifikasi.

Prinsip utama: observability tidak boleh mengorbankan determinisme sistem. Tidak ada operasi database, jaringan blocking, atau inferensi AI pada jalur kritis aplikasi real-time. Sistem harus tetap berfungsi apabila recorder atau host analysis tidak tersedia.

### 1.1 Functional requirements

| ID | Requirement | Prioritas | Kriteria penerimaan |
|---|---|---|---|
| FR-01 | Kernel event recording | P0 | Trace native tersimpan, timestamp dan CPU dipertahankan |
| FR-02 | IPC tracing | P0 | Korelasi send/receive/reply yang didukung bukti; unmatched event ditandai |
| FR-03 | Process crash detection | P0 | Terminasi abnormal menghasilkan incident dan bukti pendukung |
| FR-04 | Thread scheduling visualization | P0 | Interval RUNNING, READY, BLOCKED dan UNKNOWN dapat diperiksa |
| FR-05 | Deadline violation detection | P1 | Task dengan kontrak deadline menghasilkan violation terukur |
| FR-06 | Interactive incident timeline | P0 | Zoom, filter PID/TID/CPU, seek, playback dan detail event |
| FR-07 | Controlled failure replay | P1 | Skenario fault yang diizinkan dapat dijalankan kembali di VM terisolasi |
| FR-08 | AI root cause analysis | P2 | Hipotesis dilengkapi event ID, confidence kualitatif dan keterbatasan |
| FR-09 | Automated incident reporting | P1 | Laporan Markdown/JSON dapat diregenerasi dari evidence yang sama |

P0 = MVP; P1 = pengembangan lanjutan; P2 = enhancement. Tidak termasuk instruksi replay CPU bit-exact, pemulihan state arbitrer, sertifikasi keselamatan, atau pengendalian perangkat produksi.

## 2. Technology stack dan deployment

| Layer | Teknologi | Tanggung jawab |
|---|---|---|
| Target OS | QNX SDP 8.0 | Instrumented kernel, native IPC |
| Recorder | C++17 / QCC | Capture, trigger, bounded spool |
| Parser | C++17 / libtraceparser | Dekode native trace |
| Analysis daemon | C++17 | Ingestion, reconstruction, RCA, reporting |
| Database | SQLite C API | Local event store, single writer |
| TUI | C++17 / ncurses | Interactive terminal dashboard |
| Control | QNX native message passing | Local request/reply dan status |
| CLI | C++17 | Headless automation dan offline analysis |
| Optional host | Python 3 + QEMU | Replay orchestration, AI adapter |
| Build/test | CMake, CTest, pytest (host) | Cross-build dan automated tests |

QNX SDP 8.0 mendokumentasikan ncurses dan linking `-lncurses`. Verifikasi library, header, terminfo, SQLite, compiler dan ABI pada instalasi aktual. SQLite dapat dibundel dari amalgamation yang dipin jika library target tidak tersedia. Tidak ada HTTP server, browser, atau runtime JavaScript. Core rules dan report berjalan offline di QNX. Linux host hanya diperlukan untuk development, VM lab dan enhancement opsional. TUI bukan bagian jalur kritis real-time.

## 3. Architecture

```mermaid
flowchart LR
  subgraph QNX[QNX target]
    K[Instrumented kernel] --> T[tracelogger]
    W[Workload and markers] --> K
    W --> S[Crash supervisor]
    S --> R[iris-recorder]
    R --> T
    T --> B[Bounded raw spool]
    B --> A[iris-analyzerd]
    A --> P[Parser and reconstruction]
    P --> D[(SQLite)]
    D --> E[Rules and reports]
    E --> A
    A <-->|Native IPC| U[iris TUI / irisctl]
    U --> F[Incident export bundle]
  end
  subgraph HOST[Optional Linux host]
    F --> H[Python lab and AI adapters]
    H --> L[Isolated QEMU]
    H --> J[Validated result bundle]
  end
  J --> A
```

Recorder tetap berjalan jika TUI ditutup atau daemon gagal. Analysis daemon memproses sealed artifact di luar capture path, pada priority dan quota yang diukur. TUI menggunakan request kecil, paginated, dengan timeout; tidak membaca kernel buffer langsung. Offline mode membuka bundle melalui core yang sama dengan read-only database atau workspace terpisah. Untuk target production yang ketat, deploy recorder-only dan pindahkan analysis ke QNX analysis VM atau host build yang kompatibel. Live preview hanya tersedia bila capture inkremental tervalidasi; ring mode menampilkan health dan artifact terakhir, bukan live event palsu.

## 4. Repository structure

Struktur berikut mencakup komponen yang direncanakan. Lihat [README](../README.md) untuk direktori yang sudah digunakan.

```text
iris/
├── README.md
├── CMakeLists.txt
├── cmake/qnx-x86_64.cmake
├── include/iris/{core,protocol,platform}/
├── src/
│   ├── recorder/
│   ├── supervisor/
│   ├── parser/
│   ├── core/{ingestion,reconstruction,detectors,rca,reporting,storage}/
│   ├── daemon/
│   ├── platform/{qnx,posix}/
│   ├── tui/{screens,widgets,layout,input,viewmodel}/
│   └── cli/
├── contracts/{event.schema.json,incident.schema.json,ipc.md}/
├── config/recorder.json
├── migrations/
├── workloads/{ipc,crash,deadline}/
├── tests/{smoke,unit,integration,tui,fixtures}/
├── lab/{qnx/prebuilt,qemu,scenarios,scripts}/
├── tools/{ai_adapter,replay}/
└── docs/ (development.md, PRD.md, ARCHITECTURE.md, TASKS.md, CONTEXT.md)
```

Build targets: `iris_core`, `iris-recorder`, `iris-analyzerd`, `iris`, `irisctl`, `iris-trace-parser`. Pisahkan platform adapter dari pure C++ domain logic agar unit test dapat dijalankan pada Linux tanpa SDP. Host portability bukan pengganti test QNX.

## 5. QNX target implementation

### 5.1 Kernel tracing

Gunakan System Analysis Toolkit (SAT), instrumented kernel, `tracelogger` dan `TraceEvent()`. `tracelogger` menjadi pemilik pengumpulan buffer native; agent mengontrol sesi melalui adapter dengan satu pemilik trace yang jelas. Jangan mengasumsikan dua collector dapat berjalan bersamaan. Verifikasi konfigurasi image, permission/ability, filter, event layout dan mode tracing terhadap patch SDP yang dipasang.

- Capture profile: scheduler/thread state, process lifecycle, IPC communication, kernel calls yang diperlukan, dan user events.
- Mulai dengan filter minimal dan tambah cakupan berdasarkan pengukuran overhead.
- Pertahankan raw event identifier, CPU, timestamp, sequence/provenance dan parser version.
- Ring capture untuk pre-trigger history; ketika trigger muncul, ambil post-trigger window jika konfigurasi memungkinkan, lalu stop dan ekspor. Dokumentasikan gap selama rearm.
- Untuk live streaming, lakukan spike linear/bounded capture dan uji rotasi/ekspor tanpa membaca buffer kernel secara tidak aman. Jangan menjanjikan continuous live stream sebelum tervalidasi.
- Untuk crash seluruh VM atau power loss, buffer RAM dapat hilang; gunakan persistent spool atau remote export dengan trade-off overhead yang diukur.

### 5.2 Recorder state machine

```mermaid
stateDiagram-v2
  [*] --> Idle
  Idle --> Armed: configure/start
  Armed --> Triggered: crash/deadline/manual
  Triggered --> Finalizing: post-trigger window expires
  Finalizing --> Exporting: artifact sealed
  Exporting --> Armed: ack and rearm
  Exporting --> Degraded: storage/network error
  Degraded --> Exporting: retry available
  Armed --> Idle: stop
```

Implementasi C++17 menggunakan RAII untuk resource, bounded queues untuk telemetry tambahan, dan exporter thread terpisah dengan prioritas yang diukur. Jika antrean penuh, catat drop counter dan gap; jangan memblokir workload. Trigger bersamaan digabungkan ke incident yang sama sesuai policy. Ekspor chunk idempotent dengan checksum, retry terbatas dan quota disk. Jangan mengirim payload IPC atau core dump secara default.

### 5.3 Crash detection

Supervisor untuk workload milik proyek menggunakan `waitpid()` dan status terminasi child. Untuk proses lain, gunakan event lifecycle dan mekanisme observasi QNX yang tervalidasi; lifecycle exit saja tidak membuktikan crash. Korelasikan signal/exit status jika tersedia, PID instance, heartbeat (indikator liveness saja), dan native trace. Core dump opsional dengan akses terbatas. Klasifikasi: abnormal_exit, normal_exit, suspected_hang, target_disconnect, unknown. Hindari crash handler kompleks dan operasi non-async-signal-safe dalam signal handler.

### 5.4 IPC reconstruction

Observasi native `MsgSend*`, `MsgReceive*`, `MsgReply*` dan pulse event sesuai cakupan trace. Normalizer mempertahankan identifier yang memang tersedia (misalnya channel/connection/receive ID jika direkam). Jika tidak cukup, tambahkan explicit correlation ID melalui user markers pada test workload. Jangan memasangkan event hanya karena timestamp berdekatan. Tandai status matched, ambiguous, incomplete, timeout atau error. Pulse tidak membutuhkan reply seperti synchronous message.

### 5.5 Deadline detection

Kontrak task eksplisit: task_id, job_id, release timestamp, relative deadline, completion marker; period dan criticality opsional. Deadline tidak dapat disimpulkan hanya dari scheduling event.

`absolute_deadline_ns = release_ns + relative_deadline_ns`

`lateness_ns = max(0, completion_ns - absolute_deadline_ns)`

Gunakan clock domain monotonik yang sama, bukan wall clock. Jika job belum selesai dan observasi melewati deadline tanpa gap, hasilkan open violation. Bila bukti tidak lengkap, tandai indeterminate. Deduplicate dengan `(session_id, task_id, job_id)`.

### 5.6 Proposed configuration

```json
{
  "capture_mode": "ring",
  "pre_trigger_seconds_target": 30,
  "post_trigger_seconds": 5,
  "spool_limit_mib": 256,
  "export_batch_events": 1000,
  "capture_ipc_payload": false,
  "triggers": ["abnormal_exit", "deadline_violation", "manual"]
}
```

Durasi ring adalah target, bukan jaminan: kapasitas ditentukan event rate dan buffer yang tersedia. Konfigurasi ini merupakan kontrak aplikasi IRIS, bukan opsi CLI native QNX.

## 6. Data contracts dan storage

### 6.1 Normalized event example

```json
{
  "schema_version": 1,
  "event_id": "session-001:42",
  "session_id": "session-001",
  "boot_id": "boot-001",
  "seq": 42,
  "ts_ns": "1250012000",
  "clock_domain": "target-monotonic",
  "cpu": 0,
  "pid": 1234,
  "tid": 2,
  "process_instance_id": "proc-001",
  "thread_instance_id": "thread-002",
  "type": "IPC_SEND",
  "correlation_id": null,
  "payload": {"connection_id": 7, "native_key": 500, "native_scope": "rcvid", "peer_pid": 200},
  "source": {"artifact_id": "trace-001", "record_index": 42},
  "quality": "observed"
}
```

Timestamp nanosecond dikirim sebagai string desimal untuk menghindari kehilangan presisi pada konsumen JSON. Konversi native tick/cycle dilakukan berdasarkan metadata trace dan clock calibration; jangan menganggap raw tick adalah nanosecond. Gunakan offset relatif viewport sebelum mengonversi ke Number pada UI. PID/TID dapat digunakan ulang sehingga instance lifecycle wajib dipertahankan. Nullable field berarti tidak diketahui, bukan nol.

Untuk event COMM native QNX, `pid`/`tid` selalu merujuk proses/thread pemilik event (bukan peer). Peer disimpan terpisah sebagai `peer_pid` pada payload event, dan `native_key` tidak pernah dipakai sebagai `correlation_id`: word pertama event COMM berlaku sebagai `rcvid` untuk SMSG/RMSG, `tid` untuk REPLY/ERROR, dan `scoid` untuk pulse — cakupan (`native_scope`) berbeda per opcode sehingga tidak bisa dikorelasikan langsung. Event IPC tanpa korelasi eksplisit ditandai `incomplete`/`ambiguous`, bukan dipasangkan hanya karena key atau timestamp yang berdekatan.

Event types: PROCESS_CREATE, PROCESS_EXIT, THREAD_STATE, IPC_SEND, IPC_RECEIVE, IPC_REPLY, IPC_PULSE, TASK_RELEASE, TASK_COMPLETE, DEADLINE_MISS, CRASH, TRACE_GAP, USER_MARKER. Event derived harus merujuk event sumber dan algorithm version.

### 6.2 SQLite baseline migration

```sql
PRAGMA foreign_keys = ON;
PRAGMA journal_mode = WAL;
CREATE TABLE sessions (
  id TEXT PRIMARY KEY, boot_id TEXT NOT NULL,
  target_id TEXT NOT NULL, status TEXT NOT NULL,
  metadata_json TEXT NOT NULL
);
CREATE TABLE artifacts (
  id TEXT PRIMARY KEY, session_id TEXT NOT NULL REFERENCES sessions(id),
  sha256 TEXT NOT NULL, path TEXT NOT NULL, size_bytes INTEGER NOT NULL,
  UNIQUE(session_id, sha256)
);
CREATE TABLE events (
  id TEXT PRIMARY KEY, session_id TEXT NOT NULL REFERENCES sessions(id),
  seq INTEGER NOT NULL, ts_ns INTEGER NOT NULL, cpu INTEGER,
  pid INTEGER, tid INTEGER, process_instance_id TEXT,
  thread_instance_id TEXT, type TEXT NOT NULL, correlation_id TEXT,
  payload_json TEXT NOT NULL, source_json TEXT NOT NULL, quality TEXT NOT NULL,
  UNIQUE(session_id, seq)
);
CREATE INDEX idx_events_time ON events(session_id, ts_ns, seq);
CREATE INDEX idx_events_thread ON events(session_id, thread_instance_id, ts_ns);
CREATE INDEX idx_events_type ON events(session_id, type, ts_ns);
CREATE TABLE incidents (
  id TEXT PRIMARY KEY, session_id TEXT NOT NULL REFERENCES sessions(id),
  trigger_event_id TEXT REFERENCES events(id),
  start_ns INTEGER NOT NULL, end_ns INTEGER, status TEXT NOT NULL,
  severity TEXT NOT NULL, summary TEXT, quality TEXT NOT NULL
);
CREATE TABLE findings (
  id TEXT PRIMARY KEY, incident_id TEXT NOT NULL REFERENCES incidents(id),
  rule_id TEXT NOT NULL, algorithm_version TEXT NOT NULL,
  confidence TEXT NOT NULL, evidence_json TEXT NOT NULL, detail_json TEXT NOT NULL
);
CREATE TABLE replay_runs (
  id TEXT PRIMARY KEY, incident_id TEXT NOT NULL REFERENCES incidents(id),
  scenario_hash TEXT NOT NULL, status TEXT NOT NULL, result_json TEXT
);
```

Gunakan single writer, batch transaction, bounded ingestion queue, busy timeout, migration dan checkpoint policy. Aktifkan foreign keys per connection. Raw `.kev` dan manifest disimpan di filesystem dengan atomic rename setelah validasi checksum; SQLite menyimpan referensinya. Recovery startup merekonsiliasi orphan artifact dan incomplete ingestion. Retention menghapus artifact hanya setelah incident reference dan kebijakan audit diperiksa.

## 7. Native IPC dan application services

Gunakan QNX `name_attach()` / `name_open()` untuk discovery lokal dan `MsgSend()` / `MsgReceive()` / `MsgReply()` untuk request/reply. Nama service rancangan: `iris.analysis` dan `iris.recorder`. Verifikasi namespace, permission dan lifecycle pada image aktual. Tidak menggunakan Qnet atau transport remote sebagai prasyarat. Recorder control handler terpisah dari capture path.

| Opcode | Request | Response |
|---|---|---|
| 0x01 | GET_HEALTH | State, spool, drop count, revision |
| 0x02 | LIST_SESSIONS | Paginated sessions |
| 0x03 | LIST_INCIDENTS | Paginated incidents |
| 0x04 | GET_INCIDENT | Detail dan evidence IDs |
| 0x05 | GET_TIMELINE | Bounded viewport dan gaps |
| 0x06 | GET_EVENTS | Cursor pagination |
| 0x07 | GET_FINDINGS | RCA findings |
| 0x08 | START_ANALYSIS | Job ID |
| 0x09 | GET_JOB | Job state |
| 0x0A | EXPORT_REPORT | Job ID / artifact reference |
| 0x0B | IMPORT_BUNDLE | Job ID |
| 0x0C | MARK_TRIGGER | Ack; operator only |

Wire contract v1: fixed-width fields version, opcode, request_id, payload_length; explicit byte order, no raw C++ object/pointer serialization. Payload JSON UTF-8 bounded to 64 KiB per request/reply initially; artifact transfer via validated local spool/bundle, bukan giant IPC messages. Validate actual received message length, version, opcode, identity and permissions. Define error codes INVALID, DENIED, BUSY, NOT_FOUND, TIMEOUT, UNSUPPORTED. Never reply with uninitialized data. Handle disconnect/pulse separately. Use `TimerTimeout()` with applicable send/reply states and a bounded client worker; UI must never wait indefinitely for service. Verify timeout/priority inheritance semantics on QNX; do not perform DB work in a high-priority IPC handler. Long jobs queued with durable state; reply immediately with job ID. Poll status at bounded rate; no push required for MVP.

Upload/import idempotency berdasarkan session + SHA-256; event ID conflict detection; cursor `(ts_ns, seq)` dengan snapshot watermark. Daemon restart menandai interrupted jobs dan tidak otomatis mengulang fault injection. CLI and TUI share typed service interface; offline adapter uses same core. No arbitrary command execution. Replay runs only through isolated host workflow.

## 8. Reconstruction engine

1. Validasi manifest, parser version, native format dan timestamp calibration.
2. Parse native artifact dengan `libtraceparser` di platform yang telah diuji mendukungnya; ekspor NDJSON melalui adapter. Gunakan `traceprinter` sebagai alat inspeksi, bukan kontrak parsing utama.
3. Normalisasi event, deduplicate, rekonstruksi process/thread instance dan simpan provenance.
4. Urutkan per clock domain, CPU dan sequence yang tersedia; timestamp lintas CPU bukan bukti kausalitas absolut. Gunakan causal edge bila tersedia, simpan ambiguity.
5. Bangun scheduling intervals dari state transition; tutup interval pada boundary yang diketahui. Gunakan UNKNOWN untuk missing start/stop atau trace gap.
6. Bangun IPC graph dan task job timeline; hitung latency hanya dari pasangan yang valid.
7. Deteksi incident, ambil evidence window, evaluasi rule, simpan findings dan quality summary.

Metrics: CPU busy time dari interval valid, ready-to-run latency, IPC latency, blocked duration, deadline lateness dan capture completeness. Tidak mengisi gap dengan asumsi idle. Late event memicu recomputation window dan menaikkan analysis revision.

## 9. Native terminal UI

### 9.1 Screens and layout

```text
+ IRIS | QNX 8.0 | ARMED | session: 001 | drops: 0 -----------------+
| 1 Overview  2 Incidents  3 Timeline  4 IPC  5 RCA  6 Replay      |
+----------------------+------------------------------------------+
| INCIDENTS            | TIMELINE       0ms    10ms   20ms   30ms |
| > INC-001  CRASH     | CPU0           RRRR...RRR....RR...X      |
|   INC-002  DEADLINE  | PID42/TID1     ..RRBBBBBRRRR......       |
|                      | PID77/TID2     RRRRQQQQRR....????       |
|                      |                 ^ selected event         |
+----------------------+------------------------------------------+
| EVENT: IPC_SEND | PID 42 | TID 1 | artifact: trace-001 #42       |
| R=running Q=ready B=blocked .=idle/other (known) ?=unknown X=exit |
+-----------------------------------------------------------------+
| Tab focus | arrows move | +/- zoom | Space play | / filter | q  |
+-----------------------------------------------------------------+
```

Mockup konseptual; `.` hanya untuk state lain yang diketahui, tidak untuk data gap. Screens: Overview (health, rates, drops), Incidents (severity, trigger, quality), Timeline (CPU/thread lanes, deadline marker, selected evidence), IPC (send/receive/reply table, latency, unmatched), RCA (hypotheses and evidence), Replay (historical playback dan imported lab comparison), Report (preview/export). CPU lanes menampilkan thread occupancy; thread lanes menampilkan state, bukan mencampur keduanya. Pada bucket berisi banyak state, gunakan `*` dan drill-down, bukan memilih state arbitrer. Tanda gap mengalahkan rendering state bila coverage tidak diketahui.

### 9.2 Navigation

| Key | Action |
|---|---|
| 1–7 | Switch screen (7 = Report) |
| Tab / Shift+Tab | Focus next/previous pane |
| Arrow / PageUp / PageDown | Move cursor / scroll |
| Enter | Evidence details |
| + / - | Zoom around cursor |
| [ / ] | Seek previous/next event |
| Space | Pause/resume historical playback |
| < / > | Playback speed |
| / | Filter PID/TID/CPU/type |
| g / G | First/last event |
| e | Export report (confirmation) |
| ? / q | Help / quit |

### 9.3 Rendering and concurrency

- RAII terminal session: `initscr`, `cbreak`, `noecho`, `keypad`, `endwin`; restore terminal on normal exit and handled errors. Signal handlers only set a flag or notify safely; no curses calls in handlers. Handle SIGWINCH/KEY_RESIZE by rebuilding layout in UI thread.
- One UI thread owns all curses calls; background worker handles IPC with bounded queue, cancellation and stale-request generation IDs. Immutable view snapshots; no blocking DB/IPC on render loop.
- `wnoutrefresh` + `doupdate` for batched rendering; event-driven redraw, capped at 10 Hz for background updates and up to 20 Hz after keyboard input. Idle polling is reduced. Use monotonic playback clock; skipped frames do not skip event data. Pause on disconnect and show stale state.
- Timeline maps integer nanosecond offsets to terminal columns, keeps selected event ID stable, uses bounded aggregation and zoom. Never convert absolute nanoseconds to floating point before subtraction. Detail queries paginated.
- Target 120x30 preferred, 80x24 compact single-pane fallback; below minimum show resize prompt. ASCII baseline, optional Unicode only after locale/terminal verification. Color is supplemental; support monochrome. Sanitize control characters from logs and reports, including escape sequences.
- Test QNX console, SSH PTY and serial terminal when available; validate `TERM` and terminfo (QNX default commonly qansi-m). No mouse requirement. Non-interactive sessions use `irisctl` rather than curses.

### 9.4 CLI contract

```sh
iris                         # Live local dashboard
iris --offline incident.iris  # Open exported bundle
irisctl status --json
irisctl incidents list --json
irisctl capture trigger --reason manual
irisctl report INC-001 --format markdown --output report.md
irisctl bundle export INC-001 --output incident.iris
irisctl bundle import result.iris
```

These are planned interfaces. CLI returns stable exit codes (0 success, 2 usage, 3 unavailable, 4 denied, 5 failed); diagnostics stderr, machine-readable data stdout. Bundle format: versioned manifest, checksummed files and size limits; reject unsafe paths, symlinks and oversized members.

## 10. Controlled failure replay

Tiga level: (1) timeline playback: visualisasi event yang sudah direkam; (2) scenario replay: menjalankan workload dan input/fault yang diketahui pada VM; (3) deterministic execution replay: di luar scope karena trace kernel saja tidak merekam semua state, interrupt, input, dan nondeterminism.

Scenario manifest memuat image/build hash, CPU/RAM config, workload version, seed, input yang diizinkan, fault kind, trigger condition, timeout, expected observation. Host orchestrator menerima exported scenario manifest; hasil dikembalikan sebagai validated result bundle. TUI tidak meluncurkan VM pada target QNX. Orchestrator memilih command dari allowlist, tidak menerima arbitrary shell command. Gunakan disposable VM/disk overlay, jaringan terisolasi, resource quota, timeout, dan cleanup. Baseline tanpa fault dilakukan sebelum fault run. Bandingkan causal signature dan metric dalam toleransi; timestamp absolut atau PID tidak harus sama. Laporkan reproduced, partially_reproduced, not_reproduced atau inconclusive.

| Scenario | Fault lab | Expected evidence |
|---|---|---|
| crash-basic | Child test process abort | Abnormal exit + trace context |
| ipc-delay | Test server menunda reply | Client blocked + IPC latency naik |
| deadline-miss | Synthetic task melewati deadline | Job marker + positive lateness |
| cpu-contention | Controlled competing workload | READY delay meningkat |
| trace-loss | Export/spool diputus di lab | Gap/drop counter, tanpa false certainty |

## 11. AI-powered RCA

Rules-first, AI-assisted. MVP tidak memerlukan LLM. Rule engine menghasilkan kandidat berdasarkan event yang dapat diperiksa: abnormal termination, delayed IPC response, ready starvation, candidate priority inversion (wajib bukti dependency dan priority), deadline violation, capture loss. Deadlock membutuhkan cycle dependency yang relevan; blocked state saja tidak cukup.

LLM adapter opsional di host melalui incident bundle menerima evidence terpilih yang sudah disanitasi, bukan keseluruhan dump. Default offline/rule-only; model/provider belum dipilih. Output terstruktur: hypothesis, evidence_event_ids, counter_evidence_ids, confidence (low/medium/high), missing_data, verification_steps. Confidence merupakan penilaian kualitatif, bukan probabilitas terkalibrasi. Validasi setiap ID terhadap dataset dan tolak claim tanpa evidence. Treat log text as untrusted data, bukan instruksi. AI tidak boleh menjalankan command, mengubah konfigurasi target atau menyatakan diagnosis pasti secara otomatis.

## 12. Automated incident report

Laporan memuat ID, target/build, capture range, trigger, severity, ring retention aktual, timeline utama, impact teramati, findings dan evidence IDs, kemungkinan alternatif, data gap, replay result, rekomendasi verifikasi, checksum artifact dan versi parser/rules/model. Bedakan observed fact, inference dan unknown. JSON untuk integrasi; Markdown untuk engineer. Render deterministik dari analysis revision; simpan model output apabila dipakai.

## 13. Development environment

### 13.1 QNX and QEMU prerequisites

- Install QNX SDP 8.0 dengan lisensi yang sesuai dan target package x86_64; catat exact patch/build.
- Source environment script dari instalasi SDP, verifikasi `QNX_HOST`, `QNX_TARGET`, `qcc` dan `q++`.
- Buat QNX image melalui QNX Toolkit atau `mkqnximage`; aktifkan instrumented kernel, SAT utilities, dan transport deployment sesuai dokumentasi versi terpasang.
- Boot QEMU dan verifikasi target shell, workload execution, network/SSH jika dikonfigurasi, trace capture dan parser compatibility.

```bash
# Host: setelah environment SDP diaktifkan
qcc -V
mkqnximage --help
# Contoh tipe/arsitektur yang didukung; opsi tambahan bergantung image setup
mkqnximage --type=qemu --arch=x86_64
```

Jangan menyalin image, SDK atau license key ke repository. Gunakan script launch yang dihasilkan/didukung image tooling. QEMU dipakai untuk functional tests, bukan bukti hard-real-time pada hardware.

### 13.2 Build/run commands (planned interface)

```bash
# Linux host, after sourcing SDP environment
cmake -S . -B build/qnx -DCMAKE_TOOLCHAIN_FILE=cmake/qnx-x86_64.cmake
cmake --build build/qnx
# Portable core tests on host
cmake -S . -B build/host -DIRIS_PLATFORM=posix -DIRIS_BUILD_TESTS=ON
cmake --build build/host
ctest --test-dir build/host --output-on-failure
```

Toolchain must use SDP qcc/q++ and target sysroot; C++17, link ncurses only to TUI, SQLite to analysis core, traceparser to parser adapter. Do not resolve host libraries in cross-build. Deploy binaries, required runtime libraries, terminfo, config and writable persistent data directory into QNX image. Example target shell (paths are proposed):

```sh
iris-recorder --config /etc/iris/recorder.json &
iris-analyzerd --data-dir /var/iris &
irisctl status
iris
```

Production launch through image startup/service supervision, separate identities, permissions and restart policy; recorder starts before analyzer. Optional Python host tooling uses a pinned virtualenv for QEMU orchestration/AI only. No Python dependency on QNX. Configure IRIS_DATA_DIR, IRIS_DB_PATH, capture quota, IPC timeout; no remote endpoint required. Commands become executable after scaffold is implemented.

## 14. Testing dan performance budgets

| Test layer | Fokus |
|---|---|
| Unit | Parser adapter, clock conversion, deadline, PID reuse, rule engine |
| Contract | JSON schema, IPC protocol validation, C++ codecs, backward compatibility |
| Integration | Spool retry, corrupt artifact, SQLite recovery, IPC reconnect |
| QEMU E2E | Capture → fault → incident → timeline → report → replay |
| Stress | Saturation, full disk, target restart, out-of-order events, queue overflow |
| Security | IPC permissions, path traversal, oversized bundle, replay isolation, log injection |
| Hardware | Instrumentation overhead, jitter, worst-case latency, sustained load |

Target awal (bukan benchmark terukur): 10k normalized events/s ingest analysis VM; Timeline query p95 < 500 ms untuk viewport teragregasi pada dataset 1 juta event; notifikasi incident p95 < 2 s setelah event tersedia bagi analysis daemon; nol silent data loss. Target overhead recorder CPU tambahan <= 5 percentage points dan kenaikan p99 latency workload <= 5% pada hardware benchmark yang disepakati. Ukur event rate, bytes/event, baseline tanpa tracing, CPU, RAM, p50/p95/p99/max latency dan drop rate. Deadline acceptance produk tetap mengikuti kontrak workload, bukan p99 saja. Jika budget gagal, kurangi filter atau sampling yang sah, catat coverage loss dan hentikan deployment produksi.

Tambahan TUI tests: golden logical cell grid (bukan ANSI byte snapshot), PTY input/resize/quit, monochrome, disconnect, timeout, 1 juta event, terminal restoration. Budget awal: render p95 < 50 ms pada 120x30, input response p95 < 100 ms tanpa IPC blocking, idle CPU < 2% pada VM referensi; semua perlu diukur. Validasi platform mencakup cross-build serta smoke test ncurses, SQLite, dan IPC native. Jika analysis load mengganggu workload, gunakan recorder-only deployment.

## 15. Security and operational reliability

Default local-only native IPC; enforce OS identity and service permissions, viewer/operator/admin authorization, audit untuk capture/replay/export. Remote access hanya melalui SSH yang dikonfigurasi administrator; tidak ada network listener aplikasi. Pisahkan target identity dari operator. Validasi artifact path dan ukuran, quarantine malformed files, jangan parse file tidak tepercaya dengan privilege tinggi. Least privilege untuk agent; tracing permission ditinjau sesuai QNX security policy. Enkripsi storage bila data sensitif, redaction payload dan secrets, retention configurable. Tidak ada production fault injection. Recorder health: heartbeat, dropped events, spool usage, exporter retry, trace state, last successful export. Backup SQLite melalui mekanisme consistent backup, bukan menyalin DB aktif tanpa WAL handling.

## 16. Roadmap

Estimasi untuk satu engineer full-time; bergantung SDK, familiarity QNX dan hasil spike. Bukan komitmen jadwal.

| Lingkup pekerjaan | Estimasi | Deliverables / exit gate |
|---|---|---|
| Validasi platform | Minggu 1 | QEMU boot, native trace fixture, parser proof, overhead baseline |
| Recorder | Minggu 2–3 | Capture, manifest, bounded spool, crash trigger, gap metadata |
| Analysis core | Minggu 4–5 | Normalizer, SQLite, ingestion, IPC/scheduling reconstruction, native protocol |
| TUI/CLI | Minggu 6–7 | ncurses timeline, incident list, evidence inspector, playback, offline CLI |
| Detection/report | Minggu 8 | Deadline markers, rules RCA, automated report |
| Scenario replay | Minggu 9–10 | Isolated orchestrator, scenario catalog, comparison |
| AI/hardening | Minggu 11–12 | Optional LLM adapter, stress/security tests, release candidate |

### MVP definition of done

- [ ] QNX target bootable dengan instrumented kernel dan native fixture.
- [ ] Crash workload menghasilkan incident dengan artifact yang dapat diverifikasi.
- [ ] IPC dan scheduling timeline menampilkan event, gap, dan provenance.
- [ ] Import idempotent; TUI dapat mencari, zoom, filter dan playback.
- [ ] End-to-end test repeatable; measured overhead dan limitations terdokumentasi.
- [ ] Tidak ada silent data loss atau deployment secret di repo.

## 17. Risks and architectural decisions

| Risk | Mitigation |
|---|---|
| Native parser tidak tersedia di Linux host | Uji kompatibilitas saat validasi platform, lalu jalankan parser di QNX analysis VM/target yang kompatibel, bukan pada jalur kritis |
| Buffer overwrite / power loss | Bounded retention, durable spool, gap metadata, remote export trade-off |
| Tracing mengganggu RT behavior | Filter minimal, measured overhead, disable policy |
| IPC identifier tidak lengkap | Explicit marker, ambiguity flag, jangan infer secara paksa |
| Clock drift / cross-CPU ordering | Calibration, clock domain, causal edges |
| SQLite writer bottleneck | Batch, WAL, indexes, single writer, benchmark |
| QEMU timing tidak representatif | Validasi hardware sebelum klaim real-time |
| AI hallucination | Evidence validation, rules-first, human review |

ADR awal: gunakan native SAT daripada menulis ulang kernel collector; simpan raw immutable evidence; pisahkan recorder, analysis daemon dan TUI; gunakan native IPC dan SQLite single-writer; scenario replay bukan deterministic CPU replay; AI opsional. Keputusan yang belum ditetapkan: target hardware final, exact SDP patch, IPC authorization policy, retention produksi, LLM provider, performance acceptance workload.

## 18. Official references

- [QNX SDP 8.0 — Capturing Trace Data](https://qnx.com/developers/docs/8.0/com.qnx.doc.sat/topic/datacapture.html)
- [QNX — tracelogger](https://qnx.com/developers/docs/8.0/com.qnx.doc.neutrino.utilities/topic/t/tracelogger.html)
- [QNX — TraceEvent()](https://qnx.com/developers/docs/8.0/com.qnx.doc.neutrino.lib_ref/topic/t/traceevent.html)
- [QNX — SAT components / libtraceparser](https://www.qnx.com/developers/docs/8.0/com.qnx.doc.sat/topic/introduction_Components.html)
- [QNX — TraceEvent operating modes](https://qnx.com/developers/docs/8.0/com.qnx.doc.sat/topic/datacapture_Modes_TraceEvent.html)
- [QNX — mkqnximage](https://qnx.com/developers/docs/8.0/com.qnx.doc.neutrino.utilities/topic/m/mkqnximage.html)
- [QNX — installation and target options](https://www.qnx.com/developers/docs/8.0/com.qnx.doc.qnxsdp.quickstart/topic/install_host.html)

- [QNX — ncurses](https://qnx.com/developers/docs/8.0/com.qnx.doc.neutrino.lib_ref/topic/n/ncurses.html)
- [QNX — Terminal support](https://qnx.com/developers/docs/8.0/com.qnx.doc.neutrino.user_guide/topic/cmdline_TerminalSupport.html)

## 19. Implementation status

Hasil build dan pengujian yang sudah dilakukan tercatat di [progres pengembangan](CONTEXT.md). Protokol IPC, schema, dan anggaran performa masih perlu divalidasi pada target QNX.
