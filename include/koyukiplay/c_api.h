#ifndef KOYUKIPLAY_C_API_H
#define KOYUKIPLAY_C_API_H

#include <stdint.h>

#if defined(_WIN32)
#if defined(KOYUKI_BUILDING_DLL)
#define KOYUKI_API __declspec(dllexport)
#elif defined(KOYUKI_SHARED)
#define KOYUKI_API __declspec(dllimport)
#else
#define KOYUKI_API
#endif
#elif defined(__GNUC__) || defined(__clang__)
#define KOYUKI_API __attribute__((visibility("default")))
#else
#define KOYUKI_API
#endif

#ifdef __cplusplus
extern "C" {
#endif

/* Opaque handle to a KoyukiPlay playback engine instance. */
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

/* Returns semantic version string (e.g. "0.1.0"). */
KOYUKI_API const char* koyuki_version(void);

/* Lifecycle: create/destroy engine instance. Destroy is null-safe. */
KOYUKI_API KoyukiEngine* koyuki_engine_create(void);
KOYUKI_API void          koyuki_engine_destroy(KoyukiEngine* engine);

/* Media control: functions returning int return 0 on success, non-zero error code on failure. */
KOYUKI_API int  koyuki_engine_open_file(KoyukiEngine* engine, const char* utf8_path);
KOYUKI_API void koyuki_engine_play(KoyukiEngine* engine);
KOYUKI_API void koyuki_engine_pause(KoyukiEngine* engine);
KOYUKI_API int  koyuki_engine_seek_ns(KoyukiEngine* engine, int64_t target_ns);

/* Track switching: pass -1 to koyuki_engine_set_sub_track to disable subtitles. */
KOYUKI_API int koyuki_engine_set_audio_track(KoyukiEngine* engine, int32_t track_index);
KOYUKI_API int koyuki_engine_set_sub_track(KoyukiEngine* engine, int32_t track_index);

/* Audio DSP & GPU shader controls. */
KOYUKI_API void koyuki_engine_set_night_mode(KoyukiEngine* engine, uint8_t enabled);
KOYUKI_API void koyuki_engine_set_shader_mode(KoyukiEngine* engine, KoyukiShaderMode mode);

/* Snapshot real-time engine telemetry (lock-free, null-safe). */
KOYUKI_API void koyuki_engine_get_stats(const KoyukiEngine* engine, KoyukiStats* out_stats);

#ifdef __cplusplus
} /* extern "C" */
#endif

#endif /* KOYUKIPLAY_C_API_H */
