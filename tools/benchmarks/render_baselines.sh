#!/usr/bin/env bash
# Benchmark gate check: verify frozen benchmark audio checksums, render each benchmark twice
# (equal-power baseline + true-peak-protected), and confirm:
#   - both renders are bit-identical across runs (reproducible),
#   - the protected render has no non-finite or clipped samples and a true peak within
#     ceiling + 0.06 dB (the detector's specified accuracy).
# Usage: render_baselines.sh [build_dir]
set -euo pipefail

root="$(cd "$(dirname "$0")/../.." && pwd)"
build="${1:-$root/build}"
render="$build/xfade_render"
fail=0

spec_value() { sed -n "s/^$2[[:space:]]*=[[:space:]]*//p" "$1"; }

for spec in "$root"/benchmarks/[TE]0*/spec.ini; do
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
  "$render" "$spec" "$dir/renders/baseline_check" --root "$root" >/dev/null

  if ! python3 - "$name" "$dir/renders/baseline/metrics.json" "$dir/renders/baseline_check/metrics.json" <<'EOF'
import json, sys
name, first, second = sys.argv[1], json.load(open(sys.argv[2])), json.load(open(sys.argv[3]))
errors = []
for key in ("baseline_equal_power", "protected_true_peak", "xfade_engine"):
    if first[key]["output_hash"] != second[key]["output_hash"]:
        errors.append(f"{key} renders differ")
p, b, x = first["protected_true_peak"], first["baseline_equal_power"], first["xfade_engine"]
for label, r in (("protected", p), ("xfade", x)):
    if r["non_finite_samples"] or r["clipped_samples"]:
        errors.append(f"{label} render: {r['non_finite_samples']} non-finite, {r['clipped_samples']} clipped")
    if r["true_peak_dbtp"] > first["ceiling_dbtp"] + 0.06:
        errors.append(f"{label} true peak {r['true_peak_dbtp']:.3f} dBTP over ceiling {first['ceiling_dbtp']}")
if errors:
    print(f"FAIL {name}: " + "; ".join(errors), file=sys.stderr)
    sys.exit(1)
print(f"OK   {name}: reproducible; baseline {b['true_peak_dbtp']:+.2f} dBTP ({b['clipped_samples']} clipped) -> "
      f"protected {p['true_peak_dbtp']:+.3f} dBTP (0 clipped), max GR {p['max_gain_reduction_db']:.2f} dB "
      f"[fade {p['fade']['max_gain_reduction_db']:.2f} dB]  hash {b['output_hash']}")
br = first["bridge"]
print(f"     xfade ({first['xfade_strategy']}, seed {first['xfade_seed']}): {x['true_peak_dbtp']:+.3f} dBTP, fade GR "
      f"{x['fade']['max_gain_reduction_db']:.2f} dB, Bridge {100 * br['contribution']:.1f}% of fade energy, novelty {br['novelty']:.2f}")
EOF
  then
    fail=1
  fi
  rm -rf "$dir/renders/baseline_check"
done

exit $fail
