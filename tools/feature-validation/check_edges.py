#!/usr/bin/env python3
"""Check XFADE's section labels (edges.csv from xfade_features) against the intro/outro structure of
the test tracks, as profiled from the Vamp reference analysis (tools/feature-validation/edges.py).

Each expectation is a time window and the set of acceptable labels; it passes if at least 60% of the
labels inside the window are acceptable. Usage: check_edges.py <listen_dir>
"""
import csv
import sys
from pathlib import Path

BEATLESS_IN = {"pad_intro", "ambient"}
EXPECT = {
    # track: [(start_s, end_s, acceptable labels, what the reference shows)]
    "helix":    [(3, 14, BEATLESS_IN, "beatless pad intro, bars 1-8"),
                 (60, 170, {"full"}, "main body"),
                 (200, 212, {"tail", "ambient"}, "beatless tail, bars 104-111")],
    "momentum": [(3, 18, BEATLESS_IN, "beatless intro, bars 1-8"),
                 (60, 140, {"full"}, "main body"),
                 (160, 171, {"tail", "ambient", "rhythmic_fade"}, "short decay, bars 73-80")],
    "terrain":  [(3, 14, BEATLESS_IN | {"silent"}, "sparse intro, bars 1-8"),
                 (60, 180, {"full"}, "main body"),
                 (203, 216, {"rhythmic_fade", "full"}, "beat continues while level falls, bars 107-114")],
    "split":    [(3, 14, {"rhythmic_intro", "full"}, "quiet rhythmic intro, beat from bar 1"),
                 (60, 230, {"full", "rhythmic_fade", "rhythmic_intro"}, "main body"),
                 (246, 255, {"tail", "ambient", "rhythmic_fade", "silent"}, "decay, bars 135-138")],
    "hybrid":   [(150, 157, {"full", "rhythmic_fade"}, "no real outro: ends near full level")],
}


def main():
    listen = Path(sys.argv[1]) if len(sys.argv) > 1 else Path("working/listen")
    failures = 0
    for slug, checks in EXPECT.items():
        rows = list(csv.DictReader(open(listen / slug / "edges.csv")))
        for start, end, ok, why in checks:
            labels = [r["section"] for r in rows if start <= float(r["time_s"]) <= end]
            share = sum(l in ok for l in labels) / len(labels) if labels else 0.0
            passed = share >= 0.6
            failures += not passed
            common = max(set(labels), key=labels.count) if labels else "-"
            print(f"{'PASS' if passed else 'FAIL'} {slug:9} {start:4d}-{end:<4d} {share:5.0%} acceptable "
                  f"(most common: {common:15}) expected {sorted(ok)}  [{why}]")
    return 1 if failures else 0


if __name__ == "__main__":
    sys.exit(main())
