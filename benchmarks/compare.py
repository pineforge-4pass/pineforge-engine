#!/usr/bin/env python3
"""Multi-way trade-list comparator: TV ↔ PineForge ↔ PyneCore ↔ vectorbt.

Every engine's trade list is graded against the slot's TradingView tape with
the canonical corpus rubric itself, ``scripts/verify_corpus.py::
analyze_strategy`` — the single source of truth for the tiers (align-then-trim
common match window, fragment consolidation, range-end mark pairing, the
exact-count and coverage gates, one rule of limits in steps of the market and the
``inputs.json`` overrides). The rubric reads ``<dir>/engine_trades.csv``, so
each engine's CSV is graded in a scratch directory that links the slot's
``strategy.pine``, ``inputs.json`` and tape next to that CSV. Every engine's CSV
is laid there by the same two rules (``comparable_list``): trades entered
outside TradingView's own list are left out, and a list that doesn't say which
entry a trade belongs to is not marked down for that.

Inputs per slot (every ``<NNN-slug>/`` under ``paths.STRATEGY_ROOTS``: the
public assets and, when present, the maintainer-local closed root):

    tv_trades.csv          TradingView ground truth
    pineforge_trades.csv   scripts/run_strategy.py output (run_all.sh)
    pynecore_trades.csv    private runners/run_pynecore.py output (run_all.sh, optional)
    vectorbt_trades.csv    speed/time_vectorbt.py --write-trades (optional)

An engine without output is reported ``n/a`` with its reason: the PyneSys
compile error for a slot without ``strategy_pyne.py`` (from the request ledger,
or the committed ``results/pynesys-compile-log.md`` without it), else the first
line of the runner's ``_<engine>_error.log``. A slot
whose run left that error log reads ``n/a`` even when a trade list is present:
the list is not that run's output.

Output lives in ``benchmarks/results/``:
    - trade_comparison.md   per-strategy metrics per engine
    - summary.md            the per-strategy tier table and the tallies

A closed slot is printed as ``NNN-closed`` (``paths.public_name``): its
directory name carries the TradingView author's handle. A non-excellent row
prints the rubric's failing gates, never the probe's declared ``notes``, which
describe PineForge's history on that probe, not the graded engine's run.

Usage:
    python benchmarks/compare.py
    python benchmarks/compare.py --strategy 001-analyzer-anvil-percent-costs-01
    python benchmarks/compare.py --quiet
    # stage one engine's grades, the other columns marked pending:
    python benchmarks/compare.py --engines PyneCore \
        --pending "PineForge=pending wave D (BENCH2)" --pending "vectorbt=runs in BENCH2" \
        --out-dir /tmp/bench-staged --summary-name pynecore_summary.md \
        --detail-name pynecore_trade_comparison.md
"""
from __future__ import annotations

import argparse
import csv
import json
import shutil
import sys
import tempfile
from dataclasses import dataclass
from datetime import datetime, timezone
from pathlib import Path

_SYS_BENCH = Path(__file__).resolve().parent
if str(_SYS_BENCH) not in sys.path:
    sys.path.insert(0, str(_SYS_BENCH))
from paths import BENCH, REPO_ROOT, STRATEGIES, STRATEGY_ROOTS, public_name  # noqa: E402

sys.path.insert(0, str(REPO_ROOT / "scripts"))
import verify_corpus  # noqa: E402

BENCH_DIR = BENCH
ENGINES = [("PineForge", "pineforge_trades.csv"),
           ("PyneCore", "pynecore_trades.csv"),
           ("vectorbt", "vectorbt_trades.csv")]
LABELS = ("excellent", "strong", "moderate", "weak", "minimal", "anomaly", "engine_only", "n/a")
_LABEL_EMOJI = {
    "excellent": "🟢", "strong": "🟢", "moderate": "🟡", "weak": "🟠",
    "minimal": "🔴", "anomaly": "🔵", "engine_only": "🟣", "n/a": "⚪",
}
COMPILE_LEDGER = BENCH_DIR / "_workdir" / "pynesys_requests.jsonl"
COMPILE_LOG = BENCH_DIR / "results" / "pynesys-compile-log.md"
# The column in which PineForge's lists name the entry that a trade belongs to (verify_corpus.parse_trades reads it).
ENTRY_IDENTITY = "Engine entry incarnation"
BAR_SECONDS = 15 * 60  # the chart of every slot


