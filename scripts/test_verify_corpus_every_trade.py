"""Excellent means every trade: made-up lists that differ in one trade, and lists that only look different.

The rule stands at the head of verify_corpus.py: our list of trades is TradingView's list, with the same side,
the same bars, the same prices and the same size in every trade, none missing and none extra.
"""

import json
import subprocess
import sys
import tempfile
import unittest
from datetime import datetime, timedelta
from pathlib import Path

import verify_corpus as grader


CHECK = Path(grader.__file__)
UNITS = {"mintick": 0.01, "point_value": 1.0, "qty_step": 1.0}
START = datetime(2025, 3, 3)
ALL_IN_OURS = "trades of TradingView's list are in ours, with the same bars, prices and sizes, and no other"


def trades(count=100, first=0, **cells):
    """Long trades, one a day: a piece bought at 100.00 at 10:00, and sold at 110.00 at 11:15 by an order named X."""
    return [{"day": day, "in": "10:00", "out": "11:15", "side": "long", "entry": "100.00", "exit": "110.00",
             "qty": "1", "pnl": "10.00", "signal": "X", "mark": "", **cells} for day in range(first, first + count)]


def change(rows, number, **cells):
    """The rows with other cells in one trade."""
    return [{**row, **cells} if at == number else row for at, row in enumerate(rows, 1)]


def write(rows, ours, hours=0):
    """The rows as a list of trades: TradingView's newer form, or ours. ``hours`` is the zone that it is written in."""
    lines = ["Trade #,Type,Date and time,Price,Qty,Net PnL,Engine entry incarnation,Engine range-end\n" if ours else
             "Trade number,Type,Date and time,Signal,Price USD,Size (qty),Net PnL USD\n"]
    for at, row in enumerate(rows, 1):
        number = row.get("number", at)
        for kind, time, price in (("Exit", row["out"], row["exit"]), ("Entry", row["in"], row["entry"])):
            hour, minute = map(int, time.split(":"))
            when = START + timedelta(days=row["day"], hours=hour + hours, minutes=minute)
            cells = [number, f"{kind} {row['side']}", f"{when:%Y-%m-%d %H:%M}"]
            if ours:
                cells += [price, row["qty"], row["pnl"], number, row["mark"] if kind == "Exit" else ""]
            else:
                cells += [row["signal"] if kind == "Exit" else "E", price, row["qty"], row["pnl"]]
            lines.append(",".join(map(str, cells)) + "\n")
    return "".join(lines)


