<img src="assets/logo/koyukiplay.svg" width="96" alt="">

# KoyukiPlay (`koyukiplay`)

A lightweight, cross-platform (**Windows & Linux**) native media playback and real-time SIMD audio DSP engine written in **Modern C++20**, designed for local high-bit-depth movies, anime, and lossless audio (MKV/MP4/FLAC, 8/10-bit H.264/HEVC/AV1, HDR10/HLG, Hi10P fallback, complex ASS/SSA & SRT subtitles, optional GPU CAS & Anime upscaling) with a stable C-ABI (`koyuki_*`) for embedding (e.g., `nahiwatch`).

See [docs/PRD.md](docs/PRD.md) for the full product specification, architecture, invariants, and phased roadmap.

## Current Status

- **Phase 0 — Toolchain, Core Primitives & Test Harness:** Complete (`Result`, `Logger`, `SpscRingBuffer`, `MediaClock`, `FramePool`, Catch2 unit & 10M-op stress tests).
- **Phase 1 — Core Playback Pipeline (SW Decode + Audio Clock Sync):** Complete (`demux::MediaSource`, `decode::VideoDecoder`, `decode::AudioDecoder`, `sync::AvSynchronizer`, `audio::IAudioSink` + `MiniaudioSink`, `app::PlaybackEngine`).
- **Phase 2 — Vulkan 1.3 Native Renderer & Hardware Decode:** Complete (`gpu::VulkanRenderer` dynamic rendering + Synchronization2, `shaders/yuv_to_rgb.comp` NV12/P010/YUV420P10 + BT.709/BT.2020 HDR→SDR tone-map, zero-copy `D3D11VA`↔Vulkan interop + automatic Hi10P multi-thread SW fallback, and Dear ImGui Technical Telemetry HUD toggled with `I`).
- **Phase 3 — Anime Experience:** Complete (MKV chapters `PgUp`/`PgDn`, multi-track audio `A` / subtitle `S` runtime switcher, `libass` → GPU `subtitle_blend.frag` compositing with embedded MKV font loading, and Display-Aware 23.976 fps `FramePacer` with temporal interpolation toggle `T`).
- **Phase 4 — Custom SIMD Audio DSP, Native Audio HAL & GPU Anime Upscaler:** Complete (dependency-free Scalar + AVX2/FMA DSP chain: Night Mode DRC `N`, Voice Clarity, 10-band Parametric EQ, True-Peak Limiter; native Windows event-driven WASAPI HAL; `shaders/anime_upscale.comp` CAS + Anime4K-style upscaler `V`; `bench_dsp_simd` **5.3x–8.1x** AVX2 speedup).
- **Phase 5 — Stable C-ABI & Release Packaging:** Complete (`include/koyukiplay/c_api.h`, `koyukiplay.dll` / `libkoyukiplay.so`, `test_c_api`, Rust FFI example in `examples/nahiwatch_rust_ffi/`, `docs/ARCHITECTURE.md`, and CMake `install()` / `CPack` packaging).

## Running the Standalone Player

```powershell
.\build\windows-msvc-release\koyukiplay.exe path\to\anime.mkv
# Optional: force multi-thread SW decode for comparison
.\build\windows-msvc-release\koyukiplay.exe --sw path\to\anime.mkv
```

Controls: `Space` (play/pause), `Left`/`Right` (seek ±5s, `Shift` ±1s), `PgUp`/`PgDn` (next/prev MKV chapter), `V` (shader: Off / CAS / Anime Upscale), `A` (audio track), `S` (subtitle track), `N` (Night Mode DRC), `T` (temporal interpolation), `F` (fullscreen), `I` (Telemetry HUD), `[`/`]` (speed 0.5x–2.0x), `Q`/`Esc` (quit).

## Building & Testing

### Windows (MSVC 2022 + Ninja)

From a Visual Studio 2022 Developer Command Prompt (or after calling `vcvars64.bat`):

```powershell
cmake --preset windows-msvc-debug
cmake --build --preset windows-msvc-debug
ctest --preset windows-msvc-debug --output-on-failure
```

AddressSanitizer build:

```powershell
cmake --preset windows-msvc-asan
cmake --build --preset windows-msvc-asan
ctest --preset windows-msvc-asan --output-on-failure
```

### Linux (Clang 17+ / GCC 13+ + Ninja)

```bash
cmake --preset linux-clang-debug
cmake --build --preset linux-clang-debug
ctest --preset linux-clang-debug --output-on-failure
```

ThreadSanitizer / AddressSanitizer builds:

```bash
cmake --preset linux-tsan
cmake --build --preset linux-tsan
ctest --preset linux-tsan --output-on-failure
```

## Release Packaging

```powershell
cmake --install build/windows-msvc-release --prefix build/package/koyukiplay-win64
cpack --config build/windows-msvc-release/CPackConfig.cmake -B build/package
```

## Directory Layout

- `docs/` — PRD, architecture notes (`ARCHITECTURE.md`), and benchmarks (`BENCHMARKS.md`)
- `include/koyukiplay/c_api.h` — Stable C-ABI header (`koyuki_*`)
- `shaders/` — Vulkan 1.3 GLSL compute & fragment shaders (`yuv_to_rgb.comp`, `anime_upscale.comp`, `subtitle_blend.frag`, `present.vert/.frag`)
- `src/` — Engine modules (`core`, `demux`, `decode`, `sync`, `gpu`, `audio`, `dsp`, `subtitles`, `c_api`, `app`)
- `examples/nahiwatch_rust_ffi/` — Minimal safe Rust FFI integration example
- `tests/` & `benchmarks/` — Catch2 unit/integration tests and SIMD throughput benchmark
