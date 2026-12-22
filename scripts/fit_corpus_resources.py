#!/usr/bin/env python3
"""Fit resource envelopes to successful probes. The budget is m * (a + b * bars)."""

from __future__ import annotations

import argparse
import csv
from fractions import Fraction
import json
from pathlib import Path

METRICS = ("peak_rss_bytes", "arena_high_water", "run_seconds")


def envelope(points):
    # Exact upper hull scan. The sum of a line over the rows is n times
    # its height at the mean bar count. The hull edge spanning that mean
    # is a supporting line, and no feasible line can dip below that edge.
    # Equal bar counts contribute once to the hull but all count in the mean.
    highest = {}
    for x, y in points:
        highest[x] = max(y, highest.get(x, y))
    if len(highest) == 1:
        return next(iter(highest.values())), 0

    hull = []
    for x, y in sorted(highest.items()):
        while len(hull) >= 2:
            (x0, y0), (x1, y1) = hull[-2:]
            if (y1 - y0) * (x - x1) > (y - y1) * (x1 - x0):
                break
            hull.pop()
        hull.append((x, y))

    total = sum(x for x, _ in points)
    for (x0, y0), (x1, y1) in zip(hull, hull[1:]):
        if x1 * len(points) >= total:
            # A falling edge puts the peak at or before the mean. A budget
            # that never shrinks must still cover that peak at the mean.
            if y1 < y0:
                return max(highest.values()), 0
            b = Fraction(y1 - y0, x1 - x0)
            return y0 - b * x0, b
    raise ValueError("no points to fit")


def cross_check(train, held_out, margin):
    if not train or not held_out:
        return {"n": len(held_out), "exceed_count": None, "exceed_rate": None,
                "status": f"NOT COMPARED: train={len(train)}, held_out={len(held_out)}"}
    a, b = envelope(train)
    count = sum(y > margin * (a + b * x) for x, y in held_out)
    return {"n": len(held_out), "exceed_count": count, "exceed_rate": count / len(held_out)}


def fit_metric(rows, metric, margin):
    ordered = sorted(rows, key=lambda row: row["probe"])
    # Read decimal times exactly so a tie on the margin is never an exceedance.
    points = [(int(row["bars"]), Fraction(row[metric])) for row in ordered]
    even, odd = points[::2], points[1::2]
    checks = {"even_to_odd": cross_check(even, odd, margin),
              "odd_to_even": cross_check(odd, even, margin)}
    a, b = envelope(points)
    details = []
    ratios = []
    for row, (bars, value) in zip(ordered, points):
        line = margin * (a + b * bars)
        # A zero budget for zero use has no defined ratio.
        ratio = float(value / line) if line else None
        if ratio is not None:
            ratios.append(ratio)
        details.append((row["probe"], bars, metric, row[metric], float(line), ratio))
    return {"a": float(a), "b": float(b), "m": float(margin), "n": len(points),
            **checks, "max_ratio": max(ratios, default=None)}, details


def main(argv=None):
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("source", type=Path, help="Resource measurements TSV")
    parser.add_argument("--margin", type=Fraction, default=Fraction(5, 4),
                        help="Multiplier applied after fitting (default: 1.25)")
    parser.add_argument("--json", type=Path, help="Summary (default: <source>.fit.json)")
    parser.add_argument("--tsv", type=Path, help="Per-probe lines (default: <source>.fit.tsv)")
    args = parser.parse_args(argv)
    if args.margin <= 0:
        parser.error("--margin must be positive")
    with args.source.open(newline="", encoding="utf-8") as source:
        rows = [row for row in csv.DictReader(source, delimiter="\t") if row["status"] == "ok"]
    if not rows:
        parser.error("NOT COMPARED: fitting requires at least 1 ok row, found 0")

    summary = {}
    details = []
    for metric in METRICS:
        summary[metric], observations = fit_metric(rows, metric, args.margin)
        details.extend(observations)
    summary_path = args.json or args.source.with_suffix(".fit.json")
    detail_path = args.tsv or args.source.with_suffix(".fit.tsv")
    summary_path.write_text(json.dumps(summary, indent=2, allow_nan=False) + "\n",
                            encoding="utf-8")
    with detail_path.open("w", newline="", encoding="utf-8") as output:
        writer = csv.writer(output, delimiter="\t", lineterminator="\n")
        writer.writerow(("probe", "bars", "metric", "value", "line", "ratio"))
        writer.writerows(details)


if __name__ == "__main__":
    main()
