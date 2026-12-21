#!/usr/bin/env python3
"""Fit per-run memory and time from a measurement TSV and a scanner JSONL.

The scan list names the files in JSONL order; no generated file is opened.
Predictions are before the margin. Coefficients use the first term's units
when several counts move together. These are empirical rates, not bounds.
"""

from __future__ import annotations

import argparse
import csv
from dataclasses import dataclass
import json
import math
from pathlib import Path, PurePosixPath
import statistics


@dataclass(frozen=True)
class Term:
    name: str
    model: str
    unit: str
    count: str = ""
    group: str = ""


RSS = (
    Term("constant", "M01", "run"),  # M01: process and library baseline.
    Term("bars", "M07 M22", "bar"),  # M07/M22: bar state and optional histories.
    Term("input_bars", "E01 E02", "input bar"),  # E01/E02: primary and converted input.
    Term("trades", "M14 E16 M23", "trade"),  # M14/E16/M23: closed rows and copies.
    Term("open_trades", "M10 E16", "open trade"),  # M10/E16: lots still open at export.
    Term("equity_points", "E15", "point"),  # E15: in-memory curve and export.
    Term("feed_events", "M08", "feed event"),  # M08: feed deliveries proxy site demand.
    # E14: one possible result per cache vector and script bar.
    Term("precalc_bars", "E14", "vector-bar", "script_bars", "precalc"),
    # M16: growth in callable bodies can retain additional payload.
    Term("growth_bars", "M16", "site-bar", "script_bars", "growth"),
)

ARENA = (
    Term("constant", "M01 B05", "run"),  # M01/B05: fit the arena baseline separately.
    Term("bars", "B05 M13", "bar"),  # B05/M13: bar-driven command backing.
    Term("trades", "B02 E10", "trade"),  # B02/E10: position tails and ledger records.
    Term("open_trades", "E10", "open trade"),  # E10: terminal ledger rows.
    Term("equity_points", "E06", "point"),  # E06: equity records in backing storage.
    # B04/B10: issuance opportunities include orders that never fill.
    Term("order_bars", "B04 B10", "site-bar", "script_bars", "orders"),
    # M05/B12: history writes can touch new backing pages.
    Term("history_bars", "M05 B12", "site-bar", "script_bars", "history_writes"),
    # M05: collection growth can claim additional scratch extents.
    Term("growth_bars", "M05", "site-bar", "script_bars", "growth"),
)

TIME = (
    Term("constant", "T01", "run"),  # T01: setup and teardown.
    Term("bars", "T04 T06", "bar"),  # T04/T06: dispatch and price walk.
    Term("trades", "T19 T20", "trade"),  # T19/T20: settlement and closed rows.
    Term("feed_events", "T10", "feed event"),  # T10: input deliveries.
    Term("evaluations", "T10 T11", "evaluation"),  # T10/T11: complete and partial work.
    # T05: lower bars and samples also proxy extra work within a bar.
    Term("magnification", "T05", "visit"),
    # T15: count callable body tokens once per script bar.
    Term("token_bars", "T15", "token-bar", "script_bars", "body_tokens"),
    # T16: count indicator call sites once per script bar.
    Term("indicator_bars", "T16", "site-bar", "script_bars", "indicator_calls"),
    # T17: count each loop once plus one for every enclosing loop.
    Term("loop_bars", "T17", "weighted loop-bar", "script_bars", "loops"),
)

TARGETS = {"peak_rss_bytes": RSS, "arena_high_water": ARENA, "run_seconds": TIME}


def dot(a, b):
    return math.fsum(x * y for x, y in zip(a, b))


