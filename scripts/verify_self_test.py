#!/usr/bin/env python3
"""verify_self_test.py — the validator-of-the-validator.

A skeptic's objection to "231/232 trade-for-trade": *does the scorer actually
catch a wrong trade, or does it silently drop mismatches and still say
"excellent"?* This self-test takes a real probe with thousands of trades,
spoils a copy of our list and asks `verify_corpus.py` for its grade again.

One trade is enough: with one trade missing, one that stands twice, one price
one step off, one other size or one other side the list is no longer excellent.
Excellent means that our list is TradingView's list. A list that is wrong as a
whole gets a grade that fails.

Exit 0 iff the untouched list is excellent and every spoiled one falls. Without
the corpus there is nothing to spoil, and the test fails.
"""
from __future__ import annotations

import csv
import shutil
import subprocess
import sys
import tempfile
from pathlib import Path

REPO = Path(__file__).resolve().parent.parent
VERIFY = REPO / "scripts" / "verify_corpus.py"
PROBE = REPO / "corpus" / "validation" / "ta-macd-12-26-9-line-signal-cross-01"


def grade(strategy_dir: Path) -> tuple[str, bool]:
    """The grade that verify_corpus.py prints, and whether its exit code is a pass."""
    proc = subprocess.run(
        [sys.executable, str(VERIFY), str(strategy_dir)],
        capture_output=True, text=True,
    )
    said = [line.split("->", 1)[1].split()[0] for line in proc.stdout.splitlines()
            if line.startswith("  -> ")]
    return (said[-1] if said else "no grade"), proc.returncode == 0


def read_rows(path: Path) -> tuple[list[str], list[list[str]]]:
    with path.open(encoding="utf-8-sig") as f:
        r = list(csv.reader(f))
    return r[0], r[1:]


def write_rows(path: Path, header: list[str], rows: list[list[str]]) -> None:
    with path.open("w", newline="", encoding="utf-8") as f:
        w = csv.writer(f)
        w.writerow(header)
        w.writerows(rows)


def main() -> int:
    if not PROBE.is_dir():
        print(f"NOT COMPARED: {PROBE} is missing; run: git submodule update --init --checkout corpus")
        return 1

    passed = 0
    failed = 0

    def check(name: str, cond: bool) -> None:
        nonlocal passed, failed
        if cond:
            passed += 1
            print(f"  OK   {name}")
        else:
            failed += 1
            print(f"  FAIL {name}")

    with tempfile.TemporaryDirectory() as td:
        work = Path(td) / PROBE.name
        shutil.copytree(PROBE, work)
        eng = work / "engine_trades.csv"
        price_col = None
        header, base_rows = read_rows(eng)
        for i, c in enumerate(header):
            if c == "Price" or c.startswith("Price "):
                price_col = i
                break
        type_col = header.index("Type")

        # Work in trade units (2 rows per trade) so corruptions are precise.
        pairs = [base_rows[i:i + 2] for i in range(0, len(base_rows), 2)]
        n_trades = len(pairs)

        def flatten(ps):
            return [r for p in ps for r in p]

        def excellent() -> bool:
            return grade(work)[0] == "excellent"

        def passes() -> bool:
            return grade(work)[1]

        # 0. The list as it is.
        check(f"the list of {n_trades} trades is excellent", excellent())

        # 1. One trade of all of them: the list isn't TradingView's any more.
        middle = n_trades // 2

        def spoil_one(column: int, change) -> None:
            pair = [r[:] for r in pairs[middle]]
            for r in pair:
                r[column] = change(r[column])
            write_rows(eng, header, flatten(pairs[:middle] + [pair] + pairs[middle + 1:]))

        for name, rest in (("the first trade missing", pairs[1:]),
                           ("one trade in the middle missing", pairs[:middle] + pairs[middle + 1:]),
                           ("the last trade missing", pairs[:-1]),
                           ("one trade standing twice", pairs[:middle] + pairs[middle:middle + 1] + pairs[middle:])):
            write_rows(eng, header, flatten(rest))
            check(f"{name} is caught", not excellent())
        spoil_one(price_col, lambda text: f"{float(text) + 0.01:.6f}")
        check("one trade's prices one step off are caught", not excellent())
        spoil_one(header.index("Qty"), lambda text: f"{float(text) * 1.001:.6f}")
        check("one other size is caught", not excellent())
        spoil_one(type_col, lambda text: text.replace("long", "#").replace("short", "long").replace("#", "short"))
        check("one other side is caught", not excellent())

        # 2. A list that is wrong as a whole must FAIL. First every entry price by +100.
        rows = [r[:] for r in base_rows]
        for r in rows:
            if len(r) > price_col and r[type_col].lower().startswith("entry"):
                try:
                    r[price_col] = f"{float(r[price_col]) + 100.0:.6f}"
                except ValueError:
                    pass
        write_rows(eng, header, rows)
        check("gross entry-price shift (+100) fails", not passes())

        # 3. About 30% of the trades gone from the interior.
        lo, hi = int(n_trades * 0.35), int(n_trades * 0.65)
        write_rows(eng, header, flatten(pairs[:lo] + pairs[hi:]))
        check("dropping ~30% of interior trades fails", not passes())

        # 4. Every direction flipped.
        rows = [r[:] for r in base_rows]
        for r in rows:
            t = r[type_col]
            if "long" in t.lower():
                r[type_col] = t.lower().replace("long", "short")
            elif "short" in t.lower():
                r[type_col] = t.lower().replace("short", "long")
        write_rows(eng, header, rows)
        check("flipping every direction fails", not passes())

        # 5. The newer half gone: a run that ends before TradingView's did.
        write_rows(eng, header, flatten(pairs[:middle]))
        check("a list that ends halfway is caught", not excellent())

    print(f"\n{passed} passed, {failed} failed")
    return 0 if failed == 0 else 1


if __name__ == "__main__":
    sys.exit(main())
