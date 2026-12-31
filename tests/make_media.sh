#!/usr/bin/env bash
# Makes the larger test files, which are not in git, in tests/media. Needs ffmpeg with libx264,
# libx265 and libopus.
set -euo pipefail
cd "$(dirname "$0")"
mkdir -p media
cd media

ff() { ffmpeg -hide_banner -loglevel error -nostdin -y "$@"; }
picture() { echo "testsrc2=s=1920x1080:r=$1:d=$2"; }
tone() { echo "sine=f=$1:r=48000:d=$2"; }
quiet=(-x265-params log-level=error)

ff -f lavfi -i "$(picture 24 5)" -f lavfi -i "$(tone 440 5)" \
    -c:v libx264 -preset ultrafast -pix_fmt yuv420p -c:a aac -ac 2 phase1_1080p_h264_aac.mkv
ff -f lavfi -i "$(picture 24 4)" -f lavfi -i "$(tone 440 4)" \
    -c:v libx265 -preset ultrafast "${quiet[@]}" -pix_fmt yuv420p -c:a libopus -ac 2 \
    phase1_1080p_hevc_opus.mkv
ff -f lavfi -i "$(picture 24 3)" -f lavfi -i "$(tone 440 3)" \
    -c:v libx264 -preset ultrafast -profile:v high10 -pix_fmt yuv420p10le \
    -colorspace bt709 -color_primaries bt709 -color_trc bt709 -c:a aac -ac 2 phase2_h264_hi10p.mkv
ff -f lavfi -i "$(picture 24 3)" -f lavfi -i "$(tone 440 3)" \
    -c:v libx265 -preset ultrafast -pix_fmt yuv420p10le \
    -x265-params log-level=error:colorprim=bt2020:transfer=smpte2084:colormatrix=bt2020nc \
    -c:a libopus -ac 2 \
    phase2_hevc_10bit_p010.mkv

cat > chapters.ffmeta <<'EOF'
;FFMETADATA1
[CHAPTER]
TIMEBASE=1/1000
START=0
END=2000
title=Cold Open

[CHAPTER]
TIMEBASE=1/1000
START=2000
END=4000
title=Opening (OP)

[CHAPTER]
TIMEBASE=1/1000
START=4000
END=6000
title=Episode Part A
EOF

subtitles() { # colour, then the three lines
    cat <<EOF
[Script Info]
ScriptType: v4.00+
PlayResX: 1920
PlayResY: 1080

[V4+ Styles]
Format: Name, Fontname, Fontsize, PrimaryColour, SecondaryColour, OutlineColour, BackColour, Bold, Italic, Underline, StrikeOut, ScaleX, ScaleY, Spacing, Angle, BorderStyle, Outline, Shadow, Alignment, MarginL, MarginR, MarginV, Encoding
Style: Default,Arial,68,$1,&H0000A5FF,&H00101010,&H80000000,-1,0,0,0,100,100,0,0,1,4,2,2,40,40,40,1

[Events]
Format: Layer, Start, End, Style, Name, MarginL, MarginR, MarginV, Effect, Text
Dialogue: 0,0:00:00.00,0:00:02.00,Default,,0,0,0,,$2
Dialogue: 0,0:00:02.00,0:00:04.00,Default,,0,0,0,,$3
Dialogue: 0,0:00:04.00,0:00:06.00,Default,,0,0,0,,$4
EOF
}
subtitles '&H00FFFFFF' '{\k25}Ko{\k25}yu{\k30}kiPlay Fansub Test (ENG)' \
    '{\pos(960,160)\b1}Opening Theme Karaoke' 'Episode Part A Dialogue' > sub_eng.ass
subtitles '&H00FFF0B0' 'Uji Subtitle Fansub KoyukiPlay (IND)' \
    'Lagu Pembuka Anime' 'Dialog Bagian A' > sub_ind.ass

ff -f lavfi -i "$(picture 24000/1001 6)" -f lavfi -i "$(tone 440 6)" -f lavfi -i "$(tone 660 6)" \
    -i sub_eng.ass -i sub_ind.ass -i chapters.ffmeta \
    -map 0 -map 1 -map 2 -map 3 -map 4 -map_metadata 5 -map_chapters 5 \
    -c:v libx264 -preset ultrafast -pix_fmt yuv420p \
    -c:a:0 aac -ac:a:0 2 -c:a:1 libopus -c:s ass \
    -metadata:s:a:0 language=jpn -metadata:s:a:0 title=Japanese \
    -metadata:s:a:1 language=eng -metadata:s:a:1 title=English \
    -metadata:s:s:0 language=eng -metadata:s:s:0 "title=English Fansub" \
    -metadata:s:s:1 language=ind -metadata:s:s:1 title=Indonesian \
    -disposition:v:0 0 -disposition:a:0 0 -disposition:a:1 0 \
    -disposition:s:0 default -disposition:s:1 0 phase3_anime_chapters_dual_ass.mkv