def qr(columns, keys):
    """Factor in the given order, keeping only independent columns."""
    basis, triangular = {}, {}
    for key in keys:
        v = columns[key]
        original = math.hypot(*v)
        projections = dict.fromkeys(basis, 0.0)
        # A second projection removes roundoff left by nearly parallel columns.
        for _ in range(2):
            for previous, q in basis.items():
                p = dot(q, v)
                projections[previous] += p
                v = [x - p * u for x, u in zip(v, q)]
        norm = math.hypot(*v)
        if norm == 0 or norm < 1e-9 * original:
            continue
        projections[key] = norm
        triangular[key] = projections
        basis[key] = [x / norm for x in v]
    return basis, triangular


def least_squares(columns, active):
    """Solve the free columns against a vector of ones."""
    basis, triangular = qr(columns, active)
    solution = {}
    for key in reversed(basis):
        tail = math.fsum(triangular[k][key] * value for k, value in solution.items())
        solution[key] = (math.fsum(basis[key]) - tail) / triangular[key][key]
    return solution


def nnls(columns, values):
    """Minimize squared relative error. Dependent columns have no rate."""
    if not columns:
        return {}
    scaled, norms = {}, {}
    for key, column in columns.items():
        weighted = [x / y for x, y in zip(column, values)]
        norms[key] = math.hypot(*weighted) or 1.0
        scaled[key] = [x / norms[key] for x in weighted]

    # Check rank in model order before gradients can select a sum ahead of its parts.
    basis, _ = qr(scaled, scaled)
    rates = dict.fromkeys(basis, 0.0)
    active, blocked = [], set()
    for _ in range(3 * len(columns) ** 2):
        residual = [1 - math.fsum(rates[k] * scaled[k][i] for k in active)
                    for i in range(len(values))]
        gradients = {k: dot(scaled[k], residual) for k in rates
                     if k not in active and k not in blocked}
        if not gradients or max(gradients.values()) <= 1e-12 * math.sqrt(len(values)):
            return {k: rates[k] / norms[k] for k in rates}
        entering = max(gradients, key=gradients.get)
        active.append(entering)
        while active:
            trial = least_squares(scaled, active)
            # The active order can expose another near dependence.
            for key in set(active).difference(trial):
                active.remove(key)
                del rates[key]
            if min(trial.values()) > 0:
                rates.update(trial)
                break
            # Stop at the first zero crossing and solve again on the smaller face.
            step, leaving = min((rates[k] / (rates[k] - trial[k]) if rates[k] else 0.0, k)
                                for k in active if trial[k] <= 0)
            if step == 0 and leaving == entering:
                blocked.add(leaving)
            active.remove(leaving)
            rates[leaving] = 0.0
            for k in active:
                rates[k] += step * (trial[k] - rates[k])
    raise ValueError("nonnegative fit did not converge")


def train(columns, values, indices):
    """Keep the first representative in model order, before weighting the rows."""
    kept, centered, merged = {}, {}, {}
    for name, column in columns.items():
        x = [column[i] for i in indices]
        if name != "constant":
            if min(x) == max(x):
                if "constant" in kept:
                    merged[name] = "constant"
                else:
                    kept[name] = x
                continue
            mean = statistics.fmean(x)
            deviations = [v - mean for v in x]
            norm = math.hypot(*deviations)
            unit = [v / norm for v in deviations]
            match = next((k for k, u in centered.items() if abs(dot(unit, u)) >= 0.98), None)
            if match:
                merged[name] = match
                continue
            centered[name] = unit
        kept[name] = x
    coefficients = nnls(kept, [values[i] for i in indices])
    dependent = [name for name in kept if name not in coefficients]
    return coefficients, merged, dependent


def predict(columns, coefficients, i):
    return math.fsum(rate * columns[k][i] for k, rate in coefficients.items())


def check_half(columns, values, training, held_out, margin):
    result = {"train_n": len(training), "n": len(held_out)}
    if not training or not held_out:
        reason = f"NOT COMPARED: training={len(training)}, held_out={len(held_out)}"
        return dict(result, reason=reason, exceed=None, rate=None)
    coefficients, merged, dependent = train(columns, values, training)
    count = sum(values[i] > margin * predict(columns, coefficients, i) for i in held_out)
    return dict(result, exceed=count, rate=count / len(held_out), merged=merged, dependent=dependent)


