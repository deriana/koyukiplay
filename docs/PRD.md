# PRD — KoyukiPlay (`koyukiplay`)

> [!NOTE]
> **Project Name:** `koyukiplay` (**KoyukiPlay**)
> **Repository / Binary / Library:** `koyukiplay` | executable `koyukiplay` | shared library `libkoyukiplay.so` / `koyukiplay.dll` | C++ namespace `koyuki::` | C-ABI prefix `koyuki_`
> **Ekosistem:** Satu keluarga estetika minimal dengan **`koyukishell`** (Hyprland/Wayland-friendly, keyboard-first, bersih tanpa bloat) sekaligus menyediakan C-ABI stabil agar dapat menjadi *native playback engine* bagi **`nahiwatch`**.
> **Target Pembaca:** Developer & **AI Coding Agent** (Antigravity, Claude Code, Codex, dll.) sebagai sumber kebenaran tunggal (*single source of truth*) untuk arsitektur, invarian performa, kontrak modul, dan kriteria selesai tiap fase.

---

## 1. Visi & Konteks Produk

### 1.1 Masalah yang Diselesaikan
Pengguna yang rutin mengunduh dan menonton **anime serta film lokal** (MKV, HEVC/AV1 10-bit, dual-audio FLAC/Opus, dan subtitle fansub ASS/SSA bertypesetting berat) sering terbentur keterbatasan pemutar media umum:
- Pemutar mainstream seperti VLC kerap lag atau tidak akurat saat merender subtitle ASS fansub kompleks, kurang optimal dalam manajemen warna 10-bit/HDR, dan tidak membawa *GPU anime upscaler* native.
- Pemutar berbasis Electron/Web terlalu berat untuk konsumsi RAM/CPU dan tidak memberi kontrol langsung atas hardware decode, *frame pacing* 23.976 fps, maupun pemrosesan DSP audio *low-latency*.
- Dari sisi rekayasa sistem, **KoyukiPlay** adalah proyek jangka panjang berbasis **Modern C++20** yang melatih langsung: *lock-free concurrency*, arsitektur pipeline A/V, **Vulkan 1.3 compute & fragment shaders**, **SIMD audio DSP (AVX2/SSE4.2)**, dan **Hardware Abstraction Layer (HAL) Windows & Linux**.

### 1.2 Tujuan Utama (Goals)
1. Membangun **native media & audio DSP engine** lintas platform (**Windows & Linux**) dalam **C++20** yang ringan, cepat, dan siap dipakai harian untuk menonton anime lokal.
2. Menyediakan **hardware-accelerated video decoding** (`D3D11VA` di Windows, `VA-API` di Linux) dengan *fallback* software decode otomatis yang aman.
3. Membangun **Vulkan 1.3 GPU rendering pipeline** sendiri: konversi `NV12` (8-bit) & `P010` (10-bit) → RGB, manajemen warna BT.709/BT.2020 + tone-mapping HDR→SDR, komposit subtitle ASS langsung di GPU, serta **real-time anime upscaler/sharpening compute shader**.
4. Membangun **real-time SIMD Audio DSP engine** (Scalar + AVX2/SSE4.2) di atas *lock-free ring buffer* dengan fitur praktis untuk anime (*Night Mode DRC*, *Voice Clarity*, *Parametric EQ*, *Soft Limiter*, *speed control*).
5. Mengekspos **C-ABI tipis dan stabil** (`include/koyukiplay/c_api.h`) agar KoyukiPlay bisa dijalankan baik sebagai **standalone player** maupun sebagai **native engine** di aplikasi eksternal (misal `nahiwatch` via Rust FFI).

### 1.3 Explicit Non-Goals (Batas Ketat untuk AI Agent)
> [!IMPORTANT]
> **AI Agent dilarang keluar dari ruang lingkup berikut:**
> - **Jangan** menulis codec decoder H.264/HEVC/AV1 dari nol; gunakan **FFmpeg C API (`libavformat`, `libavcodec`)** di balik wrapper RAII tipis.
> - **Jangan** menambahkan fitur jaringan/streaming online, DLNA, torrent, scraper, atau media server; fokus 100% file lokal.
> - **Jangan** menambahkan fitur video editing, transcoding, atau encoding.
> - **Jangan** memakai Electron, Qt, atau framework UI berat; antarmuka standalone cukup **SDL3 + Dear ImGui** (minimalis, *keyboard-first*, bergaya *Koyuki*).

