#!/usr/bin/env bash
# A desktop's screen as the small picture its Host gives of it (thumbnail-capture-v1): the test clip's quarters the other way
# round (yellow, blue / green, red), so that it is never taken for the stream itself.
#   make-picture.sh <picture.jpg> [width] [height]
set -euo pipefail
w=${2:-320}; h=${3:-180}; left=$((w / 2)); top=$((h / 2))
part() { echo "color=c=$1:s=$2x$3:r=1:d=1"; }
ffmpeg -hide_banner -loglevel error -y \
  -f lavfi -i "$(part 0xD0C020 $left $top)" -f lavfi -i "$(part 0x2040C0 $((w - left)) $top)" \
  -f lavfi -i "$(part 0x20A040 $left $((h - top)))" -f lavfi -i "$(part 0xC02020 $((w - left)) $((h - top)))" \
  -filter_complex "[0][1]hstack[t];[2][3]hstack[b];[t][b]vstack,format=yuvj420p" -frames:v 1 -q:v 3 -f mjpeg "$1"