class EveryTradeTests(unittest.TestCase):
    def folder(self, recorded, ours, units=UNITS, *, files=None, zone="utc", **inputs):
        temporary = tempfile.TemporaryDirectory(prefix="every-trade-")
        self.addCleanup(temporary.cleanup)
        case = Path(temporary.name).resolve() / "case"
        case.mkdir()
        documents = {
            "tv_trades.csv": write(recorded, False, hours=8 if zone == "asia_taipei" else 0),
            "engine_trades.csv": write(ours, True),
            "inputs.json": json.dumps({"tv_trades_csv_tz": zone, **units, **inputs}),
            **(files or {}),
        }
        for name, text in documents.items():
            (case / name).write_text(text, encoding="utf-8")
        return case

    def grade(self, *args, **options):
        return grader.analyze_strategy(self.folder(*args, **options))

    def excellent(self, *args, **options):
        result = self.grade(*args, **options)
        self.assertEqual((result.label, result.every_trade_ok), ("excellent", True), result.notes)
        return result

    def differs(self, label, first, *args, **options):
        """The grade, and the first difference in words."""
        result = self.grade(*args, **options)
        self.assertEqual((result.label, result.every_trade_ok), (label, False), result.notes)
        self.assertEqual(result.every_trade.differences[0].said, first)
        return result

    # --- one trade of a hundred is enough ---------------------------------------------------------

    def test_one_price_one_step_off(self):
        at = "TradingView's trade 17, long, entered 2025-03-19 10:00: "
        for cells, said in (({"entry": "100.01", "pnl": "9.99"}, "entry price 100, ours 100.01"),
                            ({"exit": "110.01", "pnl": "10.01"}, "exit price 110, ours 110.01"),
                            ({"entry": "100.001"}, "entry price 100, ours 100.001")):
            with self.subTest(said):
                self.differs("strong", at + said, trades(), change(trades(), 17, **cells))

    def test_one_size_less_than_half_a_step_off(self):
        self.differs("strong", "TradingView's trade 17, long, entered 2025-03-19 10:00: size 1, ours 1.4",
                     trades(), change(trades(), 17, qty="1.4", pnl="14.00"))

    def test_one_exit_on_the_next_bar_at_the_same_price(self):
        self.differs("strong", "TradingView's trade 17, long, entered 2025-03-19 10:00: closed on 2025-03-19 11:15, "
                               "ours 11:30", trades(), change(trades(), 17, out="11:30"))
        later = change(trades(), 17, out="35:30")
        self.differs("strong", "TradingView's trade 17, long, entered 2025-03-19 10:00: closed on 2025-03-19 11:15, "
                               "ours 2025-03-20 11:30", trades(), later)

    def test_one_profit_more_than_half_a_cent_off(self):
        for ours, same in (("10.005", True), ("9.995", True), ("10.0051", False), ("10.02", False)):
            with self.subTest(ours):
                lists = trades(), change(trades(), 17, pnl=ours)
                if same:
                    self.excellent(*lists)
                else:
                    self.differs("strong", "TradingView's trade 17, long, entered 2025-03-19 10:00: "
                                           f"profit 10, ours {ours}", *lists)

    def test_a_large_profit_is_the_same_number_as_tradingview_keeps(self):
        # TradingView keeps a profit as a 32-bit number. Beside 4250000 the next ones lie half a unit away, so
        # 4250000.2 is still that number and 4250000.4 already the next one.
        large = {"exit": "104.25", "qty": "1000000", "pnl": "4250000"}
        for ours, same in (("4250000.2", True), ("4249999.8", True), ("4250000.4", False), ("4249999.6", False)):
            with self.subTest(ours):
                lists = trades(**large), change(trades(**large), 17, pnl=ours)
                if same:
                    self.excellent(*lists)
                else:
                    self.differs("strong", "TradingView's trade 17, long, entered 2025-03-19 10:00: "
                                           f"profit 4250000, ours {ours}", *lists)

    def test_the_first_trade_missing_in_ours(self):
        # No range is recorded, so the window of the grades below begins at the first matched trade.
        result = self.differs("strong", "TradingView's trade 1, long, entered 2025-03-03 10:00 at 100: missing in ours",
                              trades(200), trades(199, first=1))
        self.assertEqual(result.count_abs_delta, 0)
        self.assertEqual((result.every_trade.tv_rows, result.every_trade.equal_rows), (200, 199))

    def test_one_trade_printed_as_two(self):
        pieces = [{**trades(1, qty="2", pnl="20.00")[0]}, {**trades(1)[0]}]
        self.differs("strong", "TradingView's trade 1, long, entered 2025-03-03 10:00: size 2, ours 3",
                     pieces + trades(99, first=1), trades(1, qty="3", pnl="30.00") + trades(99, first=1))

    def test_a_trade_that_only_ours_has(self):
        extra = {**trades(1, first=16)[0], "in": "12:00", "out": "13:00", "side": "short"}
        ours = trades(16) + [extra] + trades(84, first=16)
        result = self.differs("strong", "our trade 17, short, entered 2025-03-19 12:00 at 100: only in ours",
                              trades(), ours)
        self.assertEqual(result.every_trade.said(),
                         "all 100 trades of TradingView's list are in ours, but 1 is only in ours. The first: "
                         "our trade 17, short, entered 2025-03-19 12:00 at 100: only in ours")

    def test_the_other_side(self):
        result = self.grade(trades(), change(trades(), 17, side="short"))
        self.assertEqual([d.said for d in result.every_trade.differences],
                         ["TradingView's trade 17, long, entered 2025-03-19 10:00 at 100: missing in ours",
                          "our trade 17, short, entered 2025-03-19 10:00 at 100: only in ours"])
        self.assertNotEqual(result.label, "excellent")

    def test_a_row_that_stands_twice_counts_twice(self):
        twice = trades(1) + trades(100)
        self.excellent(twice, twice)
        self.assertNotEqual(self.grade(twice, trades(100)).label, "excellent")
        self.assertNotEqual(self.grade(trades(100), twice).label, "excellent")
        # The same trade twice with two profits: each has its partner, in whatever order they stand.
        two = change(twice, 1, pnl="10.30")
        self.excellent(two, change(twice, 2, pnl="10.30"))
        self.assertNotEqual(self.grade(two, twice).label, "excellent")

    # --- what isn't a difference ------------------------------------------------------------------

    def test_a_number_that_stands_twice_is_no_single_trade(self):
        # The list's reader keeps one entry row and one exit row of a number.
        double = trades() + [{**trades()[56], "number": 57}]
        result = self.differs("strong", "our trade 57 has 2 entry rows and 2 exit rows", trades(), double)
        self.assertEqual(result.every_trade.counts(), "all 100 trades of TradingView's list are in ours, "
                         "but 1 trade number has other rows than one entry and its exit")
        self.differs("strong", "TradingView's trade 57 has 2 entry rows and 2 exit rows", double, trades())

    def test_the_two_rows_of_a_trade_agree(self):
        def with_row(old, new):
            text = write(trades(), True)
            self.assertEqual(text.count(old), 1)
            return {"engine_trades.csv": text.replace(old, new)}

        exit_57 = "57,Exit long,2025-04-28 11:15,110.00,1,"
        self.differs("strong", "our trade 57 is long in one row and short in the other",
                     trades(), trades(), files=with_row(exit_57, exit_57.replace("long", "short")))
        self.differs("strong", "our trade 57 has the size 2 in one row and 1 in the other",
                     trades(), trades(), files=with_row(exit_57, exit_57.replace(",1,", ",2,")))
        half = self.differs("strong", "TradingView's trade 57, long, entered 2025-04-28 10:00 at 100: missing in ours",
                            trades(), trades(), files=with_row("57,Entry long,2025-04-28 10:00,100.00,1,10.00,57,\n", ""))
        self.assertEqual(half.every_trade.differences[1].said, "our trade 57 has 0 entry rows and 1 exit row")
        self.excellent(trades(), trades(), files=with_row(exit_57, exit_57.replace(",1,", ",1.000,")))

    def test_other_numbers_another_order_and_other_spellings(self):
        other = [{**row, "number": 500 - at, "entry": "100.0", "exit": "110", "qty": "1.000000", "pnl": "10.000000"}
                 for at, row in enumerate(trades())]
        self.excellent(trades(), other[::-1])

    def test_the_noise_of_a_floating_point_number(self):
        recorded = trades(entry="3085.74", exit="3095.74", qty="0.3")
        noisy = trades(entry="3085.7400000000002", exit="3095.7399999999998", qty="0.30000000000000004")
        units = {**UNITS, "qty_step": 0.1}
        self.excellent(recorded, noisy, units)
        self.excellent(recorded, noisy, {})
        self.assertEqual(self.grade(recorded, trades(entry="3085.7401", exit="3095.74", qty="0.3"), {}).label, "strong")

    def test_a_position_that_is_still_open_has_no_exit_yet(self):
        # TradingView's newer lists name no order there, the older ones say "Open". The price, the bar and the
        # profit that stand beside it don't count, the entry and the size do.
        for name in ("", "Open"):
            recorded = change(trades(), 100, signal=name)
            for cells in ({}, {"exit": "110.30", "pnl": "10.30"}, {"exit": "111.00", "pnl": "9.00", "out": "35:30"}):
                with self.subTest(f"{name!r} {cells}"):
                    self.excellent(recorded, change(trades(), 100, mark="open", **cells))
            for cells, said in (({"entry": "100.01"}, "entry price 100, ours 100.01"), ({"qty": "2"}, "size 1, ours 2")):
                with self.subTest(f"{name!r} {cells}"):
                    result = self.grade(recorded, change(trades(), 100, mark="open", **cells))
                    self.assertNotEqual(result.label, "excellent")
                    self.assertEqual(result.every_trade.differences[0].said,
                                     f"TradingView's trade 100, long, entered 2025-06-10 10:00: {said}")

    def test_an_open_position_in_a_list_without_our_mark(self):
        recorded = change(trades(), 100, signal="")
        # Closed in the very bar and at the very price of TradingView's mark: a list without a mark prints it so.
        self.excellent(recorded, change(trades(), 100, pnl="9.50"))
        for cells in ({"out": "10:30"}, {"out": "35:30", "exit": "111.00"}, {"exit": "110.01"}):
            with self.subTest(str(cells)):
                result = self.grade(recorded, change(trades(), 100, **cells))
                self.assertNotEqual(result.label, "excellent")
                self.assertIn("still open at the end of TradingView's list on 2025-06-10 11:15, ours closed on ",
                              result.every_trade.differences[0].said)

    def test_a_name_of_one_space_is_a_name(self):
        # The order closed the position, so its profit counts.
        recorded = trades(signal=" ")
        self.excellent(recorded, trades())
        self.assertNotEqual(self.grade(recorded, change(trades(), 100, pnl="10.50")).label, "excellent")

    def test_a_list_that_names_no_exit_says_nothing_with_it(self):
        recorded = trades(signal="")
        self.excellent(recorded, trades())
        self.assertNotEqual(self.grade(recorded, change(trades(), 100, pnl="10.50")).label, "excellent")

    def test_only_the_recorded_range_is_compared(self):
        def ms(day):
            return int((START + timedelta(days=day) - datetime(1970, 1, 1)).total_seconds() * 1000)

        ours = trades(110)
        for row in ours:
            row["day"] -= 5
        result = self.excellent(trades(), ours, tv_served_range_ms={"from": ms(0), "to": ms(100)})
        self.assertEqual(result.every_trade.outside_rows, 10)
        self.assertEqual(result.every_trade.said(),
                         f"all 100 {ALL_IN_OURS} (10 of ours lie outside the range of TradingView's run)")
        self.assertNotEqual(self.grade(trades(), ours, tv_served_range_ms={"from": ms(-1), "to": ms(100)}).label,
                            "excellent")

    def test_edge_bars_and_warm_up_bars_excuse_nothing(self):
        prices = "".join(f"{1740960000000 + day * 86400000},1,1,1,1,1\n" for day in range(100))
        files = {"ohlcv.csv": "timestamp,open,high,low,close,volume\n" + prices}
        ours = change(trades(), 1, exit="110.01")
        for more in ({}, {"trim_bars": 3}, {"warmup_bars": 5}):
            with self.subTest(str(more)):
                self.assertEqual(self.grade(trades(), ours, files=files, **more).label, "strong")

    def test_two_entries_that_tradingview_proves_need_two_of_ours(self):
        # The same bar, price and side by two orders; our rows carry one and the same number of the entry.
        both = trades(1) + trades(100)
        case = self.folder(both, both)
        recorded = (case / "tv_trades.csv").read_text(encoding="utf-8")
        (case / "tv_trades.csv").write_text(recorded.replace("1,Entry long,2025-03-03 10:00,E", "1,Entry long,2025-03-03 10:00,F", 1),
                                            encoding="utf-8")
        self.assertEqual(grader.analyze_strategy(case).label, "excellent")
        ours = (case / "engine_trades.csv").read_text(encoding="utf-8")
        (case / "engine_trades.csv").write_text(ours.replace("2,Entry long,2025-03-03 10:00,100.00,1,10.00,2,",
                                                             "2,Entry long,2025-03-03 10:00,100.00,1,10.00,1,"), encoding="utf-8")
        result = grader.analyze_strategy(case)
        self.assertEqual((result.every_trade_ok, result.distinct_entry_identity_ok), (True, False))
        self.assertNotEqual(result.label, "excellent")

    # --- what a user reads ------------------------------------------------------------------------

    def run_grader(self, folder, *arguments):
        run = subprocess.run([sys.executable, str(CHECK), str(folder), *arguments], capture_output=True, text=True)
        self.assertEqual(run.stderr, "")
        return run.stdout.splitlines()

    def test_the_first_line_of_an_equal_list(self):
        lines = self.run_grader(self.folder(trades(), trades()))
        self.assertEqual(lines[:2], ["case", f"  excellent: all 100 {ALL_IN_OURS}"])
        self.assertEqual(lines[-1], "  -> excellent")

    def test_the_first_line_names_the_first_trade_that_differs(self):
        ours = change(change(change(trades(), 17, exit="110.50", pnl="10.50"), 40, qty="2", pnl="20.00"), 41, pnl="10.10")
        folder = self.folder(trades(), ours)
        first = "TradingView's trade 17, long, entered 2025-03-19 10:00: exit price 110, ours 110.5"
        lines = self.run_grader(folder)
        self.assertEqual(lines[1], f"  strong: 3 of 100 trades differ. The first: {first}")
        self.assertNotIn(f"    {first}", lines)
        self.assertEqual(self.run_grader(folder, "--show-diffs", "2")[-3:], [
            "  the first 2 of 3 differences:",
            f"    {first}",
            "    TradingView's trade 40, long, entered 2025-04-11 10:00: size 1, ours 2"])

    def test_bars_are_named_as_tradingviews_list_prints_them(self):
        self.differs("strong", "TradingView's trade 17, long, entered 2025-03-19 18:00: closed on 2025-03-19 19:15, "
                               "ours 19:30", trades(), change(trades(), 17, out="11:30"), zone="asia_taipei")

    def test_a_run_that_goes_on_behind_tradingviews_last_bar(self):
        recorded = change(trades(), 100, signal="")
        hint = ("TradingView's run ends on 2025-06-10 11:15 with a position still open, ours goes on: "
                "cut the price file behind that bar")
        ours = change(trades(), 100, out="35:30", exit="111.00", pnl="11.00") + trades(3, first=103)
        folder = self.folder(recorded, ours)
        self.assertEqual(self.run_grader(folder)[1], f"  {hint}")
        self.assertEqual(grader.analyze_strategy(folder).range_hints, [hint])
        # Cut there, both lists are the same.
        self.excellent(recorded, change(trades(), 100, mark="open"))
        # A position that ours closed too early has another reason.
        self.assertEqual(self.grade(recorded, change(trades(), 100, out="10:30")).range_hints, [])

    def test_prices_that_begin_behind_tradingviews_first_trade(self):
        begins = START + timedelta(days=30)
        prices = "".join(f"{int((begins + timedelta(days=day) - datetime(1970, 1, 1)).total_seconds() * 1000)},1,1,1,1,1\n"
                         for day in range(80))
        files = {"ohlcv.csv": "timestamp,open,high,low,close,volume\n" + prices}
        hint = ("TradingView's first trade is on 2025-03-03 10:00, your price file begins on 2025-04-02 00:00: "
                "give prices from the beginning of TradingView's run, or export its list for dates that your prices cover")
        folder = self.folder(trades(), trades(70, first=30), files=files)
        lines = self.run_grader(folder)
        self.assertEqual(lines[1], f"  {hint}")
        self.assertTrue(lines[2].endswith(": 30 of 100 trades differ. The first: TradingView's trade 1, long, "
                                          "entered 2025-03-03 10:00 at 100: missing in ours"), lines[2])
        # Equal lists need no advice, whatever the price file holds.
        self.assertEqual(self.excellent(trades(), trades(), files=files).range_hints, [])

    def test_the_result_carries_the_comparison(self):
        result = self.grade(trades(), change(trades(), 17, exit="110.01"))
        first = "TradingView's trade 17, long, entered 2025-03-19 10:00: exit price 110, ours 110.01"
        self.assertEqual(result.report_row()["every_trade"], {
            "ok": False, "rows": 100, "equal": 99, "different": 1, "only_in_ours": 0, "ours_outside_the_range": 0,
            "first": first})
        self.assertEqual(result.grading_policy["excellent"], "every_trade")
        self.assertEqual(result.notes, f"1 of 100 trades differs. The first: {first}")

    def test_the_word_is_explained_once_for_many_strategies(self):
        with tempfile.TemporaryDirectory(prefix="every-trade-") as root:
            for name in ("a", "b"):
                source, folder = self.folder(trades(), trades()), Path(root) / "validation" / name
                folder.parent.mkdir(exist_ok=True)
                source.rename(folder)
            run = subprocess.run([sys.executable, str(CHECK), "--corpus-root", root, "--all"], capture_output=True, text=True)
            self.assertEqual(run.returncode, 0, run.stderr)
            self.assertEqual(run.stdout.count(grader.EXCELLENT_MEANS), 1)
            self.assertIn("excellent=2, ", run.stdout)


if __name__ == "__main__":
    unittest.main()
