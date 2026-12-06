#!/usr/bin/env python3
"""Compare XFADE's listener output with the Vamp reference analysis (Sprint 2 gate).

For each track directory written by xfade_features (<listen_dir>/<slug>/), compares against
benchmarks/reference/<slug>/:
  - tempo: time-weighted median of XFADE's valid estimates vs the reference tempo from the median
    qm-tempotracker *beat interval* (more robust than its tempo curve, which is also reported).
    PASS within +-2 BPM, or within 2% of a half/double relation (reported as "octave").
  - onsets: F-measure against aubio onsets with a +-50 ms tolerance (one-to-one matching).
    PASS at F >= 0.7.
  - centroid: Pearson correlation with the Vamp linear spectral centroid (diagnostic, no threshold).
  - BeatRoot tempo (median beat interval) is printed beside qm's as a second reference: on the two
    broken-beat tracks they read different metrical levels (HYBRID 107.7 vs 160, MOMENTUM 112 vs 171).
    Diagnostic only; the PASS rule is unchanged.

Usage: compare.py <listen_dir> [reference_dir]
Exit code 1 if any tempo or onset check fails.
"""
import bisect
import csv
import math
import statistics
import sys
from pathlib import Path


def read_rows(path):
    with open(path, newline="") as f:
        return [r for r in csv.reader(f) if r]


def vamp_tempo(ref, slug):
    rows = [(float(r[0]), float(r[1])) for r in read_rows(ref / slug / f"{slug}_vamp_qm-vamp-plugins_qm-tempotracker_tempo.csv")]
    end = float(read_rows(ref / slug / f"{slug}_vamp_bbc-vamp-plugins_bbc-energy_rmsenergy.csv")[-1][0])
    weighted = []
    for (t, bpm), nxt in zip(rows, rows[1:] + [(end, None)]):
        weighted.append((bpm, max(0.0, nxt[0] - t)))
    weighted.sort()
    total = sum(w for _, w in weighted)
    acc = 0.0
    for bpm, w in weighted:
        acc += w
        if acc >= total / 2:
            return bpm
    return weighted[-1][0]


def vamp_beat_tempo(ref, slug):
    beats = [float(r[0]) for r in read_rows(ref / slug / f"{slug}_vamp_qm-vamp-plugins_qm-tempotracker_beats.csv")]
    return 60.0 / statistics.median([b - a for a, b in zip(beats, beats[1:])])


def beatroot_tempo(ref, slug):
    path = ref / slug / f"{slug}_vamp_beatroot-vamp_beatroot_beats.csv"
    if not path.exists() or path.stat().st_size == 0:
        return float("nan")  # BeatRoot emits nothing on some tracks (HELIX, TERRAIN)
    beats = [float(r[0]) for r in read_rows(path)]
    return 60.0 / statistics.median([b - a for a, b in zip(beats, beats[1:])]) if len(beats) > 2 else float("nan")


def time_weighted_median(rows, end_time):
    """rows: (time_s, bpm) of each change, in time order; each value holds until the next row."""
    spans = sorted((bpm, max(0.0, nxt - t)) for (t, bpm), nxt in zip(rows, [r[0] for r in rows[1:]] + [end_time]))
    total = sum(w for _, w in spans)
    acc = 0.0
    for bpm, w in spans:
        acc += w
        if acc >= total / 2:
            return bpm
    return float("nan")


def f_measure(estimated, reference, tolerance=0.05):
    """Greedy one-to-one matching of sorted onset times within the tolerance."""
    reference = sorted(reference)
    used = [False] * len(reference)
    hits = 0
    for t in sorted(estimated):
        i = bisect.bisect_left(reference, t - tolerance)
        while i < len(reference) and reference[i] <= t + tolerance:
            if not used[i]:
                used[i] = True
                hits += 1
                break
            i += 1
    precision = hits / len(estimated) if estimated else 0.0
    recall = hits / len(reference) if reference else 0.0
    f = 2 * precision * recall / (precision + recall) if precision + recall else 0.0
    return f, precision, recall


def pearson(x, y):
    mx, my = statistics.fmean(x), statistics.fmean(y)
    sxy = sum((a - mx) * (b - my) for a, b in zip(x, y))
    sx = math.sqrt(sum((a - mx) ** 2 for a in x))
    sy = math.sqrt(sum((b - my) ** 2 for b in y))
    return sxy / (sx * sy) if sx and sy else float("nan")


def main():
    if len(sys.argv) < 2:
        print(__doc__, file=sys.stderr)
        return 2
    listen = Path(sys.argv[1])
    ref = Path(sys.argv[2]) if len(sys.argv) > 2 else Path(__file__).resolve().parents[2] / "benchmarks" / "reference"
    failures = 0
    print(f"{'track':10} {'xfade bpm':>9} {'vamp bpm':>9} {'(curve)':>8} {'beatroot':>8} {'tempo':>8} {'onset F':>8} {'P':>5} {'R':>5} {'onsets':>6} {'cent r':>7}")
    for d in sorted(p for p in listen.iterdir() if p.is_dir()):
        slug = d.name
        feature_rows = read_rows(d / "features.csv")
        end_time = float(feature_rows[-1][0])
        tempo = [(float(r[0]), float(r[1]), int(r[3])) for r in read_rows(d / "tempo.csv")[1:]]
        # Invalid stretches count as gaps, not as votes.
        valid_rows = [(t, b if ok else None) for t, b, ok in tempo]
        spans = [(t, b) for t, b in valid_rows if b is not None]
        ours = time_weighted_median(spans, end_time) if spans else float("nan")
        theirs = vamp_beat_tempo(ref, slug)
        curve = vamp_tempo(ref, slug)
        if abs(ours - theirs) <= 2.0:
            tempo_result = "PASS"
        elif any(abs(ours * f - theirs) / theirs <= 0.02 for f in (0.5, 2.0)):
            tempo_result = "octave"
        else:
            tempo_result = "FAIL"
            failures += 1

        onsets = [float(r[0]) for r in read_rows(d / "onsets.csv")]
        aubio = [float(r[0]) for r in read_rows(ref / slug / f"{slug}_vamp_vamp-aubio_aubioonset_onsets.csv")]
        f, p, r = f_measure(onsets, aubio)
        if f < 0.7:
            failures += 1

        rows = feature_rows
        header = rows[0]
        ci = header.index("centroid_hz")
        ours_t = [float(row[0]) for row in rows[1:]]
        ours_c = [float(row[ci]) for row in rows[1:]]
        vamp = [(float(r[0]), float(r[1])) for r in read_rows(ref / slug / f"{slug}_vamp_vamp-example-plugins_spectralcentroid_linearcentroid.csv")]
        vt = [t for t, _ in vamp]
        pairs = []
        for t, c in zip(ours_t, ours_c):
            i = bisect.bisect_left(vt, t)
            if 0 < i < len(vt):
                pairs.append((c, vamp[i][1]))
        corr = pearson([a for a, _ in pairs], [b for _, b in pairs]) if len(pairs) > 10 else float("nan")

        print(f"{slug:10} {ours:9.1f} {theirs:9.1f} {curve:8.1f} {beatroot_tempo(ref, slug):8.1f} {tempo_result:>8} {f:8.2f} {p:5.2f} {r:5.2f} {len(onsets):6d} {corr:7.2f}"
              f"{'' if f >= 0.7 else '  <- onset FAIL'}")
    return 1 if failures else 0


if __name__ == "__main__":
    sys.exit(main())
