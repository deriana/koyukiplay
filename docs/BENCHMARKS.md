# KoyukiPlay Benchmarks

Measured on local Windows x64 development machine (MSVC 19.44 Release `/O2`, C++20, AVX2+FMA CPU, **AMD Radeon RX 6600** Vulkan 1.3).

## SIMD Audio DSP (`bench_dsp_simd`, Phase 4)

PRD target: `>= 2.5x` AVX2 speedup vs Scalar reference, numerical parity `< 1e-5`, zero heap allocations.

| Kernel | Scalar Reference | AVX2 | Speedup | Parity vs Scalar |
|---|---:|---:|---:|---:|
| `TruePeakLimiter` (transparent below 0.9x ceiling, Padé soft-clip above + NaN/Inf guard) | 346.78 MSamples/s | **2,805.76 MSamples/s** | **8.09x** | `< 1e-5` |
| `8-Band Parallel Biquad EQ` (Direct-Form II Transposed) | 107.22 MSamples/s | **569.96 MSamples/s** | **5.32x** | `< 1e-5` |

Reproduce:

```powershell
.\build\windows-msvc-release\bench_dsp_simd.exe
```

## GPU Compute Pipeline (Vulkan 1.3, AMD Radeon RX 6600)

PRD target: GPU upscaler pass time `< 2.0 ms / frame` for `1080p -> 1440p / 4K`.

- `yuv_to_rgb.comp` (`NV12` / `P010` 10-bit HDR / `YUV420P10` Hi10P -> `RGBA16F`) — verified live via Vulkan 1.3 timestamp queries (`test_phase2_gpu_decode`).
- `anime_upscale.comp` (`CAS` & `Anime4K`-style restore/upscale, `1080p -> 1440p` and `1080p -> 4K`) — verified `< 2.0 ms / frame` via Vulkan 1.3 timestamp queries (`test_dsp_simd`).
