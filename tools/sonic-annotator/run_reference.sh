#!/usr/bin/env bash
# Offline reference analysis: runs every transform in transforms.txt on one track, locally.
# Usage: run_reference.sh <audio.wav> <slug>
# Writes benchmarks/reference/<slug>/<slug>_vamp_<lib>_<plugin>_<output>.csv and a run log.
set -euo pipefail

here="$(cd "$(dirname "$0")" && pwd)"
root="$(cd "$here/../.." && pwd)"
sa="${SONIC_ANNOTATOR:-$root/Material/sonic-annotator-1.7.0-macos/sonic-annotator}"

audio="$1"
slug="$2"
out="$root/benchmarks/reference/$slug"
mkdir -p "$out"

# Symlink under the slug so output files are named <slug>_vamp_..., not after the source filename.
link_dir="$(mktemp -d)"
trap 'rm -rf "$link_dir"' EXIT
ln -s "$(cd "$(dirname "$audio")" && pwd)/$(basename "$audio")" "$link_dir/$slug.wav"

args=()
while IFS= read -r id; do
  [[ -z "$id" || "$id" == \#* ]] && continue
  args+=(-d "$id")
done < "$here/transforms.txt"

"$sa" "${args[@]}" -w csv --csv-basedir "$out" --csv-force "$link_dir/$slug.wav" \
  2>&1 | tr '\r' '\n' | grep -v '^Decoding' > "$out/run.log"

if grep -q '^ERROR' "$out/run.log"; then
  grep '^ERROR' "$out/run.log" >&2
  exit 1
fi
# A plugin can initialise fine yet emit no features (beatroot does this on some tracks), and then
# no CSV is written. Report those so a missing reference is never mistaken for a valid one.
missing=0
while IFS= read -r id; do
  [[ -z "$id" || "$id" == \#* ]] && continue
  IFS=: read -r _ lib plugin output <<< "$id"
  if [[ ! -s "$out/${slug}_vamp_${lib}_${plugin}_${output}.csv" ]]; then
    echo "WARNING: $slug: no output from $id" >&2
    missing=$((missing + 1))
  fi
done < "$here/transforms.txt"
echo "$slug: $(ls "$out"/*.csv | wc -l | tr -d ' ') CSVs, $missing transforms produced no output"
