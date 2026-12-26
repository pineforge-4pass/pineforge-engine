"""The limits in steps of the market: made-up lists on both sides of each, for prices, profits, sizes and units."""

import json
import subprocess
import sys
import tempfile
import unittest
from datetime import datetime, timedelta
from pathlib import Path

import verify_corpus as grader


CHECK = Path(grader.__file__)
# Half a tick is 0.005, and for ten pieces its money is 0.05.
UNITS = {"mintick": 0.01, "point_value": 1.0, "qty_step": 1.0}


def trades(count=10, **cells):
    """Equal long trades, one a day: a piece bought at 100.00 and sold at 110.00."""
    return [{"entry": "100.00", "exit": "110.00", "qty": "1", "pnl": "10.00", **cells} for _ in range(count)]


def tape(rows):
    """The rows as a list of trades. ``day`` moves a trade, ``signal`` stands on its exit."""
    lines = ["Trade #,Type,Signal,Date and time,Price,Qty,Net PnL\n"]
    for number, row in enumerate(rows, 1):
        day = datetime(2025, 1, 1) + timedelta(days=row.get("day", number))
        for kind, hour, signal in (("Entry", 9, ""), ("Exit", 10, row.get("signal", ""))):
            lines.append(f"{number},{kind} long,{signal},{day + timedelta(hours=hour):%Y-%m-%d %H:%M},"
                         f"{row[kind.lower()]},{row['qty']},{row['pnl']}\n")
    return "".join(lines)


def grade(recorded, ours, units=UNITS, *, files=None, **inputs):
    """The check's result for TradingView's rows and ours."""
    with tempfile.TemporaryDirectory(prefix="corpus-limits-") as folder:
        case = Path(folder)
        documents = {
            "tv_trades.csv": tape(recorded),
            "engine_trades.csv": tape(ours),
            "inputs.json": json.dumps({"tv_trades_csv_tz": "utc", "parity_profile": "strict", **units, **inputs}),
            **(files or {}),
        }
        for name, text in documents.items():
            (case / name).write_text(text, encoding="utf-8")
        return grader.analyze_strategy(case)


# Excellent means that every trade is the same (the head of verify_corpus.py), so a difference inside the first
# limits is "strong" as well. The result still says that it lies inside them.
CLOSE = "strong, inside the first limits"


