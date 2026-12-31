# Rencana UI KoyukiPlay

Tujuan: KoyukiPlay bisa dipakai harian tanpa terminal, dengan fitur yang biasa dicari orang di VLC, tetapi tetap ringan dan bergaya Koyuki. Rencana ini melanjutkan PRD §2; batas di PRD §1.3 tetap berlaku (tanpa Qt/Electron, streaming, atau konversi video).

| Memutar video | Belum ada video |
| --- | --- |
| ![Pemutar](ui/player.png) | ![Layar awal](ui/home.png) |

| Playlist | Pengaturan |
| --- | --- |
| ![Playlist](ui/playlist.png) | ![Pengaturan](ui/settings.png) |

**Status:** ketiga tahap sudah dikerjakan. Gambar di atas adalah tangkapan layar aplikasi yang diambil oleh `test_ui` dengan video uji. Perbedaan dari rencana semula dicatat di bagian 8.

## 1. Keputusan desain

| Hal | Keputusan |
| --- | --- |
| Toolkit | Dear ImGui yang sudah ada, digambar di atas video lewat Vulkan |
| Bar bawah dan menu atas | Selama video berputar, masing-masing hanya muncul saat mouse ke tepinya, dan hilang 0,7 detik setelah mouse menjauh. **View > Always show controls** membuatnya selalu terlihat |
| Tidak pernah hilang saat | Dijeda, menunya terbuka, mouse di atas kontrol, atau belum ada gambar |
| Kursor | Muncul saat mouse bergerak di mana pun, hilang setelah 2,5 detik |
| Bahasa antarmuka | Inggris, sama seperti Koyuki Shell |
| Video selesai | Berhenti di gambar terakhir; Play memutar dari awal. Aplikasi tidak menutup sendiri |
| `Esc` | Menutup menu, lalu keluar dari fullscreen. Keluar aplikasi hanya lewat `Q` atau tombol tutup |
| Bilah judul | Tetap milik Windows; versi tanpa bingkai tidak masuk rencana ini |

### Warna

Dasarnya palet Sky dari Koyuki Shell, dengan biru muda logo KoyukiPlay sebagai aksen.

| Peran | Warna | Peran | Warna |
| --- | --- | --- | --- |
| Latar | `#22303f` | Aksen | `#a9cbee` |
| Menu dan panel | `#263746` | Teks di atas aksen | `#22303f` |
| Baris terpilih | `#3f576b` | Teks | `#f4f7fb` |
| Garis tepi | `#465a6e` | Teks redup | `#a0b1c2` |

Tombol utama memakai bentuk logo: tiga sudut bulat dan satu sudut kiri bawah yang lebih tajam.

### Kontrol

| Input | Aksi |
| --- | --- |
| `Space` | Play / pause |
| Klik dua kali / `F` | Fullscreen |
| Klik kanan | Menu yang sama dengan menu atas |
| Scroll / `↑` `↓` | Volume ±5% |
| `M` | Mute |
| `Ctrl+O`, seret file ke jendela | Buka file |
| `F1` | Daftar semua tombol |

Tombol lama (`←` `→` `PgUp` `PgDn` `V` `A` `S` `N` `T` `I` `[` `]`) tidak berubah.

## 2. Yang harus dibenahi dulu

Ditemukan saat membaca kode; tanpa ini UI tidak bisa dibangun dengan benar.

| Masalah sekarang | Perubahan |
| --- | --- |
| `main.cpp` mewajibkan file dari argumen, hanya membuka satu file, dan keluar saat video selesai | Pindahkan alurnya ke `PlayerApp` dengan keadaan: kosong, memutar, dijeda, selesai, gagal |
| Volume belum ada sama sekali | `VolumeNode` di `DspChain`, sebelum limiter, dengan perubahan halus agar tidak berbunyi "klik". Rentang 0-125%. Kernel AVX2 disertai versi scalar dan tes kesamaan |
| Frame lama masih dipegang GPU ketika file diganti | Renderer mendapat `clear_picture()` yang menunggu GPU dan melepas tekstur D3D11 sebelum `engine.close()` |
| Font bawaan ImGui tidak punya huruf Jepang | Naik dari ImGui 1.91.8 ke seri 1.92, yang memuat huruf saat dibutuhkan. Font sistem: Segoe UI, lalu Yu Gothic, Malgun, dan YaHei; di Linux lewat fontconfig |
| Ukuran UI tidak mengikuti skala layar | Skala dari `SDL_GetWindowDisplayScale`, diperbarui saat jendela pindah monitor |
| Jendela terminal ikut terbuka | `WIN32_EXECUTABLE`; keluaran tetap muncul bila dijalankan dari terminal |
| Tombol keyboard selalu sampai ke pemutar | Hormati `WantCaptureKeyboard` dan `WantCaptureMouse` dari ImGui |

## 3. Tahap pengerjaan

Setiap langkah adalah satu commit yang bisa dijalankan sendiri.

### Tahap 1: pemutar yang bisa dipakai tanpa terminal

