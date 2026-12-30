# `nahiwatch` Rust FFI Example

Minimal safe Rust wrapper demonstrating how to embed `koyukiplay.dll` / `libkoyukiplay.so` using the stable `include/koyukiplay/c_api.h` C-ABI.

## Windows (MSVC Release)

```powershell
$env:KOYUKIPLAY_LIB_DIR = "..\..\build\windows-msvc-release"
$env:PATH = "..\..\build\windows-msvc-release;$env:PATH"
cargo run -- "path\to\media.mkv"
```

## Linux

```bash
KOYUKIPLAY_LIB_DIR=../../build/linux-clang-release \
LD_LIBRARY_PATH=../../build/linux-clang-release \
cargo run -- /path/to/media.mkv
```
