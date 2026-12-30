#![allow(dead_code)]

use std::ffi::c_char;

#[repr(C)]
pub struct KoyukiEngine {
    _private: [u8; 0],
}

#[repr(C)]
#[derive(Debug, Copy, Clone, PartialEq, Eq)]
pub enum KoyukiShaderMode {
    Off = 0,
    Cas = 1,
    AnimeUpscale = 2,
}

#[repr(C)]
#[derive(Debug, Default, Copy, Clone)]
pub struct KoyukiStats {
    pub fps: f64,
    pub av_drift_ms: f64,
    pub gpu_pass_ms: f64,
    pub dropped_frames: u64,
    pub video_queue_fill: u32,
    pub audio_ring_fill_pct: u32,
    pub hw_decode_active: u8,
    pub simd_avx2_active: u8,
}

#[repr(C)]
#[derive(Debug, Copy, Clone, PartialEq, Eq)]
pub enum KoyukiPixelFormat {
    Yuv420p = 0,
    Yuv420p10 = 1,
    Nv12 = 2,
    P010 = 3,
}

/// Plane pointers stay valid until the next poll, open, or destroy call on the same engine.
#[repr(C)]
#[derive(Debug, Copy, Clone)]
pub struct KoyukiVideoFrame {
    pub pts_ns: i64,
    pub planes: [*const u8; 3],
    pub strides: [i32; 3],
    pub width: i32,
    pub height: i32,
    pub sample_aspect: f32,
    pub pixel_format: i32,
    pub color_space: i32,
    pub color_transfer: i32,
    pub full_range: u8,
}

#[repr(C)]
#[derive(Debug, Copy, Clone)]
pub struct KoyukiSubtitleImage {
    pub rgba: *const u8,
    pub width: u32,
    pub height: u32,
    pub generation: u64,
}

extern "C" {
    pub fn koyuki_version() -> *const c_char;
    pub fn koyuki_engine_create() -> *mut KoyukiEngine;
    pub fn koyuki_engine_destroy(engine: *mut KoyukiEngine);
    pub fn koyuki_engine_open_file(engine: *mut KoyukiEngine, utf8_path: *const c_char) -> i32;
    pub fn koyuki_engine_play(engine: *mut KoyukiEngine);
    pub fn koyuki_engine_pause(engine: *mut KoyukiEngine);
    pub fn koyuki_engine_seek_ns(engine: *mut KoyukiEngine, target_ns: i64) -> i32;
    pub fn koyuki_engine_set_audio_track(engine: *mut KoyukiEngine, track_index: i32) -> i32;
    pub fn koyuki_engine_set_sub_track(engine: *mut KoyukiEngine, track_index: i32) -> i32;
    pub fn koyuki_engine_set_volume(engine: *mut KoyukiEngine, volume: f64);
    pub fn koyuki_engine_set_night_mode(engine: *mut KoyukiEngine, enabled: u8);
    pub fn koyuki_engine_set_shader_mode(engine: *mut KoyukiEngine, mode: KoyukiShaderMode);
    pub fn koyuki_engine_poll_video_frame(
        engine: *mut KoyukiEngine,
        out_frame: *mut KoyukiVideoFrame,
    ) -> i32;
    pub fn koyuki_engine_render_subtitles(
        engine: *mut KoyukiEngine,
        width: u32,
        height: u32,
        out_image: *mut KoyukiSubtitleImage,
    ) -> i32;
    pub fn koyuki_engine_get_stats(engine: *const KoyukiEngine, out_stats: *mut KoyukiStats);
}
