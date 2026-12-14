# Menjalankan daemon analisis

Pada guest QNX, gunakan direktori data yang sama dengan recorder. Jika recorder dijalankan dengan spool khusus, tambahkan `--spool DIR`. Database default berada di `$IRIS_DATA_DIR/iris.sqlite3`. Opsi `--db FILE` menimpa `IRIS_DB_PATH`.

```sh
cd /data/iris
export PATH=/data/iris:$PATH LD_LIBRARY_PATH=/data/iris/lib:$LD_LIBRARY_PATH
iris-analyzerd --data-dir /data/iris-state &
analysis_pid=$!
iris-analyzerd --health
```

Daemon memeriksa direktori `spool/incident-*` setiap detik. `iris-analyzerd --data-dir /data/iris-state --once` menjalankan satu scan, mencetak jumlah insiden dan mengembalikan kode 1 jika salah satu direktori ditolak. `kill -TERM "$analysis_pid"` menghentikan service. Gunakan UID layanan yang mempunyai akses baca ke spool privat recorder dan akses tulis ke database.

## Memeriksa satu capture

```sh
iris-trace-parser /data/iris-state/spool/incident-Ab12Cd > /data/events.ndjson
```

Ganti contoh ID dengan nama direktori insiden tersegel. Parser memeriksa manifest dan menghitung SHA-256 dari byte yang akan didekode. Setiap baris NDJSON membawa identitas insiden, hash artifact, ordinal callback pada versi profil parser yang tercatat, header native, dan kualitas timestamp. Profil 2 mencakup batas buffer, waktu, drop, lifecycle proses/thread, state scheduling, pesan, reply, pulse, tiga marker korelasi IPC, dan [marker deadline](deadlines.md). Artifact mentah tetap menjadi sumber untuk kelas lain. [Kontrak event](../../contracts/event.schema.json) · [Kontrak manifest](../../contracts/incident.schema.json)

Parser memakai frekuensi dari header SAT dan marker TIME per CPU untuk mengubah cycle menjadi nanodetik. Timestamp ini berada di domain SAT. Penyelarasan dengan clock monotonik supervisor membutuhkan kalibrasi tambahan. Nilai `null` menunjukkan waktu atau boot ID yang belum diketahui. Satu insiden recorder v1 menjadi satu sesi analisis. Identitas instance proses/thread berlaku di dalam sesi dan segmen observasi tersebut. [Timestamp SAT](https://qnx.com/developers/docs/8.0/com.qnx.doc.sat/topic/datainterpretation_Timestamps.html)

## Membaca hasil rekonstruksi

Tabel `events` menyimpan observasi. Tabel `evidence` menyimpan hasil turunan berikut versi algoritme dan referensi record sumber. Query berikut menampilkan interval scheduling beserta dua batas buktinya pada SQLite.

```sql
SELECT d.incident, d.value, start.cpu, start.pid, start.tid,
       start.ts_ns, stop.ts_ns, d.source, d.endpoint, d.algorithm_version
FROM evidence AS d
JOIN events AS start ON start.incident=d.incident AND start.record_index=d.source
LEFT JOIN events AS stop ON stop.incident=d.incident AND stop.record_index=d.endpoint
WHERE d.kind='schedule'
ORDER BY d.incident, start.ts_ns, d.source;
```

Rekonstruksi mengurutkan event yang terlambat di dalam segmen sebelum transaksi dipublikasikan. Ujung interval yang hilang menghasilkan `UNKNOWN`. PID/TID yang muncul lagi setelah exit atau gap memperoleh instance baru. Pulse berdiri sendiri. Untuk request/reply dengan ID korelasi eksplisit, workload dapat mengirim tiga user event SAT nomor 700 (send), 701 (receive), 702 (reply). Word pertama adalah `0x49524953`, word kedua adalah ID transaksi 32-bit yang unik dalam capture. Gunakan ketiga marker untuk transaksi yang sama. Urutan dan ID yang lengkap menghasilkan dua edge. ID berulang menghasilkan `ambiguous`. Record komunikasi native menyimpan key sesuai opcode (rcvid, TID atau scoid). Jika identitas transaksi belum cukup, hasilnya `incomplete`. [Layout event QNX](https://qnx.com/developers/docs/8.0/com.qnx.doc.sat/topic/kercall_table_Events.html)

SQLite memakai WAL, foreign key, satu transaksi per insiden dan batas 65.536 halaman database. Hanya insiden yang berhasil di-commit muncul pada query. Saat restart, daemon memindai ulang spool, memverifikasi ulang sumber dan melewati impor identik. ID yang sama dengan manifest atau checksum berbeda menghasilkan error. Artifact yang ditolak tetap berada di spool untuk inspeksi operator. Jika proses dibunuh saat parser membaca salinan verifikasi, berkas privat `/tmp/iris-parse-*` dapat tertinggal. Saat pemeliharaan, hentikan semua proses parser dan daemon sebelum membersihkan salinan tersebut. [Protokol IPC](../../contracts/ipc.md)

## Backup and restore

Run the backup as the analysis service account or another account with read access to the database and its SQLite sidecars. Use a private destination directory on a filesystem that supports hard links. The destination and any sidecars must not exist.

```sh
irisctl --db /data/iris-state/iris.sqlite3 database backup /data/backups/iris-2026-12-11.sqlite3
irisctl --db /data/backups/iris-2026-12-11.sqlite3 database backup /data/iris-restore/iris.sqlite3
irisctl --db /data/iris-restore/iris.sqlite3 incidents list --json
```

Create both parent directories before running these commands. Backup takes a SQLite snapshot of committed data, including committed transactions still in WAL. The command checks SQLite integrity and foreign keys, syncs the snapshot file, and only then publishes it without replacing an existing path. Restore to a **new path** and compare incident IDs and reports before directing a stopped daemon at the restored database with `--db FILE`. Do not replace a live database or reuse old WAL/SHM files. The snapshot does not contain the original `trace.kev` bundles: back up those sealed bundles separately and preserve their paths if you need the raw evidence. A successful backup does not certify storage behavior under power loss.

## Verifikasi

CTest `analysis-core` memeriksa codec, otorisasi, storage, restart dan rekonstruksi dengan fixture sintetis pada host. Pada image lab QNX, perintah berikut juga mendekode fixture SAT versi 2.01 yang disimpan di repo dan memeriksa timestamp thread pada lima buffer aslinya.

```sh
cd /data/iris
TMPDIR=/data iris-analysis-test platform-smoke.kev
```
