# KoyukiPlay Architecture

This document summarizes the low-level concurrency invariants, memory layouts, synchronization barriers, and cross-platform boundaries implemented in `koyukiplay`.

## 1. Five Isolated Thread Domains

1. **Main / Render Thread (`src/app/player_app.cpp`, `src/gpu/vulkan_renderer.cpp`):**
   - Owns SDL3 event loop, `VulkanRenderer`, `AssRenderer` (`libass`), `FramePacer`, and the Dear ImGui interface.
   - Polls decoded video frames from the lock-free SPSC video slot queue (`ready_video_slots_`) and evaluates `AvSynchronizer` against `MediaClock::now_ns()`.
   - Zero mutexes on the render path.
2. **Demuxer Thread (`src/demux/media_source.cpp`):**
   - Reads packets ahead from disk via FFmpeg `libavformat` into bounded packet queues (`32 MB` video, `8 MB` audio, `8 MB` subtitle; a full subtitle queue drops its oldest packets instead of blocking).
   - Owns `seek_epoch` generation increments and emits `Flush` control markers atomically on seek or track switch. Each marker carries the seek target, and both decoders discard everything before it, so seeks are exact rather than keyframe-aligned.
   - Sends a `Starved` marker when the next audio packet lies behind more video than the queue can hold (audio that starts late, ends early, or has a gap).
3. **Video Decoder Thread (`src/decode/video_decoder.cpp`, `src/decode/hw_context.cpp`):**
   - Runs zero-copy `D3D11VA` (Windows) or `VA-API` (Linux), with automatic fallback to multi-thread SW decode (`FF_THREAD_FRAME | FF_THREAD_SLICE`) for codecs unsupported in hardware (such as H.264 10-bit `Hi10P`).
   - Borrows pre-allocated `VideoFrame` slots from the lock-free ABA-safe `FramePool<VideoFrame>` and publishes slot indices into `ready_video_slots_`.
4. **Audio Decoder Thread (`src/decode/audio_decoder.cpp`):**
   - Decodes audio streams and normalizes arbitrary layouts/formats (including 5.1/7.1 downmix) via `SwrContext` into interleaved `float32` stereo PCM pushed into `SpscRingBuffer<float, 65536>`, preceded by an `AudioSegment` whenever the timeline changes (seek, speed change, gap).
5. **OS Real-Time Audio Callback Thread (`src/audio/wasapi_sink.cpp`, `src/dsp/dsp_chain.cpp`):**
   - Driven by native event-driven **WASAPI** (MMCSS `"Pro Audio"`) on Windows or **PipeWire/ALSA** (`miniaudio` fallback) on Linux.
   - Strictly `noexcept`, **zero heap allocations, zero mutexes, zero blocking syscalls**.
   - Pops PCM from `SpscRingBuffer`, runs `dsp::DspChain` (`NightModeDRC` -> `VoiceClarity` -> `ParametricEQ` -> `Volume` -> `TruePeakLimiter`), and advances `MediaClock::advance_samples(frames)`.
   - Applies each `AudioSegment` exactly when playback reaches its first sample. The clock therefore describes what is audible, not what has been decoded. It is the only thread that writes `MediaClock` during playback.
   - Files without audio use `sync::WallClock` on the render thread instead. Without a usable device, `SilentAudioSink` drives the callback in real time.

## 2. Lock-Free Memory Ordering

- **`SpscRingBuffer<T, Capacity>` (`src/core/spsc_ring_buffer.hpp`):**
  - Monotonic `write_pos_` and `read_pos_` on isolated 64-byte cache lines (`alignas(64)`).
  - Producer reads `read_pos_` with `memory_order_acquire`, copies payload, then publishes `write_pos_` with `memory_order_release`.
  - Consumer reads `write_pos_` with `memory_order_acquire`, copies payload, then publishes `read_pos_` with `memory_order_release`.
- **`FramePool<T>` (`src/core/frame_pool.hpp`):**
  - 64-bit tagged freelist head `(uint32_t aba_tag << 32) | uint32_t slot_index` with atomic `Slot::next` to guarantee ABA safety and TSan-clean concurrent `acquire()`/`release()`.
- **`MediaClock` (`src/core/media_clock.cpp`):**
  - Wait-free master audio clock: `now_ns() = max(base_pts_ns, current_pts_ns - hw_latency_ns * speed)`.
  - Audio thread accumulates exact sub-nanosecond fractional remainder to keep drift `< 1 µs` over multi-hour 44.1 kHz / 48 kHz playback.

## 3. Vulkan 1.3 Rendering & Synchronization2 Barriers

All image transitions use core Vulkan 1.3 `vkCmdPipelineBarrier2` and dynamic rendering (`vkCmdBeginRendering`):

