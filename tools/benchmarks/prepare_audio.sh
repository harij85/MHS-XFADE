#!/usr/bin/env bash
# Converts the 44.1 kHz benchmark sources to 48 kHz / 24-bit, locally, with macOS afconvert
# (highest-quality "bats" sample-rate converter). Output goes to benchmarks/audio/ (git-ignored).
# Timestamps in seconds are unchanged by the conversion, so reference analysis times still apply.
set -euo pipefail

root="$(cd "$(dirname "$0")/../.." && pwd)"
out="$root/benchmarks/audio"
mkdir -p "$out"

convert() {
  local src="$1" dst="$out/$2"
  afconvert -f WAVE -d LEI24@48000 --src-complexity bats -r 127 "$src" "$dst"
  echo "$2  $(shasum -a 256 "$dst" | cut -d' ' -f1)"
}

convert "$root/Material/TRACK WAVS/3) HELIX.wav" helix_48k.wav
convert "$root/Material/sonic-annotator-1.7.0-macos/B.wav" momentum_48k.wav
