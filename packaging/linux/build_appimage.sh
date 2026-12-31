#!/usr/bin/env bash
# Builds build/package/KoyukiPlay-<version>-x86_64.AppImage from an existing Release build.
#   build_appimage.sh <build folder> <FFmpeg folder>
# Needs linuxdeploy and linuxdeploy-plugin-appimage in PATH.
set -euo pipefail
build=$(realpath "$1")
ffmpeg=$(realpath "$2")
root=$(realpath "$(dirname "$0")/../..")
version=$(grep -oPm1 '^\s+VERSION \K[0-9]+\.[0-9]+\.[0-9]+' "$root/CMakeLists.txt")
output=$root/build/package
app=$output/AppDir
rm -rf "$app"
mkdir -p "$app"

install -Dm755 "$build/koyukiplay" "$app/usr/bin/koyukiplay"

licenses=$app/usr/share/licenses/koyukiplay
mkdir -p "$licenses"
cp "$root/packaging/THIRD_PARTY.txt" "$licenses/"
cp "$root/LICENSE" "$licenses/KoyukiPlay.txt"
cp "$ffmpeg/LICENSE.txt" "$licenses/FFmpeg.txt"
cp "$build/_deps/sdl3-src/LICENSE.txt" "$licenses/SDL3.txt"
cp "$build/_deps/imgui-src/LICENSE.txt" "$licenses/Dear ImGui.txt"
cp "$build/_deps/volk-src/LICENSE.md" "$licenses/volk.txt"
cp "$build/_deps/miniaudio-src/LICENSE" "$licenses/miniaudio.txt"

cd "$output"
export LD_LIBRARY_PATH="$ffmpeg/lib"
export LDAI_OUTPUT="KoyukiPlay-$version-x86_64.AppImage"
# linuxdeploy also copies the license of every system library that it adds.
linuxdeploy --appdir "$app" \
    --desktop-file "$root/packaging/linux/koyukiplay.desktop" \
    --icon-file "$root/assets/logo/koyukiplay.svg" \
    --output appimage
find "$app/usr/lib" "$app/usr/share" -type f | sort
rm -rf "$app"
ls -l "$LDAI_OUTPUT"
