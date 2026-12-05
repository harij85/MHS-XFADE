#!/usr/bin/env python3
"""Validate Sonic Annotator CSV output.

Checks every CSV under the given directories: at least one row, finite and
non-decreasing timestamps, and finite numeric values. Exits non-zero on failure.

Usage: validate_csv.py <dir> [<dir> ...]
"""
import csv
import math
import sys
from pathlib import Path


def check(path: Path) -> list[str]:
    errors = []
    last_t = -math.inf
    rows = 0
    with path.open(newline="") as f:
        for lineno, row in enumerate(csv.reader(f), 1):
            if not row:
                continue
            rows += 1
            try:
                t = float(row[0])
            except ValueError:
                errors.append(f"line {lineno}: non-numeric timestamp {row[0]!r}")
                continue
            if not math.isfinite(t):
                errors.append(f"line {lineno}: non-finite timestamp")
            if t < last_t:
                errors.append(f"line {lineno}: timestamp decreases ({t} < {last_t})")
            last_t = t
            for value in row[1:]:
                try:
                    v = float(value)
                except ValueError:
                    continue  # text labels (key names, bpm strings, segment letters)
                if not math.isfinite(v):
                    errors.append(f"line {lineno}: non-finite value {value!r}")
            if len(errors) > 5:
                break
    if rows == 0:
        errors.append("no rows")
    return errors


def main() -> int:
    if len(sys.argv) < 2:
        print(__doc__, file=sys.stderr)
        return 2
    failed = 0
    total = 0
    for d in sys.argv[1:]:
        for path in sorted(Path(d).rglob("*.csv")):
            total += 1
            errors = check(path)
            status = "OK  " if not errors else "FAIL"
            print(f"{status} {path}")
            for e in errors:
                print(f"     {e}")
            failed += bool(errors)
    print(f"{total - failed}/{total} CSVs valid")
    return 1 if failed or total == 0 else 0


if __name__ == "__main__":
    sys.exit(main())