def counted_body(body):
    # Helpers and request evaluators can run each bar. Construction runs once.
    return body is not None and body != "GeneratedStrategy"


def scanner_sites(scan, line):
    """Keep just the sites counted by the model so a trace uses the same filters."""
    sites = {}
    for group in ("precalc", "growth", "orders", "history_writes", "indicator_calls", "loops"):
        rows = scan.get(group, [])
        count = scan.get("counts", {}).get(group)
        if count is not None and count != len(rows):
            raise ValueError(f"NOT COMPARED: scan line {line} {group} count={count}, rows={len(rows)}")
        if group not in scan and count is None:
            continue
        # Precalculation vectors are storage declarations, not executable sites.
        if group != "precalc":
            rows = [r for r in rows if counted_body(r.get("body"))]
        sites[group] = [dict(group=group, line=r["line"], body=r.get("body"),
                             depth=r.get("depth"), extent=r.get("extent", [])) for r in rows]
    if "body_tokens" in scan:
        # A body total carries no source location in the inventory.
        sites["body_tokens"] = [
            dict(group="body_tokens", body=body, tokens=n, line=None, depth=None, extent=[])
            for body, n in scan["body_tokens"].items() if counted_body(body)
        ]
    return sites


@dataclass
class Run:
    probe: str
    line: int
    measured: dict
    scan_line: int
    sites: dict


def join_inputs(measure, scan, scan_list):
    reader = csv.DictReader(measure, delimiter="\t")
    headers = reader.fieldnames or []
    if not {"probe", "status"}.issubset(headers) or len(set(headers)) != len(headers):
        raise ValueError(f"NOT COMPARED: expected unique columns including probe,status; got {headers}")
    measurements = {}
    for row in reader:
        probe = row["probe"]
        if None in row:
            raise ValueError(f"NOT COMPARED: measure line {reader.line_num} has "
                             f"{len(headers) + len(row[None])} fields, expected {len(headers)}")
        key = PurePosixPath(probe or "").name
        if not key:
            raise ValueError(f"NOT COMPARED: expected a probe directory, "
                             f"measure line {reader.line_num}: {probe!r}")
        if key in measurements:
            first, previous = measurements[key]
            raise ValueError(f"NOT COMPARED: duplicate measure directory {key!r}: "
                             f"line {first} {previous['probe']!r}, line {reader.line_num} {probe!r}")
        measurements[key] = (reader.line_num, row)

    paths = list(scan_list)
    scans = {}
    scan_count = 0
    for scan_count, text in enumerate(scan, 1):
        if scan_count > len(paths):
            continue
        path = PurePosixPath(paths[scan_count - 1].strip())
        key = path.parent.name
        if path.name != "generated.cpp" or not key:
            raise ValueError(f"NOT COMPARED: expected probe/generated.cpp, line {scan_count}: {path}")
        if key in scans:
            first, _ = scans[key]
            raise ValueError(f"NOT COMPARED: duplicate scan directory {key!r}: "
                             f"line {first} {paths[first - 1].strip()}, line {scan_count} {path}")
        try:
            record = json.loads(text)
        except json.JSONDecodeError as error:
            raise ValueError(f"NOT COMPARED: scan line {scan_count} for {path}: {error}") from error
        scans[key] = (scan_count, scanner_sites(record, scan_count))
    if scan_count != len(paths) or not scan_count or not measurements:
        raise ValueError(f"NOT COMPARED: scan={scan_count}, scan-list={len(paths)}, "
                         f"measure={len(measurements)}; need aligned scans and nonempty inputs")

    runs, measure_only, excluded = [], [], []
    # Only the join uses the directory name. Sort and report the full measured name.
    for key in sorted(measurements, key=lambda k: measurements[k][1]["probe"]):
        line, row = measurements[key]
        probe = row["probe"]
        source = dict(probe=probe, line=line, status=row["status"])
        if key not in scans:
            measure_only.append(source)
        elif row["status"] != "ok":
            excluded.append(source)
        else:
            runs.append(Run(probe, line, row, *scans[key]))
    scan_only = [dict(probe=p, line=line) for p, (line, _) in scans.items() if p not in measurements]
    counts = dict(measure=len(measurements), scan=scan_count, matched=len(runs) + len(excluded),
                  ok=len(runs), excluded_count=len(excluded), measure_only_count=len(measure_only),
                  scan_only_count=len(scan_only))
    join = dict(counts, excluded=excluded, measure_only=measure_only, scan_only=scan_only)
    if measure_only or scan_only:
        join["reason"] = (f"NOT COMPARED: unmatched measurements={len(measure_only)}, "
                          f"unmatched scans={len(scan_only)}")
    return join, counts, runs