class GraderLimitTests(unittest.TestCase):
    def check(self, recorded, *sides, units=UNITS, **inputs):
        """Each side: what every one of our trades holds instead, and the grade for it."""
        for cells, label in sides:
            result = grade(trades(**recorded), trades(**{**recorded, **cells}), units, **inputs)
            inside = result.count_ok and result.qty_ok and result.entry_ok and result.exit_ok and result.pnl_ok
            self.assertEqual((result.label, inside), ("strong" if label is CLOSE else label, label in (CLOSE, "excellent")),
                             (cells, result.notes))

    def test_entry_price_of_the_best_grade(self):
        self.check({}, ({"entry": "100.005"}, CLOSE), ({"entry": "100.0051"}, "strong"))

    def test_exit_price_of_the_best_grade(self):
        self.check({}, ({"exit": "110.005"}, CLOSE), ({"exit": "110.0051"}, "strong"))

    def test_profit_of_the_best_grade(self):
        # Off by the money of half a tick, and by one cent more.
        self.check({"qty": "10", "pnl": "100.00"}, ({"pnl": "100.05"}, CLOSE), ({"pnl": "100.06"}, "strong"))

    def test_a_profit_gets_its_half_tick_once_per_trade(self):
        # Both prices are half a tick better, so the profit is off by a whole one.
        result = grade(trades(qty="10", pnl="100.00"),
                       trades(qty="10", pnl="100.10", entry="99.995", exit="110.005"))
        self.assertEqual((result.entry_ok, result.exit_ok, result.pnl_ok, result.label),
                         (True, True, False, "strong"))

    def test_entry_price_of_the_second_grade(self):
        # 5 ticks.
        self.check({}, ({"entry": "100.05"}, "strong"), ({"entry": "100.0501"}, "moderate"))

    def test_exit_price_of_the_second_grade(self):
        # 25 ticks.
        self.check({}, ({"exit": "110.25"}, "strong"), ({"exit": "110.2501"}, "moderate"))

    def test_profit_of_the_second_grade(self):
        # 50 ticks for ten pieces are 5.00.
        self.check({"qty": "10", "pnl": "100.00"}, ({"pnl": "105.00"}, "strong"), ({"pnl": "105.01"}, "moderate"))

    def test_profits_are_compared_per_unit_up_to_half_a_step(self):
        # Each piece earns 10.00 in both lists; the whole profits are 5 ticks of money apart.
        for size, net, per_unit in (("100.5", "1005.00", True), ("100.51", "1005.10", False)):
            result = grade(trades(qty="100", pnl="1000.00"), trades(qty=size, pnl=net))
            self.assertEqual(result.pnl_ok, per_unit, size)

    def test_a_tick_of_a_hundred_thousandth(self):
        # Half a tick is 0.000005, and for a size of 100000 its money is 0.50.
        self.check({"entry": "1.10000", "exit": "1.20000", "qty": "100000", "pnl": "10000.00"},
                   ({"entry": "1.100005"}, CLOSE), ({"entry": "1.100006"}, "strong"),
                   ({"exit": "1.200005"}, CLOSE), ({"exit": "1.200006"}, "strong"),
                   ({"pnl": "10000.50"}, CLOSE), ({"pnl": "10000.51"}, "strong"),
                   units={**UNITS, "mintick": 0.00001})

    def test_a_tick_of_one_and_a_point_value_of_200(self):
        # Half a tick is 0.5, and its money is 100.00.
        self.check({"entry": "18000", "exit": "18010", "pnl": "2000.00"},
                   ({"entry": "18000.5"}, CLOSE), ({"entry": "18000.51"}, "strong"),
                   ({"exit": "18010.5"}, CLOSE), ({"exit": "18010.51"}, "strong"),
                   ({"pnl": "2100.00"}, CLOSE), ({"pnl": "2100.01"}, "strong"),
                   units={**UNITS, "mintick": 1.0, "point_value": 200.0})

    def check_missing(self, unit, remark, *sides):
        units = {name: value for name, value in UNITS.items() if name != unit}
        self.check({}, ({}, "excellent"), *sides, units=units)
        # Named with the best grade as with every other one.
        for cells in ({}, {"entry": "99.9"}):
            result = grade(trades(), trades(**cells), units)
            self.assertEqual((result.units_absent, result.remarks), ([unit], [remark]))
            self.assertIn(remark, result.notes)

    def test_a_missing_tick_keeps_the_percentages_and_is_named(self):
        # 0.01 % of 100.00 is 0.01 and 1 % of 10.00 is 0.10. Equal to a percentage is outside.
        self.check_missing("mintick", "mintick missing: prices and profits judged in percent",
                           ({"entry": "99.9901"}, CLOSE), ({"entry": "99.99"}, "strong"),
                           ({"pnl": "10.09"}, CLOSE), ({"pnl": "10.10"}, "strong"))

    def test_a_missing_point_value_keeps_the_percentage_of_profits_and_is_named(self):
        # The prices still have their tick.
        self.check_missing("point_value", "point_value missing: profits judged in percent",
                           ({"entry": "100.005"}, CLOSE), ({"entry": "100.0051"}, "strong"),
                           ({"pnl": "10.09"}, CLOSE), ({"pnl": "10.10"}, "strong"))

    def test_a_missing_step_keeps_two_percent_for_profits_and_is_named(self):
        self.check_missing("qty_step", grader.MISSING_UNIT_REMARKS["qty_step"])
        units = {name: value for name, value in UNITS.items() if name != "qty_step"}
        # 2 % of 102 is 2.04 and of 103 is 2.06. Each piece earns 10.00 in both lists.
        for size, net, per_unit in (("102", "1020.00", True), ("103", "1030.00", False)):
            result = grade(trades(qty="100", pnl="1000.00"), trades(qty=size, pnl=net), units)
            self.assertEqual(result.pnl_ok, per_unit, size)

    def test_a_profit_of_exactly_one_cent_is_compared(self):
        # 0.03 are 3 ticks for one piece. A profit below one cent isn't compared at all.
        # The best grade compares it like every other one.
        for net, compared, within in (("0.01", 10, False), ("0.009", 0, True)):
            result = grade(trades(pnl=net), trades(pnl="0.04"))
            self.assertEqual((len(result.pnl_deltas), result.pnl_ok, result.label), (compared, within, "strong"), net)

    def test_half_a_cent_of_rounding_stays_allowed(self):
        # For a size of 0.001 the money of 50 ticks is 0.0005, less than a recorded profit is rounded.
        self.check({"qty": "0.001", "pnl": "5.00"}, ({"pnl": "5.005"}, "excellent"), ({"pnl": "5.0051"}, "moderate"),
                   units={**UNITS, "qty_step": 0.001})

    def test_the_other_profile_is_not_milder(self):
        self.assertEqual(grader.parity_for_profile("production"), grader.parity_for_profile("strict"))
        self.check({"qty": "10", "pnl": "100.00"},
                   ({"entry": "100.005"}, CLOSE), ({"entry": "100.0051"}, "strong"),
                   ({"exit": "110.005"}, CLOSE), ({"exit": "110.0051"}, "strong"),
                   ({"pnl": "100.05"}, CLOSE), ({"pnl": "100.06"}, "strong"),
                   parity_profile="production")

    def test_history_ticks_not_compared_stand_beside_the_grade(self):
        result = grade(trades(), trades(), files={
            "strategy.pine": '//@version=6\nstrategy("T", calc_on_every_history_tick = true)\n',
            "engine_history_tick_coverage.json": "no document",
        })
        self.assertEqual((result.label, result.comparison_status), ("excellent", {"history_ticks": "NOT COMPARED"}))
        self.assertTrue(result.notes.startswith("history_ticks NOT COMPARED: "), result.notes)