1. **Plane Upload / Zero-Copy Bind:**
   - **Zero-Copy Windows Path (`D3D11VA` ↔ Vulkan):** `HwContext` copies decoder slice VRAM→VRAM into one shared `ID3D11Texture2D` per `FramePool` slot (`D3D11_RESOURCE_MISC_SHARED_NTHANDLE`); `VulkanRenderer` imports each NT handle once via `VK_KHR_external_memory_win32` and binds plane 0 (`R8`/`R16`) + plane 1 (`R8G8`/`R16G16`) views directly.
   - **SW / Hi10P Path:** Pre-allocated persistently mapped staging ring copies `YUV420P8`, `YUV420P10`, `NV12`, or `P010` planes to device-local images (`TRANSFER_DST_OPTIMAL` -> `SHADER_READ_ONLY_OPTIMAL`).
2. **Color & HDR Pass (`shaders/yuv_to_rgb.comp`):**
   - Transitions active `RGBA16F` target `SHADER_READ_ONLY_OPTIMAL` -> `GENERAL`, runs `16×16` compute dispatch (BT.601/BT.709/BT.2020 + PQ/HLG ACES tone-mapping), transitions back to `SHADER_READ_ONLY_OPTIMAL`.
3. **Optional Sharpening / Upscaling Pass (`shaders/anime_upscale.comp`):**
   - Mode `Off`: skipped (0 ms).
   - Mode `CAS`: FidelityFX-style Contrast Adaptive Sharpening (safe for live-action films and anime).
   - Mode `AnimeUpscale`: Sobel edge-guided line restoration + CAS upscale to display resolution (`< 2.0 ms/frame` on 1080p→4K).
4. **Dynamic Rendering Present Pass:**
   - Swapchain image `UNDEFINED` -> `COLOR_ATTACHMENT_OPTIMAL`.
   - Fullscreen triangle (`present.vert` / `present.frag`) with letterbox and optional temporal frame interpolation (`mix(prev, curr, blend_alpha)`).
   - GPU premultiplied-alpha subtitle overlay (`subtitle_blend.frag`), rendered at the size of the letterboxed picture and aligned with it.
   - Dear ImGui draw data (`ImGui_ImplVulkan_RenderDrawData`).
   - Swapchain image `COLOR_ATTACHMENT_OPTIMAL` -> `PRESENT_SRC_KHR`.

## 4. Player Application (`src/app/`)

- `PlayerApp` owns the window and runs one loop: events, session, picture, UI, present. Keys, buttons, and menus all become a `Command` (`commands.hpp`) that `PlayerApp::run_command` carries out. The UI reads a `UiView` and answers with an `ActionList`; the actions run after the frame has been handed over, because opening another file takes back every picture the frame used.
- `PlayerSession` is the state machine (empty, playing, paused, ended, failed) and the only owner of `PlaybackEngine`. Before a file is closed, the renderer waits for the GPU and forgets its pictures.
- `VideoView` tells the renderer which edges of the window are taken by bars and panels, and the aspect ratio and zoom to use.
- **Subtitle files** are read completely by `demux::read_subtitle_file` and appear as extra tracks after those of the media file. While one is shown, subtitle packets from the demuxer are ignored.
- **Audio delay** is added to the timestamps in the audio decoder thread, per `AudioTimeline`, so the clock keeps describing what is heard. A change seeks to the current position; the demuxer then starts further back by the delay. The packet queues are large enough to hold two seconds of lead.
- **Single steps** present the next queued picture while the clock stands still. `play()` first seeks the sound to the picture that was reached.
- **Pictures above the seek bar** come from `Thumbnailer`: a thread with its own FFmpeg context that decodes key frames only, keeps the last 64, and serves the newest request. The main thread takes its mutex only while a picture is expected.
- Settings and history are plain text files, replaced atomically. Damaged or unknown lines are skipped.

## 5. Public C-ABI (`include/koyukiplay/c_api.h`)

- `koyukiplay.dll` / `libkoyukiplay.so` exports strictly `koyuki_*` C99 symbols (`-fvisibility=hidden` on Linux, explicit `__declspec(dllexport)` on Windows).
- Every C-ABI entry point validates null pointers and traps C++ exceptions so exceptions never unwind across FFI boundaries (e.g. Rust `nahiwatch`).
- Calls on one engine are serialized by a mutex, so hosts may use several threads.
- `koyuki_engine_poll_video_frame` returns decoded planes in CPU memory and `koyuki_engine_render_subtitles` a premultiplied RGBA8 image. If a host does not poll for 250 ms, an internal thread drops pictures on schedule so audio keeps playing.