---

## 2. Identitas UX & Kontrol (`koyukiplay` Standalone)

Mengikuti karakter **`koyukishell`** (monokrom bersih, cepat, ramah tiling WM seperti Hyprland maupun Windows desktop):
- **Kanvas bersih:** Selama video berputar, bar bawah hanya muncul saat mouse ke tepi bawah dan menu atas saat mouse ke tepi atas, lalu hilang 0,7 detik setelah mouse menjauh. Gerakan, klik, dan scroll di tengah video tidak memunculkannya. Saat dijeda keduanya terlihat. **View > Always show controls** membuatnya selalu terlihat, dan video lalu berada di antara keduanya. Bilah judul tetap milik sistem operasi.
- **Menu atas dan klik kanan** berisi hal yang sama: Media, Playback, Audio, Video, Subtitle, Tools, View, Help.
- **Mouse:** klik dua kali untuk fullscreen (satu klik tidak menjeda), scroll untuk volume (`Ctrl`+scroll untuk zoom), seret file atau folder ke jendela untuk membuka.
- **Keyboard:** semua tombol bisa diganti di Settings > Keys; `F1` menampilkan daftarnya. Bawaan:
  - `Space`: Play / Pause; `Home`: dari awal
  - `←` / `→`: Seek ±10 detik (`Shift` untuk ±3 detik, `Ctrl` untuk ±1 menit, `Ctrl+Shift` untuk file sebelumnya / berikutnya)
  - `,` / `.`: mundur / maju satu gambar; `B`: tandai awal dan akhir bagian yang diulang (A-B)
  - `↑` / `↓`: Volume ±5% (0-125%); `M`: Mute
  - `Ctrl+O`: Buka file; `Ctrl+Shift+O`: Muat subtitle; `L`: Playlist; `Ctrl+P`: Settings
  - `E`: Panel suara dan equalizer; `C`: Suara dialog lebih jelas
  - `J` / `K`: Geser suara; `G` / `H`: Geser subtitle (langkah 50 ms, batas ±2 detik)
  - `R`: Rasio gambar; `Ctrl` dengan `+` `-` `0`: Zoom; `Shift+S`: Screenshot
  - `PgUp` / `PgDn`: Lompat chapter MKV berikutnya / sebelumnya (skip OP/ED)
  - `V` / `A` / `S`: Cycle Video Shader (Off / CAS / Anime Upscale), Audio Track, Subtitle Track
  - `N`: Toggle **Night Mode (DRC)** audio
  - `F`: Fullscreen toggle
  - `I`: Toggle **Technical Telemetry HUD** (Dear ImGui overlay)
  - `[` / `]`: Turunkan / naikkan kecepatan putar (`0.5x` – `2.0x`), `\`: kecepatan normal
  - `Esc`: Tutup menu atau panel, lalu keluar dari fullscreen. Keluar aplikasi hanya lewat `Q` atau tombol tutup
- **Yang diingat:** pengaturan, ukuran jendela, daftar file terakhir, dan posisi tiap file, semuanya hanya di komputer ini (`%APPDATA%\KoyukiPlay` atau `~/.local/share/KoyukiPlay`). Daftar dan posisi bisa dimatikan dan dihapus di Settings.

---

## 3. Arsitektur Sistem

### 3.1 Aliran Data End-to-End

```mermaid
flowchart LR
    File["Local Media File (MKV / MP4 / FLAC)"] --> Demux["Demuxer Thread (libavformat)"]
    Demux --> VPktQ["Bounded Video Packet Queue"]
    Demux --> APktQ["Bounded Audio Packet Queue"]
    Demux --> SPktQ["Subtitle Packet Queue"]

    VPktQ --> VDec["Video Decoder Thread (D3D11VA / VA-API + SW Fallback)"]
    APktQ --> ADec["Audio Decoder Thread (libavcodec)"]
    SPktQ --> SubDec["ASS Subtitle Engine (libass)"]

    VDec --> VFrameQ["Lock-Free SPSC Video Frame Queue"]
    ADec --> ARing["Lock-Free SPSC Audio PCM Ring Buffer"]

    ARing --> DSP["Real-Time Audio DSP Chain (SIMD: DRC, EQ, Limiter)"]
    DSP --> AudioHAL["Audio Output HAL (WASAPI / PipeWire)"]
    AudioHAL --> Clock["Master Audio Clock (Atomic PTS)"]

    Clock --> Sync["Frame Pacer and A/V Sync Scheduler"]
    VFrameQ --> Sync
    Sync --> GpuUpload["GPU Texture Upload (NV12 / P010)"]
    SubDec --> SubTex["GPU Subtitle Alpha Atlas"]

    GpuUpload --> VkPipe["Vulkan 1.3 Shader Pipeline (YUV-to-RGB, ToneMap, Anime Upscale)"]
    SubTex --> VkPipe
    VkPipe --> Swap["Swapchain Present + Koyuki OSD / Telemetry HUD"]
