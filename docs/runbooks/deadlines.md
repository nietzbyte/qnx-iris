# Marker deadline pada QNX SAT

Gunakan satu event `_NTO_TRACE_USER` per marker: **710** untuk `TASK_RELEASE`, **711** untuk `TASK_COMPLETE`. Kode ini terpisah dari marker IPC 700-702. Kirim payload biner dengan [`trace_logb(code, words, sizeof words)`](https://www.qnx.com/developers/docs/8.0/com.qnx.doc.neutrino.lib_ref/topic/t/trace_logb.html); argumen terakhir adalah jumlah **byte**, bukan word. Tidak perlu memulai atau menghentikan SAT dari workload.

## Format IDL1

Payload berisi tepat enam word `uint32_t` (24 byte), dalam urutan word di bawah dan byte order native target SAT (little-endian pada x86_64). Ini bukan string, C struct, atau serialisasi `uint64_t` native.

| Word | Isi |
|---:|---|
| 0 | Magic dan versi: `0x49444c31` (`IDL1` sebagai nilai numerik). |
| 1 | `task_id`, identitas task yang dipilih aplikasi, bukan PID/TID. |
| 2 | `job_id`, identitas satu aktivasi task. Pasangan `(task_id, job_id)` harus unik per sesi dan sama pada kedua marker. Kedua ID mencakup rentang penuh `uint32_t`. |
| 3 | 32 bit rendah `relative_deadline_ns`. |
| 4 | 32 bit tinggi `relative_deadline_ns`. Release menerima `1` sampai `INT64_MAX` ns. Pada completion, **kedua word harus nol** dan field hasil decode bernilai null. |
| 5 | Penutup `0xb6bbb3ce` (komplemen 32-bit magic). Ini membedakan akhir payload dari padding nol. |

Misalnya release task 42, job 1, budget 5 detik memakai word `{0x49444c31, 42, 1, 705032704, 1, 0xb6bbb3ce}`. Waktu release/completion berasal dari timestamp record SAT pada CPU terkait, bukan dari payload atau clock recorder. Bila kalibrasi tidak tersedia, parser tidak membuat timestamp pengganti. Header, ordinal callback dan sumber artifact tetap tersedia. Pada kode 710/711, panjang, magic, penutup, atau budget yang tidak valid menghasilkan `USER_MARKER` tanpa identitas job, bukan release/completion parsial. Magic adalah diskriminator format, bukan autentikasi.

## Membaca temuan

Setelah impor, jalankan `irisctl --db /tmp/deadlines.db events "$mid" --type TASK_RELEASE --json` dengan `mid` berisi ID insiden. Baca `deadline.status`, bukan `quality`: yang pertama adalah kesimpulan tentang job, yang kedua adalah kualitas observasi marker. Satu pasangan `(task_id, job_id)` menghasilkan paling banyak satu temuan per capture. Bila tidak ada release, temuan terpasang pada `TASK_COMPLETE`.

| Status | Bukti yang diperlukan |
|---|---|
| `on_time` / `late` | Release dan completion unik, timestamp terkalibrasi dan berurutan dalam segmen yang sama. `endpoint` menunjuk completion. Selesai tepat pada deadline berarti `on_time`; `lateness_ns` adalah nol atau selisih positif. |
| `open_violation` | Tidak ada completion dan ada observasi terkalibrasi yang **melewati** deadline dalam segmen release. `endpoint` menunjuk observasi tersebut; `lateness_ns` tetap null karena waktu selesai belum diketahui. |
| `indeterminate` | Misalnya capture berakhir terlalu dini, ada gap di antara marker, marker duplikat, timestamp hilang atau deadline absolut melampaui `INT64_MAX`. Jangan menghitungnya sebagai miss. |

Database v3 menyimpan field marker. Migrasi tidak menganalisis ulang capture lama dan impor identik tetap idempoten. Untuk menganalisis ulang trace dengan profil parser 2, impor bundle asli ke database baru.

## Pengujian guest

Jalankan dari root repo dengan Docker `qnx-host`, volume SDP `qnx-home`, QEMU x86_64, Expect dan Python 3. Gunakan direktori image baru di luar repo; snapshot tidak mengubah disk lab persisten.

```sh
export IRIS_LAB_DIR="$(mktemp -d)"
bash lab/qnx/run-iris.sh --prepare
expect lab/qnx/test-deadlines.exp "$IRIS_LAB_DIR/image" "$IRIS_LAB_DIR/image/disk-qemu"
```

Saat recorder `Armed`, [workload](../../workloads/deadline/main.cpp) mengirim dua pasang marker: job 1 selesai langsung dengan budget 5 detik (menguji word tinggi); job 2 tidur 20 ms dengan budget 1 ms. Mode `--invalid-markers` hanya untuk smoke test: mengirim record pendek, magic asing, deadline yang melebihi `INT64_MAX`, serta completion dengan budget bukan nol. Test meminta capture manual dengan `SIGUSR1`, menunggu seal, mengimpor bundle melalui `irisctl`, lalu memeriksa source/endpoint dan selisih timestamp aktual. Ini bukan trigger recorder otomatis ataupun benchmark jitter.