@dataclass
class Grade:
    engine: str
    label: str
    emitted: int = 0            # closed trades in the engine CSV (whole run)
    result: "verify_corpus.VerificationResult | None" = None
    reason: str = ""


def closed_trades(path: Path) -> int:
    """Trade numbers with both an entry and an exit row (TV-schema CSV)."""
    entries, exits = set(), set()
    with path.open(encoding="utf-8-sig", newline="") as f:
        for row in csv.DictReader(f):
            n = row.get("Trade #") or row.get("Trade number")
            (entries if row["Type"].startswith("Entry") else exits).add(n)
    return len(entries & exits)


def vectorbt_as_tv_schema(src: Path, dst: Path) -> int:
    """Rewrite vectorbt's flat CSV (id,direction,entry_time,...) in TV schema."""
    rows = []
    with src.open(encoding="utf-8-sig", newline="") as f:
        for r in csv.DictReader(f):
            side = "long" if "long" in r["direction"].lower() or r["direction"] == "buy" else "short"
            def stamp(v: str) -> str:
                v = v.strip()
                if v.replace(".", "").isdigit():
                    ts = float(v)
                    ts = ts / 1000 if ts > 10**12 else ts
                    return datetime.fromtimestamp(ts, tz=timezone.utc).strftime("%Y-%m-%d %H:%M")
                return datetime.strptime(v, "%Y-%m-%dT%H:%M:%SZ").strftime("%Y-%m-%d %H:%M")
            n = int(r["id"]) + 1
            rows.append([n, f"Exit {side}", stamp(r["exit_time"]), r["exit_price"], r["qty"], r["pnl"]])
            rows.append([n, f"Entry {side}", stamp(r["entry_time"]), r["entry_price"], r["qty"], r["pnl"]])
    with dst.open("w", newline="") as f:
        w = csv.writer(f)
        w.writerow(["Trade #", "Type", "Date and time", "Price", "Qty", "Net PnL"])
        w.writerows(rows)
    return len(rows) // 2


def comparable_list(src: Path, dst: Path, tape: Path, meta: dict) -> None:
    """Write the part of an engine's list that can be held against TradingView's, by one rule for every engine.

    The trades entered from one bar ahead of TradingView's first entry to its last entry: some of TradingView's lists
    end up to a month ahead of the price file, and a run goes on to the end of the file. run_strategy.py writes
    PineForge's lists so already.

    Where TradingView shows two entries at one time and price, the check wants to know which of them a trade belongs
    to. PineForge's lists name it in a column of their own. In a list without that column every trade is taken as an
    entry of its own."""
    entered = [t.entry_time for t in verify_corpus.parse_trades(tape, tz=verify_corpus.tv_tzinfo(meta))]
    inside = {t.trade_num for t in verify_corpus.parse_trades(src, tz=timezone.utc)
              if not entered or min(entered) - BAR_SECONDS <= t.entry_time <= max(entered)}
    with src.open(encoding="utf-8-sig", newline="") as f:
        reader = csv.DictReader(f)
        columns, rows = list(reader.fieldnames or []), list(reader)
    number = "Trade #" if "Trade #" in columns else "Trade number"
    named = ENTRY_IDENTITY in columns
    with dst.open("w", encoding="utf-8", newline="") as f:
        w = csv.DictWriter(f, columns if named else [*columns, ENTRY_IDENTITY])
        w.writeheader()
        for row in rows:
            if int(row[number]) in inside:
                w.writerow(row if named else {**row, ENTRY_IDENTITY: row[number]})


