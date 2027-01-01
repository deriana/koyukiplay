<img src="assets/logo/koyukiplay.svg" width="96" alt="">

# KoyukiPlay (`koyukiplay`)

A lightweight, cross-platform (**Windows & Linux**) native media playback and real-time SIMD audio DSP engine written in **Modern C++20**, designed for local high-bit-depth movies, anime, and lossless audio (MKV/MP4/FLAC, 8/10-bit H.264/HEVC/AV1, HDR10/HLG, Hi10P fallback, complex ASS/SSA & SRT subtitles, optional GPU CAS & Anime upscaling) with a stable C-ABI (`koyuki_*`) for embedding (e.g., [KoyukiWatch](https://github.com/deriana/koyukiwatch)).

See [docs/PRD.md](docs/PRD.md) for the full product specification, architecture, invariants, and phased roadmap.

## Current Status

- **Phase 0 — Toolchain, Core Primitives & Test Harness:** Complete (`Result`, `Logger`, `SpscRingBuffer`, `MediaClock`, `FramePool`, Catch2 unit & 10M-op stress tests).
- **Phase 1 — Core Playback Pipeline (SW Decode + Audio Clock Sync):** Complete (`demux::MediaSource`, `decode::VideoDecoder`, `decode::AudioDecoder`, `sync::AvSynchronizer`, `audio::IAudioSink` + `MiniaudioSink`, `app::PlaybackEngine`).
- **Phase 2 — Vulkan 1.3 Native Renderer & Hardware Decode:** Complete (`gpu::VulkanRenderer` dynamic rendering + Synchronization2, `shaders/yuv_to_rgb.comp` NV12/P010/YUV420P10 + BT.709/BT.2020 HDR→SDR tone-map, zero-copy `D3D11VA`↔Vulkan interop + automatic Hi10P multi-thread SW fallback, and Dear ImGui Technical Telemetry HUD toggled with `I`).
- **Phase 3 — Anime Experience:** Complete (MKV chapters `PgUp`/`PgDn`, multi-track audio `A` / subtitle `S` runtime switcher, `libass` → GPU `subtitle_blend.frag` compositing with embedded MKV font loading, and Display-Aware 23.976 fps `FramePacer` with temporal interpolation toggle `T`).
- **Phase 4 — Custom SIMD Audio DSP, Native Audio HAL & GPU Anime Upscaler:** Complete (dependency-free Scalar + AVX2/FMA DSP chain: Night Mode DRC `N`, Voice Clarity, 10-band Parametric EQ, True-Peak Limiter; native Windows event-driven WASAPI HAL; `shaders/anime_upscale.comp` CAS + Anime4K-style upscaler `V`; `bench_dsp_simd` **5.3x–8.1x** AVX2 speedup).
- **Phase 5 — Stable C-ABI & Release Packaging:** Complete (`include/koyukiplay/c_api.h`, `koyukiplay.dll` / `libkoyukiplay.so`, `test_c_api`, Rust FFI example in `examples/nahiwatch_rust_ffi/`, `docs/ARCHITECTURE.md`, and CMake `install()` / `CPack` packaging).

- **Phase 6 — Player UI:** Complete (menus, control bar, playlist, recent files with resume, subtitle files, sound and subtitle delay, equalizer, screenshots, single steps, A-B repeat, aspect ratio and zoom, pictures above the seek bar, settings with free choice of keys; see [docs/UI_PLAN.md](docs/UI_PLAN.md)).

![The player, with a picture of the place under the mouse above the seek bar](docs/ui/player.png)

| | |
| --- | --- |
| ![Start screen](docs/ui/home.png) Start screen, with the last files | ![Playlist](docs/ui/playlist.png) Playlist |
| ![Menu](docs/ui/menu.png) Menus, also on a right click | ![Settings](docs/ui/settings.png) Settings |

![Floating window](docs/ui/floating.png)

The floating window: `P` shrinks the player to a corner of the screen, where the pin keeps it on top of other windows. Drag the picture to move it and the edges to resize it.

## Installing

Get the files from the [latest release](https://github.com/deriana/koyukiplay/releases/latest). The player needs a graphics driver with Vulkan 1.3.

**Windows 10 / 11 (x64).** `KoyukiPlay-<version>-setup.exe` installs the player for the current user, without an administrator, with an entry in the Start menu and, if you like, under "Open with". `KoyukiPlay-<version>-windows-x64.zip` runs without installing. The files are not signed, so Windows may warn before the first start.

**Linux (x86-64, glibc 2.39 or newer, such as Ubuntu 24.04).** The AppImage runs without installing:

```bash
chmod +x KoyukiPlay-*-x86_64.AppImage
./KoyukiPlay-*-x86_64.AppImage video.mkv
```

On Wayland only the compositor can keep a window on top or place it, so there the pin and the corner may have no effect. In Hyprland, use its own `pin` and window rules.

To build the Windows files from a Release build (needs [Inno Setup 6](https://jrsoftware.org/isinfo.php)):

```powershell
powershell -ExecutionPolicy Bypass -File packaging\windows\build_installer.ps1
```

Both files end up in `build\package`. Uninstalling keeps your settings and recent files in `%APPDATA%\KoyukiPlay`. The bundled FFmpeg is under the GPL, version 3; the licenses are installed with the player.

## Running the Standalone Player

Start `koyukiplay.exe` and drop a video, a folder, or a subtitle file into the window, or pass paths on the command line:

```powershell
.\build\windows-msvc-release\koyukiplay.exe path\to\anime.mkv
# Optional: force multi-thread SW decode for comparison
.\build\windows-msvc-release\koyukiplay.exe --sw path\to\anime.mkv
```

On Windows, the small picture that appears when the mouse rests on the taskbar has buttons for the previous file, play or pause, and the next file.

A file opened while the player runs plays in the open window and joins its playlist. `--new-window` opens another window instead, and so does `--sw`.

During playback the picture stays clear: move the mouse to the bottom for the controls, or to the top for the menus.

| Input | Action |
| --- | --- |
| `Space` | Play / pause |
| Double click, `F` | Fullscreen |
| `P`, `Ctrl+T` | Floating window, always on top |
| Right click | Menu |
| Wheel, `Up` / `Down`, `M` | Volume, mute |
| `Left` / `Right` | Seek ±10 s (`Shift` ±3 s, `Ctrl` ±1 min); hold to run through the file with pictures |
| `Ctrl+Shift` with `Left` / `Right` | Previous / next file |
| `PgUp` / `PgDn` | Next / previous chapter |
| `,` / `.` | Previous / next picture |
| `B` | Mark the start, then the end, of a section to repeat |
| `Ctrl+O`, `Ctrl+Shift+O`, `L` | Open file, load subtitles, playlist |
| `A`, `S`, `V` | Next audio track, subtitle, upscaler |
| `J` / `K`, `G` / `H` | Move sound, move subtitles |
| `E`, `N`, `C` | Sound panel, night mode, clearer voices |
| `[` / `]`, `\` | Slower / faster, normal speed |
| `R`, `Ctrl` with `+` `-` `0` | Aspect ratio, zoom |
| `Shift+S`, `T`, `I` | Screenshot, smooth motion, statistics |
| `Ctrl+P`, `F1`, `Q` | Settings, all keys, quit |

Every key can be changed under Settings > Keys. To list KoyukiPlay under "Open with" in Explorer, use the button in Settings > General. On Linux, `cmake --install` adds a `.desktop` file.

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

## Koyuki Ecosystem

| Project | Description |
| --- | --- |
| **[Koyuki Shell](https://github.com/deriana/koyukishell)** | Hyprland desktop shell built with Quickshell |
| **[KoyukiPlay](https://github.com/deriana/koyukiplay)** | Native C++20 media playback & SIMD audio DSP engine *(this repo)* |
| **[KoyukiWatch](https://github.com/deriana/koyukiwatch)** | Local & multi-source desktop media app for anime, movies & music |
| **[KoyukiPet](https://github.com/deriana/koyukipet)** | Live2D AI desktop companion |
| **[KoyukiStudy](https://github.com/deriana/koyukistudy-fe)** · **[API](https://github.com/deriana/koyukistudy-be)** | Offline-first JLPT Japanese study app with Live2D AI sensei & VOICEVOX |