```

### 3.2 Model Threading (5 Domain Terisolasi)
1. **Main / Render Thread:** Event loop SDL3, command dispatch, evaluasi `MediaClock`, Vulkan command recording & present, serta OSD/HUD Dear ImGui.
2. **Demuxer Thread:** Membaca paket dari disk (*read-ahead*), mengelola *seek generation counter* (`seek_epoch`), dan mendorong paket ke antrean masing-masing stream.
3. **Video Decoder Thread:** Decode frame video (HW/SW) dari `AVPacket`, meminjam slot dari `FramePool`, dan mendorong ke *lock-free video queue*.
4. **Audio Decoder Thread:** Decode audio, normalisasi ke `float32` stereo/multichannel (downmix 5.1/7.1 → 2.0), dan menulis sampel ke `SpscRingBuffer`.
5. **OS Real-Time Audio Callback Thread:** Dipanggil langsung oleh OS audio daemon (WASAPI / PipeWire). Hanya membaca `SpscRingBuffer`, menjalankan `dsp::DspChain`, memperbarui `MasterAudioClock` atomik, dan mengisi buffer hardware.
6. **Thumbnail Thread (hanya aplikasi):** Decoder kecil sendiri untuk gambar di atas seek bar; baru membuka file saat pertama kali diminta dan tidak pernah ditunggu oleh pemutaran.

### 3.3 Sinkronisasi Audio-Video (A/V Sync)
- **Master Clock = Audio Hardware Clock** (nanodetik `int64_t` dihitung dari jumlah sampel yang telah dikirim ke DAC dikurangi estimasi *hardware buffer latency*).
- Aturan *Frame Pacer* terhadap `delta = video_pts_ns - audio_clock_ns`:
  - `|delta| <= 15 ms`: tampilkan tepat pada jadwal vsync berikutnya.
  - `delta > +15 ms`: tahan frame hingga waktu presentasi mendekati target.
  - `-80 ms <= delta < -15 ms`: tampilkan segera tanpa menunggu.
  - `delta < -80 ms`: *graceful drop* (kecuali frame referensi decoder) dan increment counter `dropped_frames` di HUD.

---

## 4. Invarian Teknis & Aturan Low-Level (Non-Negotiable)

> [!CAUTION]
> **Semua kode C++20 yang ditulis oleh developer maupun AI Agent wajib mematuhi invarian berikut:**
> 1. **Zero Heap Allocation di Hot Path:** Dilarang memanggil `new`, `malloc`, `std::vector` yang realokasi, `std::string` dinamis, atau logging sinkron di dalam **Audio Callback Thread** dan **per-frame Vulkan Render Loop**.
> 2. **Strict Lock-Free Audio Path:** Tidak boleh ada `std::mutex`, `std::condition_variable`, atau syscall blocking di dalam Audio Callback Thread. Komunikasi menggunakan `koyuki::core::SpscRingBuffer<T, Capacity>` dengan `memory_order_acquire`/`memory_order_release` dan `alignas(64)` untuk menghindari *false sharing*.
> 3. **RAII Mutlak untuk Resource C:** Semua handle FFmpeg (`AVFormatContext`, `AVCodecContext`, `AVFrame`, `AVPacket`), `libass`, SDL3, dan Vulkan wajib dibungkus RAII (`unique_ptr` custom deleter atau move-only wrapper).
> 4. **Error Handling Tanpa Exception di Engine Core:** Gunakan `koyuki::core::Result<T, Error>` (tanpa throw di hot path).
> 5. **Zero Warnings Policy:** Wajib kompilasi bersih dengan `-Wall -Wextra -Wpedantic` (Clang/GCC) atau `/W4 /permissive-` (MSVC) pada **C++20**.

### 4.1 Target Performa

| Metrik | Target |
|---|---|
| CPU Usage (1080p 10-bit HEVC + HW Decode) | `< 6%` |
| Audio Callback Latency | `< 10 ms` (0 xrun/underrun saat playback normal) |
| Akurasi A/V Sync | `± 15 ms` |
| Cold Start → Frame Pertama | `< 300 ms` (SSD/NVMe) |
| Seek Latency (antar chapter / timestamp) | `< 150 ms` |
| RAM Footprint (1080p playback) | `< 180 MB` |
| GPU Upscaler Pass Time (1080p → 1440p/4K) | `< 2.0 ms / frame` |

### 4.2 Strategi Anti-Stutter (Mengatasi Penyebab 1080p Patah-Patah di Pemutar Umum)
Untuk memastikan pemutaran anime 1080p/4K tetap mulus (menghilangkan bottleneck klasik yang sering terjadi di VLC), **5 mekanisme berikut wajib diterapkan**:

1. **Zero-Copy Hardware Decode ↔ Vulkan Interop:**
   - Frame hasil hardware decode (`D3D11VA` via `VK_KHR_external_memory_win32` di Windows; `VA-API` via DMA-BUF `VK_EXT_external_memory_dma_buf` di Linux) diimpor langsung sebagai Vulkan image di VRAM **tanpa *copy-back* ke RAM**.
   - **Jalur Fallback H.264 10-bit (`Hi10P`):** Karena GPU modern tidak memiliki hardware decoder untuk format fansub lama `Hi10P`, decoder otomatis beralih ke *frame-level multi-threaded software decode* (`FF_THREAD_FRAME`) + *staging ring buffer* pre-allocated untuk mengunggah plane YUV 10-bit langsung ke GPU (tanpa konversi warna di CPU).
2. **GPU-Only ASS Subtitle Compositing:**
   - `libass` hanya me-rasterize *dirty-rect* bitmap teks/typesetting; alpha-blending dilakukan **100% di Vulkan shader** pada resolusi native layar. Piksel frame video tidak pernah dibaca atau dimodifikasi oleh CPU.
3. **Display-Aware 23.976 fps Frame Pacing (Anti-Judder 60Hz):**
   - Anime berjalan pada **23.976 fps** sementara layar laptop umumnya **60Hz**. `FramePacer` mendeteksi *refresh rate* aktual monitor, memakai *vsync timestamp* (`VK_PRESENT_MODE_FIFO_KHR` + present timing), dan menyediakan opsi **temporal frame interpolation** ringan (blending antar 2 frame berdekatan ala `mpv --interpolation`) agar adegan kamera *panning* tidak terasa tersendat.
4. **Lock-Free & Zero-Alloc Hot Path:**
   - Seluruh jalur Audio Callback dan Render Loop bebas mutex dan bebas alokasi heap (`FramePool` pre-allocated + `SpscRingBuffer`), menghilangkan *micro-stutter* akibat *lock contention* maupun lonjakan `malloc`.
5. **Demuxer Read-Ahead Buffer (Anti-Stutter I/O Disk):**
   - Thread demuxer menjaga cadangan paket ter-demux **2–4 detik ke depan** di RAM (dibatasi *memory cap* terukur, misal 32–64 MB) agar lonjakan latensi baca disk, parsing MKV chapter, atau pembacaan *embedded fonts* tidak pernah membuat decoder kelaparan (*starvation*).

---

## 5. Matriks Cross-Platform HAL (Windows & Linux)

| Subsistem | Windows (x64) | Linux (x64, Wayland/Hyprland & X11) | Abstraksi `koyuki::` |
|---|---|---|---|
| **Build & Toolchain** | MSVC 2022 / Clang-CL + Ninja | Clang 17+ / GCC 13+ + Ninja | `CMake 3.25+` + `CMakePresets.json` |
| **Window & Input** | SDL3 (Win32) | SDL3 (Wayland native + X11 fallback) | `koyuki::platform::Window` |
| **GPU & Shaders** | Vulkan 1.3 + SPIR-V | Vulkan 1.3 + SPIR-V | `koyuki::gpu::VulkanRenderer` |
| **HW Video Decode** | `AV_HWDEVICE_TYPE_D3D11VA` | `AV_HWDEVICE_TYPE_VAAPI` | `koyuki::decode::HwContext` (+ SW fallback) |
| **Audio Output** | Native **WASAPI** (Event-driven) | Native **PipeWire** (fallback ALSA) | `koyuki::audio::IAudioSink` *(Phase 1 bootstrap via `miniaudio`, diganti native HAL di Phase 4)* |
| **SIMD Intrinsics** | SSE4.2 / AVX2 (`<immintrin.h>`) | SSE4.2 / AVX2 + runtime CPUID dispatch | `koyuki::dsp::simd` (+ Scalar fallback wajib) |
| **Subtitle Engine** | `libass` | `libass` | `koyuki::sub::AssRenderer` → Vulkan atlas |

---

## 6. Kontrak Modul C++20 & C-ABI (Untuk AI Agent)

### 6.1 Core Primitives (`src/core/`)
- `SpscRingBuffer<T, Capacity>`: Kapasitas pangkat 2, `push(std::span<const T>)`, `pop(std::span<T>)`, `available_read()`, `available_write()`, `reset()` (hanya saat stream paused/flushed).
- `MediaClock`: Menyimpan `base_pts_ns`, `speed` (`double`), `paused` (`bool`), dan `samples_played` secara atomik; menyediakan `now_ns()` bebas lock.
- `FramePool`: Pre-allocated pool untuk frame video/audio guna mencegah alokasi berulang di decode loop.

### 6.2 Audio HAL & DSP Contracts (`src/audio/`, `src/dsp/`)
```cpp
namespace koyuki::dsp {

struct AudioBufferView {
    float* interleaved;      // Pre-allocated, non-owning
    size_t frame_count;      // Jumlah frame per callback
    uint32_t channel_count;  // Default 2 (stereo)
    uint32_t sample_rate;    // Misal 48000 Hz
};

class IDspNode {
public:
    virtual ~IDspNode() = default;
    // WAJIB real-time safe: noexcept, zero alloc, zero lock
    virtual void process(AudioBufferView buffer) noexcept = 0;
    virtual void reset() noexcept = 0;
};

} // namespace koyuki::dsp
```

Rantai DSP bawaan yang ditulis sendiri (masing-masing dengan backend **Scalar** + **AVX2/SSE4.2**):
1. `NightModeDrcNode`: Dynamic Range Compressor (envelope follower + soft-knee gain reduction + makeup gain) agar dialog anime terdengar jelas tanpa ledakan yang terlalu keras saat malam hari.
2. `VoiceClarityNode`: Biquad peaking/shelf filter (300 Hz – 3.4 kHz).
3. `ParametricEqNode`: 10-band biquad IIR cascade dengan parameter smoothing (anti click/pop).
4. `VolumeNode`: Volume 0-125% dan mute dengan perubahan halus 10 ms, sebelum limiter.
5. `TruePeakLimiterNode`: Soft limiter di ujung rantai untuk mencegah clipping (`[-1.0f, +1.0f]`).

### 6.3 Public C-ABI (`include/koyukiplay/c_api.h`)
Didesain minimal dan ramah Rust FFI (`nahiwatch`):
```c
typedef struct KoyukiEngine KoyukiEngine;