def compile_errors() -> dict[int, str]:
    """slot number -> first line of its PyneSys compile error.

    The maintainer's request ledger when it exists; else the committed request
    log, ``results/pynesys-compile-log.md``, whose table prints the same rows
    (kind, slot, outcome, message) in request order."""
    records: list[tuple[str, str, str, str]] = []
    if COMPILE_LEDGER.exists():
        for line in COMPILE_LEDGER.read_text().splitlines():
            r = json.loads(line)
            records.append((r.get("kind", ""), r.get("slot", ""), r.get("outcome", ""),
                            r.get("message", "")))
    elif COMPILE_LOG.exists():
        for line in COMPILE_LOG.read_text(encoding="utf-8").splitlines():
            cells = [c.strip() for c in line.strip().strip("|").split(" | ")]
            if len(cells) == 8 and cells[0].isdigit():
                records.append((cells[3], cells[4], cells[5], cells[6]))
    out: dict[int, str] = {}
    for kind, slot, outcome, message in records:
        if kind != "compile" or not slot[:3].isdigit():
            continue
        if outcome == "compile-error":
            out[int(slot[:3])] = message
        elif outcome == "ok":
            out.pop(int(slot[:3]), None)
    return out


def first_error_line(path: Path) -> str:
    lines = [ln.strip() for ln in path.read_text(errors="replace").splitlines() if ln.strip()]
    for ln in reversed(lines):
        if "Error" in ln or "error" in ln:
            return ln[:200]
    return (lines[-1] if lines else "no output")[:200]


def na_reason(engine: str, slot: Path, csv_name: str, errors: dict[int, str]) -> str:
    if engine == "PineForge":
        if not (slot / "generated.cpp").exists():
            return "codegen transpile error (no generated.cpp)"
        if (slot / "_pineforge_error.log").exists():
            return "run error: " + first_error_line(slot / "_pineforge_error.log")
        return f"no {csv_name}"
    if engine == "PyneCore":
        if not (slot / "strategy_pyne.py").exists():
            if int(slot.name[:3]) in errors:
                return f"PyneSys compile error: {errors[int(slot.name[:3])]}"
            return "no strategy_pyne.py"
        if (slot / "_pynecore_error.log").exists():
            return "PyneCore runtime error: " + first_error_line(slot / "_pynecore_error.log")
        return f"no {csv_name}"
    return "no strategy_vbt.py port" if not (slot / "strategy_vbt.py").exists() else f"no {csv_name}"


# Every slot runs on one market, BINANCE:ETHUSDT.P. The check judges in its steps, and a
# folder outside the corpus has to name them itself.
MARKET_UNITS = {"mintick": 0.01, "point_value": 1, "qty_step": 0.0001}


def grade(slot: Path, engine: str, csv_name: str, scratch: Path, errors: dict[int, str]) -> Grade:
    src = slot / csv_name
    if not src.exists() or (slot / f"_{engine.lower()}_error.log").exists():
        return Grade(engine, "n/a", reason=na_reason(engine, slot, csv_name, errors))
    d = scratch / engine / slot.name
    d.mkdir(parents=True, exist_ok=True)
    meta = verify_corpus.load_strategy_metadata(slot)
    tape = str(meta.get("tv_trades_csv", "tv_trades.csv"))
    for name in ("strategy.pine", tape):
        if (slot / name).exists():
            (d / name).symlink_to((slot / name).resolve())
    (d / "inputs.json").write_text(json.dumps({**MARKET_UNITS, **meta}), encoding="utf-8")
    if engine == "vectorbt":
        emitted = vectorbt_as_tv_schema(src, d / "vectorbt_as_tv.csv")
        src = d / "vectorbt_as_tv.csv"
    else:
        emitted = closed_trades(src)
    comparable_list(src, d / "engine_trades.csv", slot / tape, meta)
    return Grade(engine, "", emitted=emitted, result=verify_corpus.analyze_strategy(d))


def slot_dirs(only: str | None, folder: Path | None = None) -> list[tuple[str, Path]]:
    out = []
    for root in [folder] if folder else STRATEGY_ROOTS:
        group = "corpus" if root in (folder, STRATEGIES) else "closed"
        for d in root.iterdir():
            if d.is_dir() and d.name[:1].isdigit() and only in (None, d.name, public_name(d)):
                out.append((group, d))
    return sorted(out, key=lambda gd: (int(gd[1].name.split("-", 1)[0]), gd[1].name))


def pct(x: float) -> str:
    return f"{x * 100:.4f}%"


