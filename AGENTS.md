# AGENTS.md — Operational Guide for KoyukiPlay (`koyukiplay`)

Read `docs/PRD.md` first — it is the single source of truth for architecture, performance invariants, module contracts, and phased Definition of Done (DoD).

## Non-Negotiable Invariants

1. **Zero Heap Allocation in Hot Paths:** Never allocate (`new`, `malloc`, growing `std::vector`, dynamic `std::string`, or synchronous logging) inside the Audio Callback Thread or per-frame Vulkan Render Loop.
2. **Strict Lock-Free Audio Path:** No `std::mutex`, `std::condition_variable`, or blocking syscalls in the audio callback. Communicate via `koyuki::core::SpscRingBuffer<T, Capacity>` using `acquire`/`release` ordering and `alignas(64)` cache-line isolation.
3. **Strict RAII for C Handles:** Wrap every FFmpeg, `libass`, SDL3, and Vulkan handle in RAII (`std::unique_ptr` with custom deleter or move-only wrapper).
4. **No Exceptions in Engine Core:** Use `koyuki::core::Result<T, Error>` instead of throwing in engine core and hot paths.
5. **Zero Warnings Policy:** Code must compile cleanly with C++20 under `/W4 /permissive-` (MSVC) and `-Wall -Wextra -Wpedantic` (Clang/GCC).

## Dependency Boundaries

- `src/core/` and `src/dsp/` **must never** include FFmpeg, SDL3, or Vulkan headers so they remain instantly buildable and testable in isolation.
- Do not write video/audio codec decoders from scratch (use FFmpeg C API).
- Local files only — no streaming, DLNA, torrent, scraping, transcoding, Electron, or Qt.

## Workflow Rules

1. **Verify toolchain before assuming paths:** Check compiler, CMake, Ninja, Vulkan SDK, and native library locations first.
2. **Work strictly phase-by-phase:** Do not start Phase N+1 until all Phase N DoD checks pass.
3. **Scalar reference for every SIMD kernel:** Every AVX2/SSE4.2 routine must have a Scalar reference and a Catch2 numerical accuracy test (`< 1e-5` diff, no `NaN`/`Inf`).
4. **High-value comments only:** Document memory ordering invariants, Vulkan synchronization barriers, or DSP math constants — omit redundant descriptive comments.