typedef enum KoyukiShaderMode {
    KOYUKI_SHADER_OFF = 0,
    KOYUKI_SHADER_CAS = 1,
    KOYUKI_SHADER_ANIME_UPSCALE = 2
} KoyukiShaderMode;

typedef struct KoyukiStats {
    double fps;
    double av_drift_ms;
    double gpu_pass_ms;
    uint64_t dropped_frames;
    uint32_t video_queue_fill;
    uint32_t audio_ring_fill_pct;
    uint8_t hw_decode_active;
    uint8_t simd_avx2_active;
} KoyukiStats;

KoyukiEngine* koyuki_engine_create(void);
void          koyuki_engine_destroy(KoyukiEngine* engine);
int           koyuki_engine_open_file(KoyukiEngine* engine, const char* utf8_path);
void          koyuki_engine_play(KoyukiEngine* engine);
void          koyuki_engine_pause(KoyukiEngine* engine);
int           koyuki_engine_seek_ns(KoyukiEngine* engine, int64_t target_ns);
int           koyuki_engine_set_audio_track(KoyukiEngine* engine, int32_t track_index);
int           koyuki_engine_set_sub_track(KoyukiEngine* engine, int32_t track_index);
void          koyuki_engine_set_volume(KoyukiEngine* engine, double volume);
void          koyuki_engine_set_night_mode(KoyukiEngine* engine, uint8_t enabled);
void          koyuki_engine_set_shader_mode(KoyukiEngine* engine, KoyukiShaderMode mode);
int           koyuki_engine_poll_video_frame(KoyukiEngine* engine, KoyukiVideoFrame* out_frame);
int           koyuki_engine_render_subtitles(KoyukiEngine* engine, uint32_t width, uint32_t height,
                                             KoyukiSubtitleImage* out_image);
