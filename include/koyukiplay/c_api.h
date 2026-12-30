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

/*
 * Opaque handle to a KoyukiPlay playback engine instance. Calls on one engine may come from
 * different threads, except koyuki_engine_destroy, which must be the last call.
 */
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

typedef enum KoyukiPixelFormat {
    KOYUKI_PIXEL_YUV420P = 0,   /* 8-bit, 3 planes: Y, U, V */
    KOYUKI_PIXEL_YUV420P10 = 1, /* 10-bit in the low bits of uint16, 3 planes: Y, U, V */
    KOYUKI_PIXEL_NV12 = 2,      /* 8-bit, 2 planes: Y, interleaved UV */
    KOYUKI_PIXEL_P010 = 3       /* 10-bit in the high bits of uint16, 2 planes: Y, interleaved UV */
} KoyukiPixelFormat;

typedef enum KoyukiColorSpace {
    KOYUKI_COLOR_BT709 = 0,
    KOYUKI_COLOR_BT2020 = 1,
    KOYUKI_COLOR_BT601 = 2
} KoyukiColorSpace;

typedef enum KoyukiColorTransfer {
    KOYUKI_TRANSFER_SDR = 0,
    KOYUKI_TRANSFER_PQ = 1,
    KOYUKI_TRANSFER_HLG = 2
} KoyukiColorTransfer;

/* Decoded picture in CPU memory. Unused planes are NULL with stride 0; strides are in bytes. */
typedef struct KoyukiVideoFrame {
    int64_t pts_ns;
    const uint8_t* planes[3];
    int32_t strides[3];
    int32_t width;
    int32_t height;
    float sample_aspect;    /* Pixel width / height; display width = width * sample_aspect */
    int32_t pixel_format;   /* KoyukiPixelFormat */
    int32_t color_space;    /* KoyukiColorSpace */
    int32_t color_transfer; /* KoyukiColorTransfer */
    uint8_t full_range;     /* 0: limited (TV) range, 1: full (PC) range */
} KoyukiVideoFrame;

/* Subtitles for the current time as premultiplied RGBA8, tightly packed (stride = width * 4). */
typedef struct KoyukiSubtitleImage {
    const uint8_t* rgba;
    uint32_t width;
    uint32_t height;
    uint64_t generation; /* Changes whenever the pixels change; skip the upload if it did not. */
} KoyukiSubtitleImage;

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

/*
 * Volume from 0.0 (silent) through 1.0 (as in the file) to 1.25. Values outside are clamped, NaN is
 * ignored. The change glides over 10 ms, and the setting is kept when another file is opened.
 */
KOYUKI_API void koyuki_engine_set_volume(KoyukiEngine* engine, double volume);

/* Audio DSP & GPU shader controls. */
KOYUKI_API void koyuki_engine_set_night_mode(KoyukiEngine* engine, uint8_t enabled);
KOYUKI_API void koyuki_engine_set_shader_mode(KoyukiEngine* engine, KoyukiShaderMode mode);

/*
 * Video output. Call once per display refresh. Returns 1 and fills out_frame when a new picture is
 * due, 0 when the previous one should stay on screen, or a negative error code. After a seek the
 * new picture is returned even while paused. The planes stay valid until the next
 * koyuki_engine_poll_video_frame, koyuki_engine_open_file, or koyuki_engine_destroy call.
 *
 * Hosts that only want audio may ignore this function: pictures that are not fetched are dropped
 * on schedule.
 */
KOYUKI_API int koyuki_engine_poll_video_frame(KoyukiEngine* engine, KoyukiVideoFrame* out_frame);

/*
 * Renders the active subtitle track for the current time into a width x height image that covers
 * the video picture. Returns 1 when subtitles are visible, 0 when there is nothing to draw, or a
 * negative error code. The pixels stay valid until the next call on this engine other than
 * koyuki_engine_get_stats.
 */
KOYUKI_API int koyuki_engine_render_subtitles(KoyukiEngine* engine,
                                              uint32_t width,
                                              uint32_t height,
                                              KoyukiSubtitleImage* out_image);

/* Snapshot real-time engine telemetry (null-safe). */
KOYUKI_API void koyuki_engine_get_stats(const KoyukiEngine* engine, KoyukiStats* out_stats);

#ifdef __cplusplus
} /* extern "C" */
#endif

#endif /* KOYUKIPLAY_C_API_H */
