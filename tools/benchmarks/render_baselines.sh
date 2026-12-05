#!/usr/bin/env bash
# Sprint 0 gate check: verify frozen benchmark audio checksums, render the equal-power baseline for
# each benchmark twice, and confirm the renders are bit-identical (reproducible).
# Usage: render_baselines.sh [build_dir]
set -euo pipefail

root="$(cd "$(dirname "$0")/../.." && pwd)"
build="${1:-$root/build}"
render="$build/xfade_render"
fail=0

spec_value() { sed -n "s/^$2[[:space:]]*=[[:space:]]*//p" "$1"; }

for spec in "$root"/benchmarks/T0*/spec.ini; do
  dir="$(dirname "$spec")"
  name="$(basename "$dir")"

  for side in a b; do
    file="$root/$(spec_value "$spec" "${side}_file")"
    want="$(spec_value "$spec" "${side}_sha256")"
    got="$(shasum -a 256 "$file" | cut -d' ' -f1)"
    if [[ "$got" != "$want" ]]; then
      echo "FAIL $name: checksum mismatch for $file" >&2
      fail=1
      continue 2
    fi
  done

  "$render" "$spec" "$dir/renders/baseline" --root "$root" >/dev/null
  first="$(sed -n 's/.*"output_hash": "\(.*\)".*/\1/p' "$dir/renders/baseline/metrics.json")"
  "$render" "$spec" "$dir/renders/baseline_check" --root "$root" >/dev/null
  second="$(sed -n 's/.*"output_hash": "\(.*\)".*/\1/p' "$dir/renders/baseline_check/metrics.json")"
  rm -rf "$dir/renders/baseline_check"

  if [[ "$first" != "$second" ]]; then
    echo "FAIL $name: renders differ ($first vs $second)" >&2
    fail=1
    continue
  fi
  echo "OK   $name: checksums match, reproducible hash $first"
  sed 's/^/     /' "$dir/renders/baseline/metrics.json" | grep -E "peak_dbfs\"|non_finite|clipped_samples\": [0-9]|pre_roll|fade|post_roll"
done

exit $fail