def cell(g: Grade) -> str:
    if g.label == "pending":
        return f"⏳ {g.reason}"
    if g.result is None:
        return f"{_LABEL_EMOJI['n/a']} n/a — {g.reason}"
    r = g.result
    eng_n, tv_n = ((r.eng_count, r.tv_count) if r.no_aligned_trades
                   else (r.eng_gate_count, r.tv_gate_count))
    return f"{_LABEL_EMOJI.get(r.label, '🔴')} {r.label} ({eng_n} / {tv_n})"


def failing_gates(r: "verify_corpus.VerificationResult") -> str:
    """A non-excellent row's failing gates, in the rubric's own words.

    ``analyze_strategy``'s ``notes`` are the probe's declared ``notes`` when
    its ``inputs.json`` carries some: prose about PineForge's history on the
    probe, which would stand in the gate column of every engine's row. The
    gate booleans are the rubric's verdict for the run graded here."""
    if r.no_aligned_trades:
        return "no aligned trades"
    failures = [text for ok, text in (
        (r.every_trade is None or r.every_trade_ok, r.every_trade and r.every_trade.counts()),
        (r.count_ok, f"count Δ {r.count_delta * 100:.2f}%"),
        (r.entry_ok, f"entry p90 {r.entry_p90 * 100:.4f}%"),
        (r.exit_ok, f"exit p90 {r.exit_p90 * 100:.4f}%"),
        (r.pnl_ok, f"pnl p90 {r.pnl_p90 * 100:.4f}%"),
        (r.qty_ok, f"other sizes {len(r.qty_mismatches)}"),
        (r.coverage_ok, f"coverage {r.coverage * 100:.1f}%"),
        (r.distinct_entry_identity_ok,
         f"distinct-entry multiplicity Δ {r.distinct_entry_mismatches}")) if not ok]
    return "; ".join(failures) or r.label


def label_of(g: Grade) -> str:
    if g.label == "pending":
        return "pending"
    return "n/a" if g.result is None else g.result.label


def detail_block(name: str, group: str, tv_raw: int, grades: list[Grade]) -> str:
    profile = next((g.result.profile for g in grades if g.result is not None), "n/a")
    lines = [f"### {name}  *({group}, profile: {profile})*", "",
             f"- TV closed trades: **{tv_raw}**"]
    for g in grades:
        if g.label == "pending":
            lines.append(f"- **{g.engine}** ⏳ {g.reason}")
            continue
        if g.result is None:
            lines.append(f"- **{g.engine}** ⚪ n/a — {g.reason}")
            continue
        r = g.result
        lines.append(
            f"- **{g.engine}** {_LABEL_EMOJI.get(r.label, '🔴')} **{r.label}**  "
            f"(emitted {g.emitted}; in window engine {r.eng_gate_count} / TV {r.tv_gate_count}; "
            f"matched {r.gating_matched_count}; coverage {r.coverage * 100:.1f}%)\n"
            f"    - count delta: `{pct(r.count_delta)}` (abs {r.count_abs_delta})\n"
            f"    - entry p90:   `{pct(r.entry_p90)}`\n"
            f"    - exit  p90:   `{pct(r.exit_p90)}`\n"
            f"    - PnL   p90:   `{pct(r.pnl_p90)}`"
            + (f"\n    - gates: {failing_gates(r)}" if r.label != "excellent" else ""))
    lines.append("")
    return "\n".join(lines)


