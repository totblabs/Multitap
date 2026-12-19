#!/usr/bin/env bash
# 1280x720, 30 pictures a second, 4 seconds: red, green / blue, yellow quarters and a white square that walks.
set -euo pipefail
quarter() { echo "color=c=$1:s=640x360:r=30:d=4"; }
ffmpeg -hide_banner -loglevel error -y \
  -f lavfi -i "$(quarter 0xC02020)" -f lavfi -i "$(quarter 0x20A040)" -f lavfi -i "$(quarter 0x2040C0)" -f lavfi -i "$(quarter 0xD0C020)" \
  -f lavfi -i "color=c=white:s=80x80:r=30:d=4" \
  -filter_complex "[0][1]hstack[t];[2][3]hstack[b];[t][b]vstack[q];[q][4]overlay=x='40+mod(n*10\,1120)':y=320,format=yuv420p" \
  -c:v libx264 -profile:v main -preset veryfast -tune zerolatency -b:v 3M -x264-params "keyint=30:min-keyint=30:scenecut=0:bframes=0:repeat-headers=1:aud=1" \
  -f h264 "$1"
