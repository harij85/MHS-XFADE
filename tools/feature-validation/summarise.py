#!/usr/bin/env python3
"""Summarise Sonic Annotator reference CSVs per track and compare track pairs.

Reads benchmarks/reference/<slug>/<slug>_vamp_*.csv (produced by
tools/sonic-annotator/run_reference.sh) and prints, per track: tempo and its
stability, onset density, dominant key, loudness, brightness and the segment
structure; then a pairwise table to help choose benchmark pairs.

Usage: summarise.py [reference_dir] [--segments]
"""
import csv
import math
import statistics
import sys
from itertools import combinations
from pathlib import Path

KEYS = ["C", "Db", "D", "Eb", "E", "F", "F#", "G", "Ab", "A", "Bb", "B"]


def rows(path: Path):
    if not path.exists():
        return []
    with path.open(newline="") as f:
        return [r for r in csv.reader(f) if r]


def series(path: Path):
    return [(float(r[0]), float(r[1])) for r in rows(path)]


def mean_in(points, start, end):
    vals = [v for t, v in points if start <= t < end]
    return statistics.fmean(vals) if vals else float("nan")


def db(x):
    return 20 * math.log10(x) if x > 0 else float("-inf")


def key_pitch(label):
    """'G minor' -> (pitch class, is_minor); None if unknown."""
    name, _, mode = label.partition(" ")
    name = {"C#": "Db", "D#": "Eb", "Gb": "F#", "G#": "Ab", "A#": "Bb"}.get(name, name)
    if name not in KEYS:
        return None
    return KEYS.index(name), mode.startswith("min")


def camelot_distance(k1, k2):
    """Steps on the circle of fifths between two keys (relative major/minor = 0)."""
    if not k1 or not k2:
        return None
    (p1, m1), (p2, m2) = k1, k2
    # Map minor keys to their relative major so both lie on one circle.
    r1 = (p1 + 3) % 12 if m1 else p1
    r2 = (p2 + 3) % 12 if m2 else p2
    steps = ((r2 - r1) * 7) % 12
    return min(steps, 12 - steps)


def summarise(ref: Path, slug: str):
    p = lambda name: ref / slug / f"{slug}_vamp_{name}.csv"
    rms = series(p("bbc-vamp-plugins_bbc-energy_rmsenergy"))
    cent = series(p("vamp-example-plugins_spectralcentroid_linearcentroid"))
    flux = series(p("bbc-vamp-plugins_bbc-spectral-flux_spectral-flux"))
    beats = [float(r[0]) for r in rows(p("qm-vamp-plugins_qm-tempotracker_beats"))]
    onsets = [float(r[0]) for r in rows(p("vamp-aubio_aubioonset_onsets"))]
    keys = [(float(r[0]), r[2]) for r in rows(p("qm-vamp-plugins_qm-keydetector_key")) if len(r) > 2]
    segs = [(float(r[0]), float(r[1]), r[3]) for r in rows(p("segmentino_segmentino_segmentation"))
            if len(r) > 3]
    duration = rms[-1][0] if rms else 0.0

    intervals = [b - a for a, b in zip(beats, beats[1:])]
    med = statistics.median(intervals) if intervals else float("nan")
    bpm = 60.0 / med if intervals else float("nan")
    stable = (sum(abs(i - med) / med < 0.03 for i in intervals) / len(intervals)) if intervals else 0.0

    key_time = {}
    for (t, label), nxt in zip(keys, keys[1:] + [(duration, None)]):
        key_time[label] = key_time.get(label, 0.0) + max(0.0, nxt[0] - t)
    key = max(key_time, key=key_time.get) if key_time else "?"
    key_share = key_time.get(key, 0.0) / duration if duration else 0.0

    seg_info = []
    for start, dur, label in segs:
        end = start + dur
        seg_info.append({
            "start": start, "end": end, "label": label,
            "rms_db": db(mean_in(rms, start, end)),
            "centroid": mean_in(cent, start, end),
            "onsets_per_s": sum(start <= o < end for o in onsets) / dur if dur else 0.0,
        })

    return {
        "slug": slug, "duration": duration, "bpm": bpm, "beat_stability": stable,
        "onsets_per_s": len(onsets) / duration if duration else 0.0,
        "key": key, "key_share": key_share, "key_pc": key_pitch(key),
        "rms_db": db(statistics.fmean(v for _, v in rms)) if rms else float("-inf"),
        "centroid": statistics.fmean(v for _, v in cent) if cent else float("nan"),
        "flux": statistics.fmean(v for _, v in flux) if flux else float("nan"),
        "segments": seg_info,
    }


def tempo_relation(b1, b2):
    """Smallest % tempo difference allowing half/double time."""
    best = min(abs(b2 * f - b1) / b1 for f in (0.5, 1.0, 2.0))
    return 100.0 * best


def main():
    args = [a for a in sys.argv[1:] if not a.startswith("--")]
    ref = Path(args[0]) if args else Path(__file__).resolve().parents[2] / "benchmarks" / "reference"
    tracks = [summarise(ref, d.name) for d in sorted(ref.iterdir()) if d.is_dir()]

    print(f"{'track':10} {'dur s':>6} {'bpm':>6} {'stab':>5} {'ons/s':>6} {'key':>9} {'key%':>5} "
          f"{'rms dB':>7} {'cent Hz':>8}")
    for t in tracks:
        print(f"{t['slug']:10} {t['duration']:6.0f} {t['bpm']:6.1f} {t['beat_stability']:5.2f} "
              f"{t['onsets_per_s']:6.2f} {t['key']:>9} {100 * t['key_share']:4.0f}% "
              f"{t['rms_db']:7.1f} {t['centroid']:8.0f}")

    print(f"\n{'pair':20} {'tempo Δ%':>8} {'key steps':>9} {'cent Δ%':>8} {'ons Δ%':>7}")
    for a, b in combinations(tracks, 2):
        kd = camelot_distance(a["key_pc"], b["key_pc"])
        cd = 100 * abs(a["centroid"] - b["centroid"]) / max(a["centroid"], b["centroid"])
        od = 100 * abs(a["onsets_per_s"] - b["onsets_per_s"]) / max(a["onsets_per_s"], b["onsets_per_s"])
        print(f"{a['slug'] + ' / ' + b['slug']:20} {tempo_relation(a['bpm'], b['bpm']):8.1f} "
              f"{kd if kd is not None else '?':>9} {cd:8.1f} {od:7.1f}")

    if "--segments" in sys.argv:
        for t in tracks:
            print(f"\n{t['slug']} segments")
            for s in t["segments"]:
                print(f"  {s['start']:7.1f}-{s['end']:7.1f} {s['label']:>4} {s['rms_db']:6.1f} dB "
                      f"{s['centroid']:6.0f} Hz {s['onsets_per_s']:5.2f} ons/s")


if __name__ == "__main__":
    main()
