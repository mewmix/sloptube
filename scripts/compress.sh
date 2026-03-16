#!/usr/bin/env bash
set -euo pipefail

if [[ $# -lt 2 ]]; then
  echo "usage: $0 <input> <output> [crf] [preset]" >&2
  exit 1
fi

in="$1"
out="$2"
crf="${3:-32}"
preset="${4:-veryfast}"

mkdir -p "$(dirname "$out")"

ffmpeg -y -i "$in" \
  -c:v libx264 -preset "$preset" -crf "$crf" \
  -c:a aac -b:a 96k \
  -movflags +faststart \
  "$out"

echo "compressed: $out"