void          koyuki_engine_get_stats(const KoyukiEngine* engine, KoyukiStats* out_stats);
```

---

## 7. Struktur Repositori `koyukiplay`

```text
koyukiplay/
├── CMakeLists.txt
├── CMakePresets.json              # windows-msvc / linux-clang / asan / tsan presets
├── vcpkg.json                     # Dependency manifest (opsional/hybrid dengan pkg-config)
├── AGENTS.md                      # Panduan operasional ringkas untuk AI agent
├── LICENSE
├── README.md
├── docs/
│   ├── PRD.md                     # Dokumen ini
│   ├── ARCHITECTURE.md            # Detail memory layout, Vulkan barriers, audio clock math
│   └── BENCHMARKS.md              # Catatan benchmark SIMD & GPU pass time
├── include/
│   └── koyukiplay/
│       └── c_api.h                # Public C-ABI header (integrasi Rust / nahiwatch)
├── shaders/
│   ├── yuv_to_rgb.comp            # NV12 & P010 -> RGBA16F (BT.709 / BT.2020 + tone-map)
│   ├── anime_upscale.comp         # CAS & Anime4K-style restore/upscale compute shader
│   ├── subtitle_blend.frag        # GPU alpha-compositing untuk libass atlas
│   └── present.vert / .frag       # Swapchain present pass
├── src/
│   ├── core/                      # Result, Logger, SpscRingBuffer, FramePool, MediaClock
│   ├── demux/                     # FFmpeg AVFormat RAII wrapper, MKV chapters, seek epoch
│   ├── decode/                    # VideoDecoder (D3D11VA/VA-API + SW), AudioDecoder
│   ├── sync/                      # AvSynchronizer, FramePacer
│   ├── gpu/                       # Vulkan 1.3 renderer, swapchain, texture upload, shaders
│   ├── audio/                     # IAudioSink, WASAPI (Win), PipeWire/ALSA (Linux), miniaudio bootstrap
│   ├── dsp/                       # DspChain, NightModeDRC, VoiceClarity, Eq, Limiter, simd/
│   ├── subtitles/                 # libass RAII wrapper & GPU dirty-rect atlas builder
│   ├── c_api/                     # Implementasi koyuki_* C-ABI
│   └── app/                       # Standalone player (SDL3): perintah, playlist, riwayat, pengaturan
│       └── ui/                    # Bar, menu, dan panel (Dear ImGui), tema, ikon, font sistem
├── packaging/                     # Installer Windows (Inno Setup) dan berkas .desktop Linux
├── tests/
│   ├── test_spsc_ring_buffer.cpp  # Stress test concurrent (TSan)
│   ├── test_media_clock.cpp       # Drift, pause/resume, speed scaling
│   ├── test_dsp_simd.cpp          # Akurasi AVX2 vs Scalar (< 1e-5) + no-NaN/no-clip
│   └── test_c_api.cpp             # Lifecycle & smoke test C-ABI
└── benchmarks/
    └── bench_dsp_simd.cpp         # Throughput Scalar vs AVX2 (samples/sec)
