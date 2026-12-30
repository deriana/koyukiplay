use std::env;

fn main() {
    // Point KOYUKIPLAY_LIB_DIR to the folder containing koyukiplay.lib / libkoyukiplay.so.
    if let Ok(lib_dir) = env::var("KOYUKIPLAY_LIB_DIR") {
        println!("cargo:rustc-link-search=native={lib_dir}");
    }
    println!("cargo:rustc-link-lib=dylib=koyukiplay");
    println!("cargo:rerun-if-env-changed=KOYUKIPLAY_LIB_DIR");
}