def counter_family(name):
    # Roll up split counters in each family to keep one rate per kind of work.
    words = name.lower().split("_")
    if words[-1] in {"enabled", "seconds", "bytes", "ms", "path", "name"}:
        return None
    for prefix, family in (("magnif", "magnification"), ("eval", "evaluations"),
                           ("feed", "feed_events")):
        if any(word.startswith(prefix) for word in words):
            return family
    return None


def number(run, column):
    raw = run.measured.get(column)
    if not raw or not raw.strip():
        return None
    try:
        value = float(raw)
        if math.isfinite(value) and value >= 0:
            return value
    except ValueError:
        pass
    raise ValueError(f"NOT COMPARED: measure line {run.line} {column}={raw}, "
                     "expected a finite nonnegative value")


def design(target, runs, drop):
    columns, terms = {}, {}
    dropped = dict.fromkeys(drop, "flag")
    families = {}
    if runs:
        for key in runs[0].measured:
            family = counter_family(key)
            if family:
                families.setdefault(family, []).append(key)
    unit = "seconds" if target == "run_seconds" else "bytes"
    for term in TARGETS[target]:
        name = term.name
        if name in drop:
            continue
        fields = [] if name == "constant" else families.get(name, [term.count or name])
        missing = [key for key in fields if not runs or
                   any(not (r.measured.get(key) or "").strip() for r in runs)]
        if missing:
            dropped[name] = missing
            continue
        if term.group and any(term.group not in r.sites for r in runs):
            dropped[name] = ["scan." + term.group]
            continue
        x = []
        for run in runs:
            value = sum(number(run, key) for key in fields) if fields else 1
            if term.group == "loops":
                value *= sum(1 + site["depth"] for site in run.sites["loops"])
            elif term.group:
                value *= sum(s.get("tokens", 1) for s in run.sites[term.group])
            x.append(value)
        columns[name] = x
        terms[name] = dict(model_rows=term.model.split(), units=f"{unit}/{term.unit}",
                           columns=fields, group=term.group or None)
    return columns, terms, dropped


def top_term(columns, medians, i):
    # A positive count over a zero median outranks any finite ratio.
    best, highest = "", 1.0
    for name, median in medians.items():
        value = columns[name][i]
        if value > median:
            ratio = value / median if median else math.inf
            if ratio > highest:
                best, highest = name, ratio
    return best