NO_STEP = {name: value for name, value in UNITS.items() if name != "qty_step"}


def from_day(first, rows):
    """The rows on days of their own, so that both lists agree on the days."""
    return [{**row, "day": day} for day, row in enumerate(rows, first)]


class GraderSizeTests(unittest.TestCase):
    def check(self, recorded, ours, wrong, label, units=UNITS):
        result = grade(recorded, ours, units)
        self.assertEqual((len(result.qty_mismatches), result.qty_ok, result.label),
                         (wrong, not wrong, label), result.notes)
        return result

    def test_a_list_of_fixed_sizes(self):
        self.check(trades(qty="0.25"), trades(qty="0.250"), 0, "excellent", {**UNITS, "qty_step": 0.01})

    def test_half_a_step_is_right_and_more_is_wrong(self):
        units = {**UNITS, "qty_step": 0.001}
        for size in ("1.0005", "0.9995"):
            self.check(trades(), trades(qty=size), 0, "strong", units)
        for size in ("1.0006", "0.9994"):
            self.check(trades(), trades(qty=size), 10, "weak", units)

    def test_less_than_a_step_and_two_percent_are_not_enough(self):
        # 0.9 of a step, and one step in 10000.
        self.check(trades(qty="100"), trades(qty="100.9"), 10, "weak")
        self.check(trades(qty="10000"), trades(qty="10001"), 10, "weak")

    def test_one_wrong_size_in_a_thousand_keeps_from_the_best_grade(self):
        recorded = trades(1000)
        self.check(recorded, trades(1000), 0, "excellent")
        ours = trades(999) + trades(1, qty="2")
        self.check(recorded, ours, 1, "strong")

    def test_wrong_sizes_count_against_the_coverage(self):
        # Of 100 trades: 95 right ones are the least for strong, 90 for moderate.
        for wrong, label in ((5, "strong"), (6, "moderate"), (10, "moderate"), (11, "weak")):
            self.check(trades(100), trades(wrong, qty="2") + trades(100 - wrong), wrong, label)

    def test_pieces_of_one_fill_are_one_size(self):
        rest = from_day(2, trades(9, qty="0.3", pnl="3.00"))
        pieces = [{**trades(1, qty="0.1", pnl="1.00")[0], "day": 1},
                  {**trades(1, qty="0.2", pnl="2.00")[0], "day": 1}]
        units = {**UNITS, "qty_step": 0.1}
        # 0.25 is exactly half a step below 0.1 + 0.2, and 0.2 a whole one. The best grade needs the pieces, too.
        for size, wrong, label in (("0.3", 0, "strong"), ("0.25", 0, "strong"), ("0.2", 1, "moderate")):
            whole = from_day(1, trades(1, qty=size, pnl="3.00"))
            self.check(pieces + rest, whole + rest, wrong, label, units)
            self.check(whole + rest, pieces + rest, wrong, label, units)
        self.check(pieces + rest, from_day(1, trades(10, qty="0.3", pnl="3.00")), 0, "strong", NO_STEP)
        self.check(pieces + rest, pieces + rest, 0, "excellent", units)

    def test_a_position_still_open_at_the_end_is_judged_too(self):
        recorded = trades(99) + trades(1, signal="Open")
        for size, wrong, label in (("1", 0, "excellent"), ("2", 1, "strong")):
            result = self.check(recorded, trades(99) + trades(1, signal="Open", qty=size), wrong, label)
            self.assertEqual(result.open_mark_pairs, 1)

    def test_a_bar_with_another_number_of_entries_is_not_judged(self):
        rest = from_day(2, trades(9))
        recorded = from_day(1, trades(1)) + from_day(1, trades(1, entry="100.10")) + rest
        result = grade(recorded, from_day(1, trades(1, qty="5")) + rest)
        self.assertEqual((result.count_abs_delta, result.qty_mismatches), (1, []))

    def test_without_a_step_only_equal_sizes_are_right(self):
        for size, wrong, label in (("10000", 0, "excellent"), ("10000.1", 10, "weak")):
            result = self.check(trades(qty="10000"), trades(qty=size), wrong, label, NO_STEP)
            self.assertIn("qty_step missing: only equal sizes are right", result.notes)

    def test_wrong_sizes_are_named_as_written(self):
        result = grade(trades(qty="1234567"), trades(9, qty="1234567") + trades(1, qty="1234568"))
        self.assertIn("qty mismatches 1: pair 9 (tv=1234567.0, eng=1234568.0)", result.notes)


