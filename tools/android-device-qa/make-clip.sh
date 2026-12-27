#!/usr/bin/env bash
# A moving test picture: red, green / blue, yellow quarters and a white square that walks across once; 30 pictures a second, 4 seconds.
#   make-clip.sh <clip.h264> [width] [height]
set -euo pipefail
w=${2:-1280}; h=${3:-720}; left=$((w / 4 * 2)); top=$((h / 4 * 2)); s=$(((w < h ? w : h) / 18 * 2))
part() { echo "color=c=$1:s=$2x$3:r=30:d=4"; }
ffmpeg -hide_banner -loglevel error -y \
  -f lavfi -i "$(part 0xC02020 $left $top)" -f lavfi -i "$(part 0x20A040 $((w - left)) $top)" \
  -f lavfi -i "$(part 0x2040C0 $left $((h - top)))" -f lavfi -i "$(part 0xD0C020 $((w - left)) $((h - top)))" \
  -f lavfi -i "$(part white $s $s)" \
  -filter_complex "[0][1]hstack[t];[2][3]hstack[b];[t][b]vstack[q];[q][4]overlay=x='mod((n+2)*$((w / 128))\,$((w - s)))':y=$(((h - s) / 2)),format=yuv420p" \
  -c:v libx264 -profile:v main -preset ultrafast -tune zerolatency -b:v 4M -x264-params "keyint=30:min-keyint=30:scenecut=0:bframes=0:repeat-headers=1:aud=1" \
  -f h264 "$1"
