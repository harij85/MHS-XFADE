#!/usr/bin/env python3
"""Compare XFADE's listener output with the Vamp reference analysis (Sprint 2 gate).

For each track directory written by xfade_features (<listen_dir>/<slug>/), compares against
benchmarks/reference/<slug>/:
  - tempo ("strongest candidate" rule, user decision 2026-12-06):
      candidates = the set tempo (--set-tempo, the artist's ground truth, when given), qm-tempotracker,
      BeatRoot and qm-barbeattracker (median beat interval each, when present);
      support = share of the reference (aubio) onsets followed by another onset one candidate beat
      later (+-12 ms), over the whole track;
      reference = the set tempo when given, else the best-supported candidate;
      XFADE's tempo = the time-weighted mode of its valid estimates (the reading it holds longest,
      clustered within 2%; the median of a two-level track lands between the levels);
      PASS within +-2 BPM of the reference; another metrical relation (1/2, 2/3, 3/4, 4/3, 3/2, 2,
      within 2%) is reported as "related a/b" and counts as a failure, never a silent pass.
    Every candidate is printed with its support, so the choice is visible.
  - onsets: F-measure against aubio onsets with a +-50 ms tolerance (one-to-one matching).
    PASS at F >= 0.7.
  - centroid: Pearson correlation with the Vamp linear spectral centroid (diagnostic, no threshold).

Usage: compare.py <listen_dir> [reference_dir] [--set-tempo slug=bpm[,slug=bpm...]] [--set-tempo-file f]
  (the file holds one slug=bpm per line; set tempos are the artist's data: keep them out of git)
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


def vamp_beat_tempo(ref, slug):
    beats = [float(r[0]) for r in read_rows(ref / slug / f"{slug}_vamp_qm-vamp-plugins_qm-tempotracker_beats.csv")]
    return 60.0 / statistics.median([b - a for a, b in zip(beats, beats[1:])])


def beats_tempo(ref, slug, transform):
    """Median-interval tempo of a beat CSV; None if the plugin wrote nothing (BeatRoot on HELIX/TERRAIN)."""
    path = ref / slug / f"{slug}_vamp_{transform}.csv"
    if not path.exists() or path.stat().st_size == 0:
        return None
    beats = [float(r[0]) for r in read_rows(path)]
    if len(beats) < 3:
        return None
    return 60.0 / statistics.median([b - a for a, b in zip(beats, beats[1:])])


def onset_support(onsets, bpm, tolerance=0.012):
    """Share of onsets followed by another onset one beat later (+-tolerance)."""
    period = 60.0 / bpm
    hits = 0
    for t in onsets:
        i = bisect.bisect_left(onsets, t + period - tolerance)
        if i < len(onsets) and onsets[i] <= t + period + tolerance:
            hits += 1
    return hits / len(onsets) if onsets else 0.0


RELATIONS = [(1, 2), (2, 3), (3, 4), (4, 3), (3, 2), (2, 1)]


def tempo_verdict(ours, reference):
    if abs(ours - reference) <= 2.0:
        return "PASS"
    for num, den in RELATIONS:
        if abs(ours / (reference * num / den) - 1.0) <= 0.02:
            return f"related {num}/{den}"
    return "FAIL"


def time_weighted_mode(spans, end_time, cluster=0.02):
    """The tempo held longest: spans clustered within `cluster`, weighted mean of the heaviest cluster."""
    weighted = [(bpm, max(0.0, nxt - t)) for (t, bpm), nxt in zip(spans, [r[0] for r in spans[1:]] + [end_time])]
    best, best_w = float("nan"), -1.0
    for centre, _ in weighted:
        members = [(b, w) for b, w in weighted if abs(b / centre - 1.0) <= cluster]
        w = sum(w for _, w in members)
        if w > best_w and w > 0:
            best_w, best = w, sum(b * w for b, w in members) / w
    return best


def parse_set_tempos(args):
    tempos = {}
    for i, a in enumerate(args):
        if a == "--set-tempo" and i + 1 < len(args):
            items = args[i + 1].split(",")
        elif a == "--set-tempo-file" and i + 1 < len(args):
            items = [l.strip() for l in open(args[i + 1]) if l.strip() and not l.startswith("#")]
        else:
            continue
        for item in items:
            slug, _, bpm = item.partition("=")
            tempos[slug.strip()] = float(bpm)
    return tempos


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
    args = sys.argv[1:]
    flags = {"--set-tempo", "--set-tempo-file"}
    positional = [a for i, a in enumerate(args) if not a.startswith("--") and (i == 0 or args[i - 1] not in flags)]
    set_tempos = parse_set_tempos(args)
    listen = Path(positional[0])
    ref = Path(positional[1]) if len(positional) > 1 else Path(__file__).resolve().parents[2] / "benchmarks" / "reference"
    failures = 0
    candidate_lines = []
    print(f"{'track':10} {'xfade bpm':>9} {'(median)':>8} {'ref bpm':>8} {'ref from':>14} {'tempo':>12} {'onset F':>8} {'P':>5} {'R':>5} {'onsets':>6} {'cent r':>7}")
    for d in sorted(p for p in listen.iterdir() if p.is_dir()):
        slug = d.name
        feature_rows = read_rows(d / "features.csv")
        end_time = float(feature_rows[-1][0])
        tempo = [(float(r[0]), float(r[1]), int(r[3])) for r in read_rows(d / "tempo.csv")[1:]]
        # Invalid stretches count as gaps, not as votes.
        valid_rows = [(t, b if ok else None) for t, b, ok in tempo]
        spans = [(t, b) for t, b in valid_rows if b is not None]
        ours = time_weighted_mode(spans, end_time) if spans else float("nan")
        median = time_weighted_median(spans, end_time) if spans else float("nan")

        aubio = sorted(float(r[0]) for r in read_rows(ref / slug / f"{slug}_vamp_vamp-aubio_aubioonset_onsets.csv"))
        candidates = []  # (name, bpm)
        if slug in set_tempos:
            candidates.append(("set", set_tempos[slug]))
        candidates.append(("qm-tempotracker", vamp_beat_tempo(ref, slug)))
        for name, transform in (("beatroot", "beatroot-vamp_beatroot_beats"),
                                ("qm-barbeat", "qm-vamp-plugins_qm-barbeattracker_beats")):
            bpm = beats_tempo(ref, slug, transform)
            if bpm is not None:
                candidates.append((name, bpm))
        scored = [(name, bpm, onset_support(aubio, bpm)) for name, bpm in candidates]
        if slug in set_tempos:
            ref_name, ref_bpm, _ = scored[0]
        else:
            ref_name, ref_bpm, _ = max(scored, key=lambda c: c[2])  # first wins a tie
        tempo_result = tempo_verdict(ours, ref_bpm)
        if tempo_result != "PASS":
            failures += 1
        candidate_lines.append(f"{slug:10} " + "  ".join(f"{n} {b:.1f} (support {s:.3f})" for n, b, s in scored)
                               + f"  -> reference {ref_name} {ref_bpm:.1f}")

        onsets = [float(r[0]) for r in read_rows(d / "onsets.csv")]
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

        print(f"{slug:10} {ours:9.1f} {median:8.1f} {ref_bpm:8.1f} {ref_name:>14} {tempo_result:>12} {f:8.2f} {p:5.2f} {r:5.2f} {len(onsets):6d} {corr:7.2f}"
              f"{'' if f >= 0.7 else '  <- onset FAIL'}")
    print("\ntempo candidates (support = share of aubio onsets followed by another one beat later, +-12 ms)")
    for line in candidate_lines:
        print(line)
    return 1 if failures else 0


if __name__ == "__main__":
    sys.exit(main())
