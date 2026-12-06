#!/usr/bin/env bash
# Regenerate the Vamp reference CSVs for the five test tracks from their 48 kHz files, in parallel.
# The audio is local only (Material/ and benchmarks/audio/ are git-ignored); see CLAUDE.md
# "Source material". HELIX and MOMENTUM need tools/benchmarks/prepare_audio.sh first.
# Usage: regenerate_all.sh   (REFERENCE_DIR overrides the output folder)
set -euo pipefail
here="$(cd "$(dirname "$0")" && pwd)"
root="$(cd "$here/../.." && pwd)"
declare -a pairs=(
  "split|$root/Material/TRACK WAVS/1) SPLIT.wav"
  "terrain|$root/Material/TRACK WAVS/2) TERRAIN.wav"
  "helix|$root/benchmarks/audio/helix_48k.wav"
  "hybrid|$root/Material/sonic-annotator-1.7.0-macos/A.wav"
  "momentum|$root/benchmarks/audio/momentum_48k.wav"
)
pids=()
for p in "${pairs[@]}"; do
  slug="${p%%|*}"; audio="${p#*|}"
  [[ -f "$audio" ]] || { echo "missing audio for $slug: $audio" >&2; exit 1; }
  "$here/run_reference.sh" "$audio" "$slug" &
  pids+=($!)
done
status=0
for pid in "${pids[@]}"; do wait "$pid" || status=1; done
exit $status