1. **Fondasi aplikasi:** `PlayerApp`, ganti file berulang kali, layar terakhir saat selesai, tanpa jendela terminal.
2. **Volume:** `VolumeNode`, mute, dan `koyuki_engine_set_volume` di C API agar `nahiwatch` ikut mendapatkannya.
3. **Tema dan font:** ImGui 1.92, warna Koyuki, huruf Jepang/Korea/Tionghoa, skala layar, ikon.
4. **Bar bawah:** play, stop, chapter sebelum/berikut, waktu, volume, kecepatan, subtitle, pengaturan, fullscreen. Seek bar bisa diklik dan digeser, dengan penanda chapter serta waktu dan nama chapter saat disorot.
5. **Mouse dan hilang otomatis:** semua input di tabel Kontrol.
6. **Menu atas dan klik kanan:** satu definisi menu untuk keduanya, dengan nama track asli dan pintasan keyboard.
7. **Buka file:** dialog Windows, seret file, layar awal, dan pesan yang jelas bila file gagal dibuka.
8. **Pengaturan tersimpan:** volume, mute, ukuran jendela, dan pilihan "Always show controls".

**Selesai bila:** aplikasi dibuka dengan klik dua kali; 20 file berturut-turut dibuka dalam satu sesi tanpa crash atau laporan ASan; nama file Jepang terbaca; seek bar bisa digeser tanpa macet; UI menambah kurang dari 0,5 ms per frame; semua tes lama tetap lulus.

### Tahap 2: fitur harian ala VLC

9. **Playlist:** daftar di sisi kanan, episode berikutnya dari folder yang sama otomatis, ulang, acak.
10. **Lanjut menonton:** ingat posisi tiap file, dan daftar file terakhir di menu Media.
11. **Subtitle luar:** muat `.srt`/`.ass`, otomatis bila namanya sama dengan video, geser waktu subtitle.
12. **Audio:** geser waktu audio, panel equalizer (mesinnya sudah ada).
13. **Buka lewat Explorer:** KoyukiPlay muncul di "Open with" untuk mkv, mp4, dan lainnya; di Linux lewat berkas `.desktop`.

### Tahap 3: pelengkap

14. Screenshot, maju per frame, dan ulang A-B.
15. Rasio gambar dan zoom.
16. Gambar kecil saat menyorot seek bar.
17. Jendela pengaturan dan pilihan tombol keyboard.

## 4. Susunan kode

| Berkas | Isi |
| --- | --- |
| `src/app/main.cpp` | Hanya argumen dan penyalaan |
| `src/app/player_app.{hpp,cpp}` | Jendela, event, keadaan, siklus render |
| `src/app/commands.hpp` | Daftar aksi; dipakai bersama oleh keyboard, menu, dan tombol |
| `src/app/ui/theme.{hpp,cpp}` | Warna, font, skala |
| `src/app/ui/icons.{hpp,cpp}` | Ikon digambar sebagai garis, tanpa berkas font ikon |
| `src/app/ui/{control_bar,menu,home_screen,toast}.{hpp,cpp}` | Bagian layar |
| `src/app/settings.{hpp,cpp}` | Baca/tulis pengaturan di folder `SDL_GetPrefPath` |

UI hanya membaca `PlaybackStats` dan `MediaInfo`, lalu mengirim aksi. UI tidak menyentuh thread decode atau callback audio, sehingga aturan "tanpa alokasi dan tanpa lock di callback" tetap terjaga.

## 5. Pengujian

- **Tes otomatis:** volume (halus, mute, scalar dan AVX2 sama), perpindahan keadaan `PlayerApp`, ganti file berulang, format waktu, baca/tulis pengaturan yang rusak.
- **Dicoba langsung di jendela:** setiap langkah dijalankan dan diambil tangkapan layarnya, pada skala 100% dan 150%, jendela kecil dan fullscreen.
- **Vulkan validation layer:** belum terpasang di PC ini. Sebaiknya dipasang sebelum langkah 3, karena langkah itu mengubah cara huruf diunggah ke GPU.

## 6. Risiko

| Risiko | Penanganan |
| --- | --- |
| ImGui 1.92 mengubah API backend Vulkan | Commit tersendiri; bila bermasalah, tetap di 1.91.8 dengan daftar huruf Jepang yang dimuat di awal |
| Menggeser seek bar memicu terlalu banyak seek akurat | Kirim seek berikutnya hanya setelah yang sebelumnya selesai; posisi saat dilepas selalu dikirim |
| Bar bawah menutupi subtitle | Bar hanya muncul dari tepi layar. Subtitle tidak digeser, karena posisi karaoke sudah diatur pembuatnya |
| Membuka file di disk lambat membuat jendela diam sejenak | Ukur di langkah 1; pindahkan ke thread latar bila terasa |

## 7. Perubahan PRD

PRD §2 sudah ditambah menu atas, volume, kontrol mouse, dan pilihan "Always show controls", dan §8 sudah ditambah **Fase 6: UI pemutar** dengan kriteria selesai dari Tahap 1.

## 8. Perbedaan dari rencana semula

- Bagian layar ada di `control_bar.cpp`, `menus.cpp`, `playlist_panel.cpp`, `panels.cpp`, dan `settings_panel.cpp`, semuanya milik satu kelas `PlayerUi`, bukan satu kelas per bagian.
- Tombol di bar bawah berpindah file, bukan chapter. Chapter ada di menu Playback dan di `PgUp` / `PgDn`.
- Satu klik di video tidak menjeda; hanya `Space` dan tombol play. `Ctrl` dengan `←` `→` melompat satu menit.
- Setelah Stop, Play melanjutkan dari posisi terakhir; `Home` memutar dari awal.
- "Open with" tidak didaftarkan diam-diam: pengguna menekan tombolnya di Settings > General, dan bisa menghapusnya lagi di sana.
- Gambar kecil di seek bar berasal dari keyframe terdekat sebelum titik itu, jadi bisa meleset beberapa detik.
- Vulkan validation layer masih belum terpasang, sehingga pemeriksaan di bagian 5 itu belum dilakukan.
