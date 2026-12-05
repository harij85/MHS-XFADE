#!/usr/bin/env python3
"""Profile the intro and outro of each track, bar by bar, from the Vamp reference CSVs.

For the first and last N bars (default 32), in windows of W bars (default 4), prints loudness,
brightness, onset density, beat regularity and bar-to-bar loudness repeatability. These decide where
a track can donate a fragment (outro of the outgoing track) and where it leaves space (intro of the
incoming one).

Usage: edges.py [reference_dir] [--bars N] [--window W]
"""
import csv
import math
import statistics
import sys
from pathlib import Path


def load(ref, slug, name):
    path = ref / slug / f"{slug}_vamp_{name}.csv"
    with path.open(newline="") as f:
        return [r for r in csv.reader(f) if r]


def window_stats(t0, t1, rms, cent, onsets, beats):
    r = [v for t, v in rms if t0 <= t < t1]
    c = [v for t, v in cent if t0 <= t < t1]
    b = [t for t in beats if t0 <= t < t1]
    iv = [y - x for x, y in zip(b, b[1:])]
    reg = 1.0 - (statistics.pstdev(iv) / statistics.fmean(iv)) if len(iv) > 2 else float("nan")
    mean_r = statistics.fmean(r) if r else 0.0
    return {
        "db": 20 * math.log10(mean_r) if mean_r > 0 else -120.0,
        "cent": statistics.fmean(c) if c else float("nan"),
        "ons": sum(t0 <= o < t1 for o in onsets) / (t1 - t0),
        "beat_reg": reg,
    }


def bar_loudness(bars, rms):
    out = []
    for a, b in zip(bars, bars[1:]):
        r = [v for t, v in rms if a <= t < b]
        out.append(20 * math.log10(statistics.fmean(r)) if r and statistics.fmean(r) > 0 else -120.0)
    return out


def repeatability(levels):
    """Mean |dB| change between consecutive bars: low = loop-like, steady material."""
    return statistics.fmean(abs(b - a) for a, b in zip(levels, levels[1:])) if len(levels) > 1 else float("nan")


def main():
    args = sys.argv[1:]
    n_bars = int(args[args.index("--bars") + 1]) if "--bars" in args else 32
    win = int(args[args.index("--window") + 1]) if "--window" in args else 4
    pos = [a for i, a in enumerate(args) if not a.startswith("--") and (i == 0 or not args[i - 1].startswith("--"))]
    ref = Path(pos[0]) if pos else Path(__file__).resolve().parents[2] / "benchmarks" / "reference"

    for d in sorted(p for p in ref.iterdir() if p.is_dir()):
        slug = d.name
        rms = [(float(r[0]), float(r[1])) for r in load(ref, slug, "bbc-vamp-plugins_bbc-energy_rmsenergy")]
        cent = [(float(r[0]), float(r[1])) for r in load(ref, slug, "vamp-example-plugins_spectralcentroid_linearcentroid")]
        onsets = [float(r[0]) for r in load(ref, slug, "vamp-aubio_aubioonset_onsets")]
        beats = [float(r[0]) for r in load(ref, slug, "qm-vamp-plugins_qm-tempotracker_beats")]
        bars = [float(r[0]) for r in load(ref, slug, "qm-vamp-plugins_qm-barbeattracker_bars")]
        duration = rms[-1][0]
        bars_ext = bars + [duration]
        levels = bar_loudness(bars_ext, rms)
        body_db = statistics.median(levels)

        print(f"\n== {slug}: {len(bars)} bars, {duration:.1f} s, median bar loudness {body_db:.1f} dB")
        for label, idx in (("intro", range(0, min(n_bars, len(bars)), win)),
                           ("outro", range(max(0, len(bars) - n_bars), len(bars), win))):
            first = idx[0]
            last = min(first + n_bars, len(bars))
            print(f"  {label}: bars {first + 1}-{last}  "
                  f"(repeatability {repeatability(levels[first:last]):.2f} dB/bar)")
            print(f"    {'bars':>9} {'start s':>8} {'dB':>6} {'vs body':>7} {'cent':>6} {'ons/s':>6} {'beat reg':>8}")
            for i in idx:
                j = min(i + win, len(bars))
                s = window_stats(bars_ext[i], bars_ext[j], rms, cent, onsets, beats)
                print(f"    {i + 1:4d}-{j:<4d} {bars_ext[i]:8.2f} {s['db']:6.1f} {s['db'] - body_db:7.1f} "
                      f"{s['cent']:6.0f} {s['ons']:6.2f} {s['beat_reg']:8.2f}")


if __name__ == "__main__":
    main()
