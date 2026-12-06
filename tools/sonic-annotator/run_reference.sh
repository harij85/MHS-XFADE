#!/usr/bin/env bash
# Offline reference analysis: runs every transform in transforms.txt on one track, locally.
# Usage: run_reference.sh <audio.wav> <slug>
# Writes $REFERENCE_DIR/<slug>/<slug>_vamp_<lib>_<plugin>_<output>.csv and a run log
# (REFERENCE_DIR defaults to benchmarks/reference). Use the 48 kHz file: Live runs at 48 kHz.
#
# Each transform runs in its own Sonic Annotator call. Several outputs of one plugin in a single
# call share one plugin instance, and Sonic Annotator then mislabelled outputs (aubiotempo's tempo
# file held beats; bbc-rhythm's tempo file held its onset curve). One call per transform costs a
# re-decode (~0.3 s per track) and removes that failure mode.
set -euo pipefail

here="$(cd "$(dirname "$0")" && pwd)"
root="$(cd "$here/../.." && pwd)"
sa="${SONIC_ANNOTATOR:-$root/Material/sonic-annotator-1.7.0-macos/sonic-annotator}"

audio="$1"
slug="$2"
out="${REFERENCE_DIR:-$root/benchmarks/reference}/$slug"
mkdir -p "$out"

# Symlink under the slug so output files are named <slug>_vamp_..., not after the source filename.
link_dir="$(mktemp -d)"
trap 'rm -rf "$link_dir"' EXIT
ln -s "$(cd "$(dirname "$audio")" && pwd)/$(basename "$audio")" "$link_dir/$slug.wav"

: > "$out/run.log"
missing=0
while IFS= read -r id; do
  [[ -z "$id" || "$id" == \#* ]] && continue
  echo "== $id" >> "$out/run.log"
  "$sa" -d "$id" -w csv --csv-basedir "$out" --csv-force "$link_dir/$slug.wav" \
    2>&1 | tr '\r' '\n' | grep -v '^Decoding' >> "$out/run.log" || true
  # A plugin can initialise fine yet emit no features (BeatRoot does this on some tracks), and then
  # no CSV is written. Report those so a missing reference is never mistaken for a valid one.
  IFS=: read -r _ lib plugin output <<< "$id"
  if [[ ! -s "$out/${slug}_vamp_${lib}_${plugin}_${output}.csv" ]]; then
    echo "WARNING: $slug: no output from $id" >&2
    missing=$((missing + 1))
  fi
done < "$here/transforms.txt"

if grep -q '^ERROR' "$out/run.log"; then
  grep '^ERROR' "$out/run.log" >&2
  exit 1
fi
echo "$slug: $(ls "$out"/*.csv | wc -l | tr -d ' ') CSVs, $missing transforms produced no output"
