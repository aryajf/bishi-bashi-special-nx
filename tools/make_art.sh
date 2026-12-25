#!/usr/bin/env bash
# Gambar/musik menu dan ikon NRO dari file asli di root repo. Perlu ImageMagick.
set -euo pipefail
cd "$(dirname "$0")/.."
mkdir -p assets/menu
convert main-menu.png -resize '1920x1080!' -strip -interlace none -quality 93 assets/menu/background.jpg
cp main-menu.mp3 assets/menu/music.mp3
convert cover-art.png -resize '256x256!' -strip -interlace none -quality 92 switch/icon.jpg
