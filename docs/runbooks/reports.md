# Laporan insiden offline

`irisctl report` membaca satu snapshot database analisis dan menulis laporan ke stdout tanpa daemon, jaringan, atau AI. Di host gunakan database yang sudah diimpor. Di QNX, laporan juga bisa dibuat langsung dari bundle tersegel:

```sh
irisctl --db analysis.sqlite3 report incident-Ab12Cd > incident.json
irisctl --db analysis.sqlite3 report incident-Ab12Cd --format markdown > incident.md
irisctl --offline /data/iris-state/spool/incident-Ab12Cd report incident-Ab12Cd
```

Ganti `incident-Ab12Cd` dengan ID capture. Untuk perintah yang memakai redireksi, jangan arahkan stdout ke database atau artifact sumber. Operasi laporan tidak mengubah revisi analisis. Revisi, bukti, dan versi aturan yang sama menghasilkan output identik; laporan tidak memasukkan waktu ekspor atau path lokal.

## Aturan versi 1

| Temuan | Klasifikasi dan bukti |
|---|---|
| `abnormal_exit` | Fakta: supervisor mencatat terminasi abnormal di manifest. Sinyal tidak menunjukkan penyebabnya. |
| `ipc_delay` | Inferensi: round trip send, receive, dan reply yang dikorelasikan mencapai setidaknya 5 ms. IPC ambigu atau tidak lengkap tidak dipakai. |
| `ready_delay` | Inferensi: interval READY yang kedua batasnya diketahui mencapai setidaknya 5 ms. Ini belum membuktikan starvation. |
| `deadline_violation` | Fakta: job bertanda `late` atau `open_violation`; job terbuka tidak diberi angka lateness penyelesaian. |
| `deadline_indeterminate` | Tidak diketahui: bukti tidak cukup untuk menyimpulkan hasil deadline. |
| `trace_gap` / `recorder_drop` | Fakta: decoder menandai gap atau manifest mencatat marker drop. Ini bukan hitungan record mentah yang hilang. |

Ambang 5 ms hanya penyaring awal untuk laporan, bukan SLA atau budget real-time. Rules v1 tidak menyatakan deadlock atau priority inversion karena bukti dependensi dan prioritas belum tersedia. Tidak adanya temuan tidak berarti insiden bebas masalah.

## Kontrak keluaran

JSON v1 menyertakan `incident_id`, `artifact_sha256`, `parser_version`, `rules_version`, `analysis_revision`, konteks `capture`, `policy`, `findings`, `finding_counts`, dan `timeline`. Markdown menampilkan data yang sama, termasuk alternatif penjelasan atau batas bukti dan langkah verifikasi. Waktu dan durasi nanodetik ditulis sebagai string desimal agar pembaca JSON tidak kehilangan presisi. Clock SAT dan recorder dilaporkan terpisah.

ID bukti `<incident_id>:<record_index>` merujuk `event_id` pada `irisctl events`; `<incident_id>:manifest#/...` merujuk JSON Pointer pada manifest. Temuan turunan juga menyertakan versi algoritme rekonstruksi. Informasi yang tidak diketahui, seperti actual pre-trigger, dampak, severity, atau hasil replay, tetap `null`, bukan diisi dari tebakan.

Laporan menampilkan hingga 20 temuan per aturan, diurutkan menurut ID aturan lalu ordinal bukti. `finding_counts` tetap menunjukkan total sebelum pembatasan. Timeline menampilkan maksimal 20 sorotan awal, bukan seluruh capture; buka `irisctl events` untuk inspeksi lengkap.