def main(argv: list[str] | None = None) -> int:
    ap = argparse.ArgumentParser(description=__doc__,
                                 formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("--strategies", type=Path,
                    help="Grade the slot folders in this folder (default: the public ones, and the closed ones if present)")
    ap.add_argument("--strategy", help="Limit to one slot folder (e.g. 001-analyzer-anvil-percent-costs-01)")
    ap.add_argument("--quiet", action="store_true", help="Only print summary")
    ap.add_argument("--no-write", action="store_true",
                    help="Don't write Markdown reports — print to stdout instead")
    ap.add_argument("--engines", default=",".join(e for e, _ in ENGINES),
                    help="Comma list of engines to grade (default: all); the others read --pending")
    ap.add_argument("--pending", action="append", default=[], metavar="ENGINE=TEXT",
                    help="Cell text for an engine left out of --engines (repeatable; "
                         "default 'not graded')")
    ap.add_argument("--out-dir", type=Path, default=BENCH_DIR / "results")
    ap.add_argument("--summary-name", default="summary.md")
    ap.add_argument("--detail-name", default="trade_comparison.md")
    ap.add_argument("--note", default="", help="A paragraph for the top of both reports, such as the terms of the runs")
    args = ap.parse_args(argv)
    graded_engines = {e.strip() for e in args.engines.split(",") if e.strip()}
    pending = {e: "not graded" for e, _ in ENGINES}
    for item in args.pending:
        engine, _, text = item.partition("=")
        pending[engine.strip()] = text.strip()
    unknown = (graded_engines | set(pending)) - {e for e, _ in ENGINES}
    if unknown:
        ap.error(f"unknown engine(s): {', '.join(sorted(unknown))}")

    errors = compile_errors()
    rows: list[tuple[str, str, int, list[Grade]]] = []
    with tempfile.TemporaryDirectory(prefix="bench-compare-") as tmp:
        scratch = Path(tmp)
        for group, slot in slot_dirs(args.strategy, args.strategies):
            meta = verify_corpus.load_strategy_metadata(slot)
            tape = slot / str(meta.get("tv_trades_csv", "tv_trades.csv"))
            if not tape.exists():
                print(f"SKIP {public_name(slot)}: no TV tape", file=sys.stderr)
                continue
            grades = [grade(slot, e, f, scratch, errors) if e in graded_engines
                      else Grade(e, "pending", reason=pending[e])
                      for e, f in ENGINES]
            rows.append((public_name(slot), group, closed_trades(tape), grades))
            if not args.quiet:
                print(f"=== {slot.name} ({group})  TV={rows[-1][2]}")
                for g in grades:
                    print(f"  {g.engine:9s} {cell(g)}")
        shutil.rmtree(scratch, ignore_errors=True)

    groups = ["corpus", "closed"]
    present = [g for g in groups if any(r[1] == g for r in rows)]
    scope_note = ("" if graded_engines == {e for e, _ in ENGINES} else
                  f"**Staged:** graded here: {', '.join(e for e, _ in ENGINES if e in graded_engines)}; "
                  + "; ".join(f"{e}: ⏳ *{pending[e]}*" for e, _ in ENGINES if e not in graded_engines)
                  + ".\n")
    if args.note:
        scope_note = f"{args.note}\n\n{scope_note}"
    sections = [
        "# Trade comparison\n",
        scope_note,
        "Each strategy runs through PineForge, PyneCore and (where a `strategy_vbt.py` port exists) "
        "vectorbt on the same 53,929-bar Binance ETH/USDT-USDT 15m feed and is graded against its "
        "TradingView tape by the canonical corpus rubric, `scripts/verify_corpus.py::analyze_strategy` "
        "(*excellent*: every trade is the same in both lists, side, bars, prices and size, none missing "
        "and none extra; the grades below it by the 90th percentiles inside the common window, `inputs.json` "
        "overrides). PineTS runs only the canonical indicator script here and is excluded.\n",
    ]
    for name, group, tv_raw, grades in rows:
        sections.append(detail_block(name, group, tv_raw, grades))

    summary = [
        "# Summary\n",
        scope_note,
        "Match degree per the canonical corpus rubric (`scripts/verify_corpus.py::analyze_strategy`). "
        "Cells: tier (engine trades / TV trades inside the gated common window). ⚪ n/a = the engine "
        "produced no trade list for that strategy (reason in the cell).\n",
        "| Strategy | Group | Profile | TV trades | PineForge | PyneCore | vectorbt |",
        "|---|---|---|---:|---|---|---|",
    ]
    for name, group, tv_raw, grades in rows:
        profile = next((g.result.profile for g in grades if g.result is not None), "n/a")
        vbt = cell(grades[2]) if grades[2].result is not None or grades[2].label == "pending" else "—"
        summary.append(f"| {name} | {group} | {profile} | {tv_raw} | "
                       f"{cell(grades[0])} | {cell(grades[1])} | {vbt} |")
    summary.append("")
    tallies = ["## Tallies\n",
               "| Scope | Engine | Strategies graded | Trades emitted | TV trades | "
               + " | ".join(LABELS) + " |",
               "|---|---|---:|---:|---:|" + "---:|" * len(LABELS)]
    for scope in present + ["all"]:
        scoped = [r for r in rows if scope == "all" or r[1] == scope]
        tv_total = sum(r[2] for r in scoped)
        for i, (engine, _) in enumerate(ENGINES):
            gs = [r[3][i] for r in scoped]
            if engine not in graded_engines:
                continue
            if engine == "vectorbt" and not any(g.result is not None for g in gs):
                continue
            counts = {lbl: sum(1 for g in gs if label_of(g) == lbl) for lbl in LABELS}
            if engine == "vectorbt":
                counts["n/a"] = 0
                graded = sum(1 for g in gs if g.result is not None)
                tv_scope = sum(r[2] for r, g in zip(scoped, gs) if g.result is not None)
            else:
                graded = len(gs)
                tv_scope = tv_total
            emitted = sum(g.emitted for g in gs)
            tallies.append(f"| {scope} ({len(scoped)}) | {engine} | {graded} | {emitted:,} | "
                           f"{tv_scope:,} | " + " | ".join(str(counts[l]) for l in LABELS) + " |")
    tallies.append("")

    # Every non-excellent row with the canonical rubric's failing gates (its
    # notes): count -> missing/extra trades, entry/exit -> fill prices, pnl ->
    # money drift, coverage -> reproduced only a slice of TV's history.
    for i, (engine, _) in enumerate(ENGINES):
        if engine not in graded_engines:
            continue
        bad = [(r, r[3][i]) for r in rows if label_of(r[3][i]) not in ("excellent", "pending")]
        if engine == "vectorbt":
            bad = [(r, g) for r, g in bad if g.result is not None]
        if not bad:
            continue
        gate_counts: dict[str, int] = {}
        tallies += [f"## {engine}: non-excellent rows\n",
                    "| Strategy | Group | Tier | Failing gates / reason | count Δ (abs) | entry p90 | "
                    "exit p90 | PnL p90 | coverage |",
                    "|---|---|---|---|---:|---:|---:|---:|---:|"]
        for (name, group, _tv, _gs), g in bad:
            if g.result is None:
                gate_counts["n/a"] = gate_counts.get("n/a", 0) + 1
                tallies.append(f"| {name} | {group} | n/a | {g.reason} | | | | | |")
                continue
            r = g.result
            gates = [k for k, ok in (("count", r.count_ok), ("entry", r.entry_ok), ("exit", r.exit_ok),
                                     ("pnl", r.pnl_ok), ("coverage", r.coverage_ok),
                                     ("distinct-entry", r.distinct_entry_identity_ok)) if not ok]
            key = "+".join(gates) or "none"
            gate_counts[key] = gate_counts.get(key, 0) + 1
            tallies.append(f"| {name} | {group} | {r.label} | {failing_gates(r)} | "
                           f"{pct(r.count_delta)} ({r.count_abs_delta}) | {pct(r.entry_p90)} | "
                           f"{pct(r.exit_p90)} | {pct(r.pnl_p90)} | {r.coverage * 100:.1f}% |")
        tallies += ["", f"{engine} non-excellent rows by failing-gate set: "
                    + ", ".join(f"{k} {v}" for k, v in sorted(gate_counts.items(),
                                                               key=lambda kv: (-kv[1], kv[0]))) + ".", ""]

    text_summary = "\n".join(summary + tallies)
    if args.no_write:
        print("\n".join(sections))
        print(text_summary)
    else:
        out_dir = args.out_dir.resolve()
        out_dir.mkdir(parents=True, exist_ok=True)
        (out_dir / args.detail_name).write_text("\n".join(sections), encoding="utf-8")
        (out_dir / args.summary_name).write_text(text_summary, encoding="utf-8")
        print(f"wrote {out_dir / args.detail_name}")
        print(f"wrote {out_dir / args.summary_name}")
        print()
        print("\n".join(tallies[:tallies.index("") + 1]))
    return 0


if __name__ == "__main__":
    sys.exit(main())