def fit_target(target, joined, margin, rows, drop):
    runs, values, excluded = [], [], []
    for run in joined:
        value = number(run, target)
        if value is None or value == 0:
            reason = f"NOT COMPARED: {target}={value}, relative fit needs a positive value"
            excluded.append(dict(probe=run.probe, line=run.line, value=value, reason=reason))
        else:
            runs.append(run)
            values.append(value)

    columns, terms, dropped = design(target, runs, drop)
    indices = range(len(runs))
    even, odd = indices[::2], indices[1::2]
    checks = {
        "even_to_odd": check_half(columns, values, even, odd, margin),
        "odd_to_even": check_half(columns, values, odd, even, margin),
    }
    result = dict(m=margin, n=len(runs), excluded=excluded, terms=terms, dropped=dropped,
                  checks=checks, coefficients={}, merged={}, dependent=[], largest_ratio=None, trace=[])
    if not runs:
        result["reason"] = f"NOT COMPARED: {target} has 0 positive values for {len(joined)} ok probes"
        return result

    coefficients, merged, dependent = train(columns, values, indices)
    # Keep the individual counts for diagnosis even when they share a rate.
    medians = {key: statistics.median(x) for key, x in columns.items()}
    largest = 0.0
    for i, run in enumerate(runs):
        prediction = predict(columns, coefficients, i)
        ratio = values[i] / prediction if prediction else math.inf
        largest = max(largest, ratio)
        excess = values[i] > margin * prediction
        top = top_term(columns, medians, i)
        row = dict(probe=run.probe, target=target, value=values[i], prediction=prediction,
                   ratio=ratio if math.isfinite(ratio) else "inf", top_term=top,
                   mark="UNEXPLAINED" if excess and not top else "")
        rows.append(row)
        if excess:
            term = terms.get(top, {})
            result["trace"].append(dict(
                row, measure_line=run.line, scan_line=run.scan_line,
                term_value=columns[top][i] if top else None, median=medians.get(top),
                model_rows=term.get("model_rows", []),
                scanner_rows=run.sites.get(term.get("group"), [])))
    result.update(coefficients=coefficients, merged=merged, dependent=dependent,
                  largest_ratio=largest if math.isfinite(largest) else "inf")
    return result


def fit(measure, scan, scan_list, margin=1.25, drop=None):
    names = [] if drop is None else [name.strip() for name in drop.split(",")]
    known = {term.name for terms in TARGETS.values() for term in terms}
    for name in names:
        if name not in known:
            raise ValueError(f"unknown term in --drop: {name!r}")
    if not math.isfinite(margin) or margin <= 0:
        raise ValueError("margin must be finite and positive")
    join, counts, runs = join_inputs(measure, scan, scan_list)
    targets, rows = {}, []
    for name in TARGETS:
        targets[name] = fit_target(name, runs, margin, rows, names)
        targets[name]["join_counts"] = counts
    return {"join": join, "targets": targets}, rows


def write_tsv(output, rows):
    fields = ("probe", "target", "value", "prediction", "ratio", "top_term", "mark")
    writer = csv.DictWriter(output, fields, delimiter="\t", lineterminator="\n")
    writer.writeheader()
    writer.writerows(rows)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--measure", required=True, type=Path, help="one TSV row per probe")
    parser.add_argument("--scan", required=True, type=Path, help="one scanner JSON object per line")
    parser.add_argument("--scan-list", required=True, type=Path, help="matching generated.cpp paths")
    parser.add_argument("--margin", type=float, default=1.25, help="exceedance factor (default 1.25)")
    parser.add_argument("--drop", metavar="NAME[,NAME...]", help="omit these terms from all fits")
    parser.add_argument("--json", required=True, type=Path, help="output coefficients, checks and traces")
    parser.add_argument("--tsv", required=True, type=Path, help="output per-probe predictions")
    args = parser.parse_args()
    try:
        with args.measure.open(encoding="utf-8", newline="") as measure, \
                args.scan.open(encoding="utf-8") as scan, \
                args.scan_list.open(encoding="utf-8") as paths:
            report, rows = fit(measure, scan, paths, args.margin, args.drop)
        args.json.write_text(json.dumps(report, indent=2, allow_nan=False) + "\n", encoding="utf-8")
        with args.tsv.open("w", encoding="utf-8", newline="") as output:
            write_tsv(output, rows)
    except (ValueError, OSError) as error:
        parser.error(str(error))


if __name__ == "__main__":
    main()