```

---

## 8. Roadmap Bertahap & Definition of Done (DoD)

AI Agent wajib menyelesaikan setiap fase berurutan dan memastikan semua kriteria **DoD** lolos sebelum berlanjut ke fase berikutnya.

### Fase 0 — Toolchain, Core Primitives & Test Harness (Minggu 1)
- **Deliverables:** `CMakeLists.txt`, `CMakePresets.json` (Windows & Linux), Catch2, `koyuki::core::Result`, `SpscRingBuffer`, `MediaClock`, `FramePool`, `AGENTS.md`, dan `README.md`.
- **DoD:**
  - Build bersih (0 warnings) di Windows/Linux dengan C++20.
  - `test_spsc_ring_buffer` lolos 10 juta operasi producer/consumer di bawah TSan (0 data race).
  - `test_media_clock` lolos semua skenario pause/resume/seek/speed.

### Fase 1 — Core Playback Pipeline (SW Decode + Audio Clock Sync) (Minggu 2–4)
- **Deliverables:** `demux::MediaSource`, `decode::VideoDecoder` (SW), `decode::AudioDecoder`, `sync::AvSynchronizer`, bootstrap output audio (`miniaudio` di balik `IAudioSink`), dan window SDL3 dasar.
- **DoD:**
  - File MKV 1080p H.264/HEVC dengan audio AAC/Opus diputar lancar dengan A/V drift `< ±15 ms`.
  - Play/pause dan seek berulang berjalan tanpa deadlock, crash, atau memory leak (terverifikasi ASan).

### Fase 2 — Vulkan 1.3 Native Renderer & Hardware Decode (Minggu 5–8)
- **Deliverables:** `gpu::VulkanRenderer` (Vulkan 1.3 dynamic rendering + swapchain), `yuv_to_rgb.comp` (`NV12`/`P010` + BT.709/HDR tone-map), integrasi **zero-copy HW decode** (`D3D11VA`↔Vulkan di Windows & `VA-API` DMA-BUF↔Vulkan di Linux) dengan fallback multi-thread SW decode (`Hi10P`-ready), serta Dear ImGui Technical Telemetry HUD (`I`).
- **DoD:**
  - Anime **HEVC 10-bit (P010)** ter-decode zero-copy di GPU dengan CPU usage `< 6%`, **0 frame drop**, dan warna akurat.
  - Anime **H.264 10-bit (Hi10P)** otomatis fallback ke multi-thread SW decode + GPU YUV upload dengan pemutaran 1080p tetap lancar tanpa stutter.
  - Resize window & toggle fullscreen menghasilkan **0 Vulkan Validation Layer errors** pada Debug build.
  - HUD menampilkan FPS, A/V drift, queue fill, dan status HW/Zero-Copy decode real-time.

### Fase 3 — Anime Experience (MKV Chapters, Multi-Track, GPU ASS Subtitles & Smooth Pacing) (Minggu 9–11)
- **Deliverables:** `libass` → GPU texture atlas (`subtitle_blend.frag`), parser MKV chapters + navigasi `PgUp`/`PgDn`, runtime track switcher audio/subtitle, dan **Display-Aware Frame Pacer** 23.976 fps (+ toggle *temporal interpolation* untuk layar 60Hz).
- **DoD:**
  - Subtitle ASS fansub berat (karaoke + typesetting kompleks) dirender tajam di resolusi native layar tanpa *frame drop*.
  - Adegan kamera *panning* 23.976 fps di monitor 60Hz berjalan halus dengan *frame time jitter* terukur stabil di HUD.
  - Ganti track audio/subtitle saat playback berlangsung `< 150 ms` tanpa putus sinkronisasi.

### Fase 4 — Custom SIMD Audio DSP, Native Audio HAL & GPU Anime Upscaler (Minggu 12–16)
- **Deliverables:**
  - Implementasi `NightModeDrcNode`, `VoiceClarityNode`, `ParametricEqNode`, `TruePeakLimiterNode` dalam **Scalar + AVX2/SSE4.2** dengan runtime CPUID dispatch.
  - Penggantian bootstrap audio ke native HAL (**WASAPI** Windows, **PipeWire/ALSA** Linux).
  - Compute shader `anime_upscale.comp` (CAS + Anime4K-style restore/upscale) dengan toggle real-time (`V`).
- **DoD:**
  - `test_dsp_simd` lolos dengan error AVX2 vs Scalar `< 1e-5` dan bebas `NaN`/`Inf`.
  - `bench_dsp_simd` menunjukkan percepatan terukur (`>= 2.5x`) dibanding jalur Scalar.
  - Audio callback terverifikasi bebas heap allocation & bebas mutex.
  - GPU upscaler pass `< 2.0 ms/frame` pada 1080p → 1440p/4K.

### Fase 5 — Stable C-ABI & Integrasi `nahiwatch` (Minggu 17+)
- **Deliverables:** Target shared library (`koyukiplay.dll` / `libkoyukiplay.so`), `include/koyukiplay/c_api.h`, `test_c_api.cpp`, contoh minimal Rust FFI untuk `nahiwatch`, serta packaging rilis Windows & Linux.
- **DoD:**
  - `test_c_api` lolos full lifecycle (create → open → play → seek → stats → destroy) dengan 0 leak di ASan.
  - Binary & library terpaket rapi untuk Windows x64 dan Linux x64.

### Fase 6 — UI Pemutar
- **Deliverables:** Aplikasi yang bisa dipakai harian tanpa terminal: bar bawah, menu, buka dan seret file, playlist, lanjut menonton, subtitle dari file luar, geser waktu suara dan subtitle, equalizer, screenshot, per gambar, ulang A-B, rasio dan zoom, gambar kecil di seek bar, dan jendela pengaturan. Rinciannya di [UI_PLAN.md](UI_PLAN.md).
- **DoD:**
  - 20 file berturut-turut dibuka dalam satu sesi tanpa crash atau laporan ASan.
  - Nama file Jepang terbaca; seek bar bisa digeser tanpa macet.
  - UI menambah kurang dari 0,5 ms CPU per frame.
  - Tes yang menjalankan jendela sungguhan (`test_ui`) dan semua tes fase sebelumnya lolos.

---

## 9. Strategi Testing & Verifikasi

1. **Sanitizers:** `ASan + UBSan` pada seluruh test unit & smoke test playback; `TSan` khusus pada concurrency test (`SpscRingBuffer`, `MediaClock`, seek epoch).
2. **Vulkan Validation Layers:** Wajib aktif di build `Debug` dengan target **0 errors, 0 warnings**.
3. **Test Media Corpus (Lokal, di-gitignore):**
   - `h264_8bit_baseline.mp4` — baseline sync & seek
   - `anime_hevc_10bit_ass_chapters.mkv` — uji P010 10-bit zero-copy HW decode, dual-audio, ASS fansub berat, dan MKV chapters
   - `anime_h264_hi10p_panning.mkv` — uji fallback multi-thread SW decode (`Hi10P`) dan kehalusan *frame pacing* 23.976 fps pada adegan panning 60Hz
   - `av1_4k_stress.mkv` — uji stress decode & frame pacing
   - `surround_51_flac.mkv` — uji downmix 5.1 → 2.0 & Night Mode DRC

---

## 10. Aturan Operasional untuk AI Coding Agent (`AGENTS.md` Spec)

1. **Cek environment sebelum menulis kode:** Verifikasi compiler, versi CMake, Vulkan SDK, dan lokasi library FFmpeg/`libass`/SDL3 sebelum mengasumsikan path atau API.
2. **Jaga kemurnian dependensi:** `src/core/` dan `src/dsp/` **dilarang** meng-include FFmpeg, SDL3, atau Vulkan agar selalu bisa dikompilasi dan diuji instan secara terpisah.
3. **Kerjakan strictly per fase:** Jangan lompat mengimplementasikan Vulkan/DSP sebelum DoD fase sebelumnya benar-benar terverifikasi hijau.
4. **Sediakan Scalar reference untuk setiap kernel SIMD:** Setiap optimasi AVX2/SSE4.2 wajib disertai unit test perbandingan numerik terhadap jalur Scalar.
5. **Komentar hemat & bernilai tinggi:** Komentar hanya digunakan untuk menjelaskan invarian *memory ordering*, *Vulkan synchronization barrier*, atau konstanta/rumus DSP—jangan menulis komentar deskriptif dangkal.
