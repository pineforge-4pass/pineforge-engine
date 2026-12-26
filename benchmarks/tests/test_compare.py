#!/usr/bin/env python3
"""compare.py grades a slot whose last engine run left an error log n/a.

run_all.sh leaves <slot>/_<engine>_error.log when an engine run fails. A trade
list beside that log is not this run's output (an earlier run's, or a partial
one), so compare.py must report the slot n/a with the error, not grade the
list. The scratch slot's trade list is TradingView's own tape, which grades
excellent when no error log is present (the positive control).

And every engine's list is judged by the same rules: what a run trades behind
TradingView's last entry doesn't count, and a list that doesn't name the entry
of each trade isn't marked down for it.

    python3 benchmarks/tests/test_compare.py
"""
from __future__ import annotations

import sys
import tempfile
import unittest
from pathlib import Path

REPO_ROOT = Path(__file__).resolve().parents[2]
sys.path.insert(0, str(REPO_ROOT / "benchmarks"))
import compare  # noqa: E402

TAPE = """\
Trade number,Type,Date and time,Signal,Price USDT,Size (qty),Size (value),Net PnL USDT
1,Exit long,2025-01-02 06:00,Exit,3400,1,3400,10
1,Entry long,2025-01-02 00:45,Long,3390,1,3390,10
2,Exit short,2025-01-03 21:30,Exit,3380,1,3380,5
2,Entry short,2025-01-03 07:45,Short,3385,1,3385,5
3,Exit long,2025-01-04 12:00,Exit,3420,1,3420,20
3,Entry long,2025-01-04 02:15,Long,3400,1,3400,20
"""


class ErrorLogGradesNa(unittest.TestCase):
    def setUp(self) -> None:
        tmp = tempfile.TemporaryDirectory(prefix="bench-compare-test-")
        self.addCleanup(tmp.cleanup)
        self.scratch = Path(tmp.name) / "scratch"
        self.slot = Path(tmp.name) / "001-scratch-slot"
        self.slot.mkdir()
        (self.slot / "strategy.pine").write_text("//@version=6\n")
        (self.slot / "generated.cpp").write_text("")
        (self.slot / "strategy_pyne.py").write_text("")
        (self.slot / "tv_trades.csv").write_text(TAPE)
        (self.slot / "inputs.json").write_text('{"tv_trades_csv_tz": "utc"}\n')
        for csv in ("pineforge_trades.csv", "pynecore_trades.csv"):
            (self.slot / csv).write_text(TAPE)

    def setUp_scratch(self) -> None:
        self.scratch = self.scratch.with_name(self.scratch.name + "-next")

    def grade(self, engine: str, csv: str) -> "compare.Grade":
        return compare.grade(self.slot, engine, csv, self.scratch, {})

    def test_trade_list_without_error_log_is_graded(self) -> None:
        g = self.grade("PineForge", "pineforge_trades.csv")
        self.assertEqual(compare.label_of(g), "excellent")

    def test_a_list_is_judged_in_the_steps_of_the_market(self) -> None:
        # Excellent is the same list of trades. Below it, half a tick is 0.005 and half a quantity step 0.00005:
        # the last column says whether the difference lies inside the first limits.
        for old, new, label, inside in ((",3390,1,", ",3390.005,1,", "strong", True),
                                        (",3390,1,", ",3390.02,1,", "strong", False),
                                        (",3390,1,3390,", ",3390,1.00005,3390,", "strong", True),
                                        (",3390,1,3390,", ",3390,1.0002,3390,", "weak", False)):
            with self.subTest(new):
                (self.slot / "pineforge_trades.csv").write_text(TAPE.replace(old, new))
                self.setUp_scratch()
                g = self.grade("PineForge", "pineforge_trades.csv")
                self.assertEqual((compare.label_of(g), g.result.entry_ok and g.result.qty_ok), (label, inside))

    def test_pineforge_error_log_grades_na(self) -> None:
        (self.slot / "_pineforge_error.log").write_text(
            "Traceback (most recent call last):\nFileNotFoundError: feed missing\n")
        g = self.grade("PineForge", "pineforge_trades.csv")
        self.assertEqual(compare.label_of(g), "n/a",
                         f"graded as measured: {compare.cell(g)}")
        self.assertEqual(g.reason, "run error: FileNotFoundError: feed missing")

    def test_pynecore_error_log_grades_na(self) -> None:
        (self.slot / "_pynecore_error.log").write_text("RuntimeError: security failed\n")
        g = self.grade("PyneCore", "pynecore_trades.csv")
        self.assertEqual(compare.label_of(g), "n/a",
                         f"graded as measured: {compare.cell(g)}")
        self.assertEqual(g.reason, "PyneCore runtime error: RuntimeError: security failed")

    def test_a_trade_behind_tradingviews_last_entry_does_not_count(self) -> None:
        # The run goes on to the end of the price file. TradingView's list ends with the entry of 02:15.
        def with_a_trade_at(entry: str, exit_: str) -> str:
            return TAPE + f"4,Exit long,{exit_},Exit,3405,1,3405,5\n4,Entry long,{entry},Long,3400.5,1,3400.5,5\n"

        for engine, csv in (("PineForge", "pineforge_trades.csv"), ("PyneCore", "pynecore_trades.csv")):
            for entry, exit_, excellent in (("2025-01-04 02:30", "2025-01-04 02:45", True),
                                            ("2025-01-03 22:00", "2025-01-03 23:00", False)):
                with self.subTest(engine=engine, entry=entry):
                    (self.slot / csv).write_text(with_a_trade_at(entry, exit_))
                    self.setUp_scratch()
                    g = self.grade(engine, csv)
                    self.assertEqual(compare.label_of(g) == "excellent", excellent, compare.cell(g))
                    self.assertEqual(g.emitted, 4)

    def test_a_list_that_does_not_name_its_entries_is_not_marked_down_for_it(self) -> None:
        # Two entries at one time and price: TradingView's signals tell them apart, PineForge's lists number them.
        two = ("4,Exit long,2025-01-05 12:00,Exit,3420,1,3420,20\n4,Entry long,2025-01-05 02:15,Cross,3400,1,3400,20\n"
               "5,Exit long,2025-01-05 13:00,Exit,3430,1,3430,30\n5,Entry long,2025-01-05 02:15,Stop,3400,1,3400,30\n")
        (self.slot / "tv_trades.csv").write_text(TAPE + two)

        plain = (TAPE + two).replace(",Cross,", ",,").replace(",Stop,", ",,").splitlines()

        def numbered(fourth: str, fifth: str) -> str:
            entry = {"4": fourth, "5": fifth}
            return "\n".join([plain[0] + ",Engine entry incarnation"]
                             + [f"{line},{entry.get(line[0], line[0]) if 'Entry' in line else ''}" for line in plain[1:]]) + "\n"

        both = "\n".join(plain) + "\n"
        one = "\n".join(line for line in plain if not line.startswith("5,")) + "\n"
        for name, text, excellent in (("both, not named", both, True), ("both, numbered", numbered("7", "8"), True),
                                      ("one entry in two parts", numbered("7", "7"), False), ("one of the two", one, False)):
            with self.subTest(name):
                (self.slot / "pynecore_trades.csv").write_text(text)
                self.setUp_scratch()
                g = self.grade("PyneCore", "pynecore_trades.csv")
                self.assertEqual(compare.label_of(g) == "excellent", excellent, compare.cell(g))


if __name__ == "__main__":
    unittest.main()
