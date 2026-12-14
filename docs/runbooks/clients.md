# Menginspeksi insiden dengan TUI dan CLI

Pada guest QNX, jalankan daemon dengan UID yang sama dengan klien. Jika memakai image lab, tambahkan `/data/iris` ke `PATH` dan `/data/iris/lib` ke `LD_LIBRARY_PATH`. Gunakan `TERM` yang sesuai dengan terminal dan tersedia di terminfo guest. Console serial image lab telah diuji dengan `TERM=qansi`.

```sh
iris-analyzerd --data-dir /data/iris-state &
irisctl status --json
irisctl incidents list --json
iris
```

From **Start here**, press `Enter` to open the reconstruction directly if there is one recording. With multiple recordings, select one from the list and press `Enter`. The reconstruction explains **What happened**, **Why it happened** (or what the evidence cannot establish), the **Sequence of events**, and **What to investigate**. Use the arrow keys to scroll.

For new captures, the recorder saves the device clock at the first trigger and the summary displays that time in UTC. It is not necessarily the exact crash time. Individual events use elapsed time from the first timed event in the recording, because the SAT clock is not aligned to the recorder's wall clock. Older captures and the demo may not have a wall-clock time.

In the reconstruction, press `Tab` to highlight an evidence link and `Enter` to open the exact source event or original capture manifest. Press `Esc` from the source to return to the same link. `3` opens the technical timeline and `4` opens IPC. `s` returns to the current incident summary, `i` opens the original manifest from the summary, and `2` opens the incident list. Press `Enter` on a technical event for its source evidence.

Untuk capture dengan banyak halaman, timeline mulai dari rentang event pada halaman aktif (`Page window`). `PgUp` / `PgDn` berpindah halaman; `[` / `]` menelusuri event dan juga berpindah halaman saat mencapai batas. Tekan `w` untuk membandingkan dengan rentang seluruh capture. Tampilan penuh tidak memuat event tambahan. `!` menandai gap yang bisa ditempatkan pada penggaris; `?` menandai cakupan yang tidak diketahui, termasuk data yang belum dimuat atau gap tanpa waktu. Keduanya bukan idle. Tidak ada live preview dari ring SAT.

Gunakan `+` / `-` untuk zoom, `g` untuk kembali ke halaman pertama dan skala awal, `/` untuk filter seperti `pid=42 cpu=0`, dan `f` untuk mencari dalam halaman aktif. `Space` memulai atau menjeda playback historis per event, `<` / `>` mengatur kecepatan, `?` membuka bantuan, dan `q` keluar.

Label `Single timestamp (ns)` berarti jendela hanya memuat satu titik waktu. Tanda state pada titik itu adalah observasi, bukan interval yang dapat dipakai untuk menghitung durasi.

Gunakan terminal setidaknya 120 kolom x 30 baris agar `Activity Timeline` menampilkan label cakupan, legenda berwarna, dan `Event Stream` serta `Event Inspector` berdampingan. Kursor grafik dan inspector mengikuti baris terpilih; tekan `Enter` untuk membuka bukti lengkap. Penggaris dan `In view` menampilkan offset dari awal jendela aktif, bukan waktu relatif terhadap crash. Jam SAT absolut tetap tersedia di inspector dan detail event.

Ukuran minimum terminal 64 kolom x 20 baris. Terminal sempit memakai daftar satu kolom; buka bukti event untuk melihat detail yang tersembunyi. Blok timeline memakai warna jika terminfo mendukungnya; gunakan `NO_COLOR=1 iris` untuk memaksa simbol monokrom.

## Pagination dan otomasi

```sh
irisctl incidents show incident-Ab12Cd --json
irisctl events incident-Ab12Cd --limit 16 --json
irisctl ipc incident-Ab12Cd --limit 16 --json
irisctl timeline incident-Ab12Cd --cpu 0 --from 1000000 --to 2000000 --json
```

Ganti ID dan rentang waktu dengan nilai dari daftar serta detail insiden. Untuk halaman selanjutnya, teruskan `next.after_ts` dan `next.after_seq` sebagai `--after-ts` dan `--after-seq` tanpa mengubah filter. Daftar insiden memakai `--after-id`. `next: null` berarti tidak ada halaman berikutnya. Gunakan parser JSON yang menyimpan integer 64-bit secara tepat. Output sukses berupa JSON pada stdout; diagnosis ada di stderr. Exit code: `0` berhasil, `2` argumen tidak valid, `3` layanan tidak tersedia/sibuk/timeout, `4` akses ditolak, `5` operasi gagal.

## Tanpa daemon

```sh
iris --db /data/iris-state/iris.sqlite3
irisctl --db /data/iris-state/iris.sqlite3 incidents list --json
iris --offline /data/iris-state/spool/incident-Ab12Cd
irisctl --db /data/offline.sqlite3 bundle import /data/iris-state/spool/incident-Ab12Cd
```

`--db` membuka database analisis yang sudah ada secara read-only pada QNX atau host, kecuali pada perintah `bundle import`. Gunakan direktori capture tersegel `incident-*` dengan `manifest.json` dan `trace.kev` sebagai bundle v1. `--offline` mengimpor capture ke workspace sementara privat; `bundle import` menyimpan hasil ke database eksplisit dan mengembalikan `imported: false` untuk impor identik. Keduanya memerlukan parser native QNX. Baca database yang sudah diimpor untuk analisis di host. Jangan salin database hidup tanpa menyertakan konsistensi WAL; gunakan database hasil backup konsisten atau hentikan writer terlebih dahulu. Gunakan [`irisctl report`](reports.md) untuk RCA offline dan keluaran Markdown/JSON. Ekspor arsip bundle dan trigger via CLI belum diimplementasikan.