MARKET = {
    "schema_version": "pineforge-corpus-market-v1",
    "market": "SYN:A",
    "price_files": ["data/a_1m.csv", "data/derived/a_15m.csv"],
    "mintick": 0.01,
    "point_value": 1,
    "qty_step": 0.0001,
}
OWN = {"mintick": 0.01, "point_value": 1.0, "qty_step": 0.0001}
OTHER_PRICES = "../../data/b_1m.csv"


class GraderUnitTests(unittest.TestCase):
    def setUp(self):
        temporary = tempfile.TemporaryDirectory(prefix="corpus-units-")
        self.addCleanup(temporary.cleanup)
        self.root = Path(temporary.name).resolve()
        self.market = self.root / "market.json"
        self.market.write_text(json.dumps(MARKET), encoding="utf-8")

    def strategy(self, name="validation/x", entry="100.006", listed=True, **inputs):
        """Ten entries that lie 0.006 from TradingView's 100.00, unless told otherwise.

        That lies inside the first limits in percent and outside of them in ticks
        of 0.01, so ``entry_ok`` shows what judged them. The grade is strong for
        both: the prices aren't the same.
        """
        folder = self.root / name
        folder.mkdir(parents=True, exist_ok=True)
        documents = {"inputs.json": json.dumps({"tv_trades_csv_tz": "utc", **inputs}),
                     "engine_trades.csv": tape(trades(entry=entry))}
        if listed:
            documents["tv_trades.csv"] = tape(trades())
        for file, text in documents.items():
            (folder / file).write_text(text, encoding="utf-8")
        return folder

    def grade(self, *args, **inputs):
        return grader.analyze_strategy(self.strategy(*args, **inputs))

    def refusal(self, *args, **inputs):
        folder = self.strategy(*args, **inputs)
        with self.assertRaises(grader.UnitsError) as stop:
            grader.analyze_strategy(folder)
        return str(stop.exception)

    def test_a_strategy_on_the_markets_prices_takes_its_units(self):
        for name, inputs in (
                ("validation/default-feed", {}),
                ("validation/derived-feed", {"ohlcv_csv": "../../data/derived/a_15m.csv"}),
                ("special-validation/group/minutes", {"ohlcv_csv": "../../../data/a_1m.csv"})):
            with self.subTest(name):
                result = self.grade(name, **inputs)
                self.assertEqual((result.label, result.entry_ok, result.units_absent, result.remarks),
                                 ("strong", False, [], []))
                self.assertTrue(self.grade(name, "100.005", **inputs).entry_ok)

    def test_equal_numbers_of_its_own_may_stand_anywhere(self):
        for inputs in (
                OWN,
                {"syminfo": {"qty_step": "0.0001"}},
                {"runtime_overrides": {"mintick": 0.01, "pointvalue": 1, "qty_step": 0.0001}},
                {"runtime_overrides": {"syminfo_metadata": {"qty_step": 0.0001, "mincontract": 0.0001}}}):
            with self.subTest(str(inputs)):
                result = self.grade(**inputs)
                self.assertEqual((result.label, result.entry_ok), ("strong", False))

    def test_another_number_of_its_own_stops_the_check_and_both_are_named(self):
        for inputs, named in (
                ({"mintick": 0.1}, "mintick 0.1, and market.json names 0.01"),
                ({"mintick": 0}, "mintick 0, and market.json names 0.01"),
                ({"runtime_overrides": {"mintick": 0.25}}, "mintick 0.25, and market.json names 0.01"),
                ({"runtime_overrides": {"pointvalue": 50}}, "point_value 50, and market.json names 1"),
                ({"qty_step": 0.0001, "runtime_overrides": {"syminfo_metadata": {"qty_step": 0.001}}},
                 "qty_step 0.001, and market.json names 0.0001")):
            with self.subTest(str(inputs)):
                self.assertEqual(self.refusal(**inputs), f"NOT COMPARED: validation/x names {named} for SYN:A")

    def test_on_other_prices_a_strategy_has_to_name_all_three(self):
        reason = f"and its prices {OTHER_PRICES} aren't those of SYN:A"
        self.assertEqual(self.refusal(ohlcv_csv=OTHER_PRICES),
                         f"NOT COMPARED: validation/x names no mintick, point_value, qty_step, {reason}")
        some = {"runtime_overrides": {"mintick": 0.25, "pointvalue": 50}}
        self.assertEqual(self.refusal(ohlcv_csv=OTHER_PRICES, **some),
                         f"NOT COMPARED: validation/x names no qty_step, {reason}")
        # Judged by the tick that it names: 0.006 is less than half of 0.25, and 6 ticks of 0.001.
        for mintick, close, label in ((0.25, True, "strong"), (0.001, False, "moderate")):
            result = self.grade(ohlcv_csv=OTHER_PRICES, **{**OWN, "mintick": mintick})
            self.assertEqual((result.label, result.entry_ok), (label, close))

    def test_a_strategy_without_a_list_is_only_missing(self):
        self.assertEqual(self.grade(listed=False, ohlcv_csv=OTHER_PRICES).label, "missing")

    def test_a_corpus_without_the_file(self):
        self.market.unlink()
        # Someone's own corpus: judged in percent where a unit is missing, and the result says so.
        result = self.grade()
        self.assertEqual((result.label, result.entry_ok, result.units_absent, result.remarks),
                         ("strong", True, list(grader.UNITS), list(grader.MISSING_UNIT_REMARKS.values())))
        result = self.grade(mintick=0.01)
        self.assertEqual((result.label, result.entry_ok, result.units_absent),
                         ("strong", False, ["point_value", "qty_step"]))
        result = self.grade(**OWN)
        self.assertEqual((result.label, result.entry_ok), ("strong", False))

    def test_a_broken_file_stops_the_check(self):
        for text in ("{", "[]", *(json.dumps(document) for document in (
                {**MARKET, "schema_version": "another"},
                {**MARKET, "price_files": "data/a_1m.csv"},
                {**MARKET, "mintick": 0},
                {key: value for key, value in MARKET.items() if key != "qty_step"}))):
            with self.subTest(text):
                self.market.write_text(text, encoding="utf-8")
                self.assertIn(f"NOT COMPARED: {self.market} is no market file", self.refusal(**OWN))

    def test_a_folder_outside_a_corpus_is_judged_as_before(self):
        # Beside the market file, and in a folder of another name.
        for name in ("a-folder", "standard/x"):
            with self.subTest(name):
                result = self.grade(name)
                self.assertEqual((result.label, result.entry_ok, result.units_absent, result.remarks),
                                 ("strong", True, list(grader.UNITS), list(grader.MISSING_UNIT_REMARKS.values())))

    def run_grader(self, *arguments):
        return subprocess.run([sys.executable, str(CHECK), "--corpus-root", str(self.root),
                               *arguments], capture_output=True, text=True)

    def test_the_command_line_stops_with_the_name(self):
        self.strategy("validation/a", "100.00")
        folder = self.strategy("validation/b", ohlcv_csv=OTHER_PRICES)
        for selection in (["--all", "--quiet"], ["--category", "validation"], [str(folder)]):
            with self.subTest(str(selection)):
                run = self.run_grader(*selection)
                self.assertEqual(run.returncode, 1)
                self.assertIn("error: NOT COMPARED: validation/b names no mintick, point_value, qty_step", run.stderr)
                self.assertNotIn("Verified", run.stdout)

    def test_the_command_line_says_what_was_judged_in_percent(self):
        for name, said in (("a-folder", True), ("validation/x", False)):
            run = self.run_grader(str(self.strategy(name, "100.00")))
            self.assertEqual(run.returncode, 0, run.stderr)
            for remark in grader.MISSING_UNIT_REMARKS.values():
                self.assertEqual(remark in run.stdout, said, run.stdout)


if __name__ == "__main__":
    unittest.main()
