# Protokol lokal iris.analysis v1

Service lokal QNX menyediakan operasi baca. Hanya klien dengan effective UID yang sama dengan daemon dapat membaca hasil. Server memperoleh UID dari kernel melalui `ConnectClientInfo`. Worker spool memperbarui snapshot health setelah scan. Query lain memakai koneksi SQLite read-only terpisah dan hanya melihat hasil impor yang sudah di-commit.

| Offset byte | Panjang | Isi |
|---|---|---|
| 0 | 2 | ASCII `IR` |
| 2 | 2 | Versi, nilai 1 |
| 4 | 2 | Opcode |
| 6 | 2 | Flags, nilai 0 |
| 8 | 4 | Request ID milik klien |
| 12 | 4 | Jumlah byte payload, maksimum 65.536 |
| 16 | sesuai panjang | Objek JSON UTF-8 |

Semua integer memakai big-endian. Request health berisi objek kosong `{}`. Reply mengulang opcode dan request ID. Status sukses dari `MsgReply` adalah panjang frame reply aktual. Snapshot awal memuat `state=starting`. Setelah scan sukses, contoh JSON adalah `{"schema_version":1,"incidents":1,"state":"ready"}`. State `degraded` menunjukkan kegagalan saat scan atau impor.

| Opcode | Operasi | Parameter JSON |
|---|---|---|
| 1 | Health | `{}` |
| 3 | Daftar insiden | `after_id`, `limit` |
| 4 | Detail insiden | `incident` |
| 5 | Timeline | Parameter event; state, gap, dan batas interval yang tersedia |
| 6 | Event | `incident`, `from`, `to`, `pid`, `tid`, `cpu`, `type`, `after_ts`, `after_seq`, `limit` |
| 13 | IPC | Parameter event; status korelasi dan latency hanya untuk edge yang cocok |
| 14 | Rekonstruksi | `incident`; laporan ringkas dengan maksimal dua contoh per aturan dan 20 sorotan kronologi |

Opcode 6 juga menerima `record_index` (integer nonnegatif) bersama `incident` untuk membuka satu rekaman sumber yang tepat, termasuk rekaman tanpa timestamp. Jangan gabungkan dengan filter atau cursor; respons memakai format halaman yang sama dengan maksimal satu baris.

Selain `incident` pada query satu insiden, parameter bersifat opsional. `from` dan `to` inklusif, dalam nanodetik pada domain SAT. Halaman berisi `rows` dan `next`; salin field dalam `next` ke request yang sama atau berhenti jika `null`. `limit` menerima 1 sampai 64 (default 32). Event memakai keyset `(ts_ns, record_index)`; `after_ts: -1` hanya menandai cursor untuk event bertimestamp `null`. Insiden tersegel tidak berubah setelah diimpor sehingga halamannya stabil. Daftar insiden adalah daftar yang terus bertambah, bukan snapshot lintas request; ulangi dari awal untuk melihat ID baru yang terurut sebelum cursor.

Error dikirim melalui `MsgError`: `ENOTSUP` untuk versi atau opcode yang belum didukung, `EACCES` untuk penolakan akses, `EINVAL` untuk header atau parameter tidak valid, `EMSGSIZE` untuk panjang yang salah, `ENOENT` untuk ID insiden yang tidak ada, `EBUSY` saat database sibuk, dan `ETIMEDOUT` saat query melampaui budget waktu. Klien memasang timeout kernel satu detik untuk send/reply. Operasi job dan kontrol recorder masih rencana.
