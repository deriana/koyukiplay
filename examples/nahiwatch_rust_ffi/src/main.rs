mod ffi;

use std::ffi::{CStr, CString};
use std::ptr::NonNull;
use std::thread;
use std::time::Duration;

use ffi::{KoyukiEngine, KoyukiShaderMode, KoyukiStats};

/// Safe RAII Rust wrapper over the opaque `KoyukiEngine` C-ABI handle.
pub struct KoyukiPlayer {
    raw: NonNull<KoyukiEngine>,
}

impl KoyukiPlayer {
    pub fn new() -> Result<Self, &'static str> {
        let ptr = unsafe { ffi::koyuki_engine_create() };
        NonNull::new(ptr)
            .map(|raw| Self { raw })
            .ok_or("koyuki_engine_create returned null")
    }

    pub fn version() -> String {
        unsafe {
            let ptr = ffi::koyuki_version();
            if ptr.is_null() {
                "unknown".to_string()
            } else {
                CStr::from_ptr(ptr).to_string_lossy().into_owned()
            }
        }
    }

    pub fn open_file(&mut self, path: &str) -> Result<(), i32> {
        let c_path = CString::new(path).map_err(|_| -1)?;
        let rc = unsafe { ffi::koyuki_engine_open_file(self.raw.as_ptr(), c_path.as_ptr()) };
        if rc == 0 {
            Ok(())
        } else {
            Err(rc)
        }
    }

    pub fn play(&mut self) {
        unsafe { ffi::koyuki_engine_play(self.raw.as_ptr()) }
    }

    pub fn pause(&mut self) {
        unsafe { ffi::koyuki_engine_pause(self.raw.as_ptr()) }
    }

    pub fn seek_ns(&mut self, target_ns: i64) -> Result<(), i32> {
        let rc = unsafe { ffi::koyuki_engine_seek_ns(self.raw.as_ptr(), target_ns) };
        if rc == 0 { Ok(()) } else { Err(rc) }
    }

    pub fn set_night_mode(&mut self, enabled: bool) {
        unsafe { ffi::koyuki_engine_set_night_mode(self.raw.as_ptr(), u8::from(enabled)) }
    }

    pub fn set_shader_mode(&mut self, mode: KoyukiShaderMode) {
        unsafe { ffi::koyuki_engine_set_shader_mode(self.raw.as_ptr(), mode) }
    }

    pub fn stats(&self) -> KoyukiStats {
        let mut out = KoyukiStats::default();
        unsafe { ffi::koyuki_engine_get_stats(self.raw.as_ptr(), &mut out) };
        out
    }
}

impl Drop for KoyukiPlayer {
    fn drop(&mut self) {
        unsafe { ffi::koyuki_engine_destroy(self.raw.as_ptr()) }
    }
}

fn main() {
    let mut args = std::env::args().skip(1);
    let Some(path) = args.next() else {
        eprintln!("Usage: nahiwatch-koyuki-ffi <path/to/media.mkv>");
        std::process::exit(1);
    };

    println!("KoyukiPlay C-ABI v{}", KoyukiPlayer::version());

    let mut player = KoyukiPlayer::new().expect("failed to create KoyukiEngine");
    player.open_file(&path).expect("failed to open media file");
    player.set_night_mode(true);
    player.set_shader_mode(KoyukiShaderMode::Cas);
    player.play();

    thread::sleep(Duration::from_millis(500));
    let stats = player.stats();
    println!(
        "Stats: {:.3} fps | drift {:+.2} ms | hw={} | avx2={} | dropped={}",
        stats.fps,
        stats.av_drift_ms,
        stats.hw_decode_active,
        stats.simd_avx2_active,
        stats.dropped_frames
    );

    player.pause();
}
