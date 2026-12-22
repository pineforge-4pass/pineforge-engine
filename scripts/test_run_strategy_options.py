"""Runner compatibility checks, independent of a reference trade export."""

import csv
import json
import os
import tempfile
import unittest
from bisect import bisect_right
from datetime import datetime, timedelta
from pathlib import Path
from unittest.mock import Mock, patch

import run_strategy as runner


class LibrarySelectionTests(unittest.TestCase):
    def test_missing_named_library_uses_available_default(self):
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            (root / "strategy.so").touch()
            requested = runner.find_strategy_lib(root, "requested.so")
            self.assertEqual(requested, root / "strategy.so")

    def test_missing_default_uses_alternate_suffix(self):
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            other = root / "strategy.dylib"
            other.touch()
            self.assertEqual(runner.find_strategy_lib(root), other)
            self.assertEqual(runner.find_strategy_lib(root, other.name), other)


class InputTests(unittest.TestCase):
    def options(self, **params):
        return runner.inputs_run_kwargs(params, Path("."), Path("bars.csv"), env={})[1]

    def test_bad_lower_bound_leaves_the_start_open(self):
        self.assertIsNone(self.options(ohlcv_start_ms="yesterday")["ohlcv_start_ms"])

    def test_runtime_list_does_not_enable_the_sampler(self):
        options = self.options(runtime_overrides=[{"bar_magnifier": True}])
        self.assertFalse(options["bar_magnifier"])

    def test_magnifier_switch_is_not_given_until_a_probe_sets_it(self):
        self.assertIsNone(self.options()["bar_magnifier"])
        self.assertIs(self.options(runtime_overrides={"bar_magnifier": False})["bar_magnifier"], False)

    def test_invalid_sample_count_uses_the_default(self):
        options = self.options(runtime_overrides={"bar_magnifier": True, "magnifier_samples": "many"})
        self.assertTrue(options["bar_magnifier"])
        self.assertEqual(options["magnifier_samples"], 4)

    def test_metadata_list_does_not_declare_an_origin(self):
        options = self.options(runtime_overrides={"syminfo_metadata": [{"series_origin_ms": 1}]})
        self.assertIsNone(options["syminfo_metadata"])

    def test_environment_step_declares_only_the_minimum(self):
        _, options = runner.inputs_run_kwargs(
            {}, Path("."), Path("bars.csv"), env={runner.LANE_QTY_STEP_ENV: "0.25"})
        self.assertEqual(options["syminfo_metadata"], {"mincontract": 0.25})

    def test_unreadable_symbol_units_are_absent(self):
        for unit in ("mintick", "pointvalue"):
            with self.subTest(unit=unit):
                options = self.options(runtime_overrides={unit: "unknown"})
                self.assertIsNone(options["syminfo_" + unit])


class RuntimeTests(unittest.TestCase):
    def setUp(self):
        self.strategy = runner.Strategy.__new__(runner.Strategy)
        self.lib = Mock(spec=["strategy_create", "run_backtest_full", "report_free",
                              "strategy_free", "strategy_set_syminfo_metadata"])
        self.strategy.lib = self.lib

    def execute(self, **options):
        with patch.dict(os.environ, {runner.REPORT_SINK_ENV: "0"}):
            return self.strategy.run(Path("bars.csv"), preloaded_bars=((runner.BarC(),), 1),
                                     **options)

    def test_missing_numeric_setter_allows_the_run(self):
        del self.lib.strategy_set_syminfo_metadata
        self.execute(syminfo_metadata={"qty_step": 0.5})
        self.lib.run_backtest_full.assert_called_once()

    def test_unreadable_metadata_does_not_discard_other_numbers(self):
        self.execute(syminfo_metadata={"qty_step": 0.5, "series_origin_ms": "unknown"})
        self.lib.strategy_set_syminfo_metadata.assert_called_once_with(
            self.lib.strategy_create.return_value, b"qty_step", 0.5)
        self.lib.run_backtest_full.assert_called_once()

    def test_terminal_time_before_epoch_is_rejected(self):
        with self.assertRaisesRegex(ValueError, "report_terminal_quote"):
            self.execute(report_terminal_quote=(-60000, 2.0))
        self.lib.strategy_set_syminfo_metadata.assert_not_called()

    def test_nonpositive_terminal_prices_are_rejected(self):
        for close in (-2.5, 0.0):
            with self.subTest(close=close), self.assertRaisesRegex(ValueError, "report_terminal_quote"):
                self.execute(report_terminal_quote=(60000, close))
        self.lib.strategy_set_syminfo_metadata.assert_not_called()

    def test_unknown_sampling_grid_uses_endpoints(self):
        self.execute(bar_magnifier=True, magnifier_distribution="unknown")
        self.assertEqual(self.lib.run_backtest_full.call_args.args[7], 3)

    def test_weighting_request_without_setter_keeps_the_sampler_enabled(self):
        self.execute(bar_magnifier=True, magnifier_volume_weighted=True)
        self.assertEqual(self.lib.run_backtest_full.call_args.args[5], 1)

    def test_declaration_counts_only_when_the_switch_is_not_given(self):
        self.lib.strategy_declares_bar_magnifier = Mock(return_value=1)
        for options, switch in (({}, 1), ({"bar_magnifier": False}, 0)):
            with self.subTest(options=options):
                self.execute(**options)
                self.assertEqual(self.lib.run_backtest_full.call_args.args[5], switch)

    def test_weighting_goes_with_the_magnifier_that_runs(self):
        self.lib.strategy_declares_bar_magnifier = Mock(return_value=1)
        self.lib.strategy_set_magnifier_volume_weighted = Mock()
        self.execute(bar_magnifier=False, magnifier_volume_weighted=True)
        self.lib.strategy_set_magnifier_volume_weighted.assert_not_called()
        self.execute(magnifier_volume_weighted=True)
        self.lib.strategy_set_magnifier_volume_weighted.assert_called_once_with(
            self.lib.strategy_create.return_value, 1)


def _at(text):
    return datetime.strptime(text, "%Y-%m-%d %H:%M %z")


def _ms(moment):
    return round(moment.timestamp() * 1000)


def _opens(first, count, minutes, is_open=lambda local: True):
    bars = (first + index * timedelta(minutes=minutes) for index in range(count))
    return [opened for opened in bars if is_open(opened)]


class AccountRateTests(unittest.TestCase):
    """The first three rows are TradingView recordings: where the run begins, when
    its sessions open, and the bars with a new rate. The closes and the ends of
    the sessions in Asia are made up."""

    DAILY = "account_currency_fx_daily_close_json"
    NEW_YORK = {"timezone": "America/New_York", "trading_hours": "1700-1700"}

    def setUp(self):
        directory = tempfile.TemporaryDirectory()
        self.addCleanup(directory.cleanup)
        self.root = Path(directory.name)
        self.strategy = runner.Strategy.__new__(runner.Strategy)
        self.strategy.lib = Mock(spec=[
            "strategy_create", "run_backtest_full", "report_free", "strategy_free",
            "strategy_set_syminfo_metadata", "strategy_set_account_currency_fx_series"])
        self.curve = self.strategy.lib.strategy_set_account_currency_fx_series
        self.curve.return_value = 0

    def options(self, document, key=DAILY, **runtime):
        (self.root / "rates.json").write_text(json.dumps(document), encoding="utf-8")
        return runner.inputs_run_kwargs({"runtime_overrides": {key: "rates.json", **runtime}},
                                        self.root, self.root / "bars.csv", env={})[1]

    def points(self, feed, options):
        """Runs, and returns the times and the rates the engine was handed."""
        with patch.dict(os.environ, {runner.REPORT_SINK_ENV: "0"}):
            self.strategy.run(feed, **options)
        _, times, rates, count = self.curve.call_args.args
        return times[:count], rates[:count]

    def steps(self, opens, document, key=DAILY, **runtime):
        """The bars on which the rate changes, with the new rate. The run begins at 1."""
        bars = (runner.BarC * len(opens))()
        for index, opened in enumerate(opens):
            bars[index].timestamp = _ms(opened)
        times, rates = self.points(Path("bars.csv"), {
            **self.options(document, key, **runtime), "preloaded_bars": (bars, len(opens))})
        found, last = [], 1.0
        for opened in opens:
            point = bisect_right(times, _ms(opened))
            rate = rates[point - 1] if point else 1.0
            if rate != last:
                found.append((opened, rate))
                last = rate
        return found

    def test_chart_and_pair_around_the_clock(self):
        # Recorded: from midnight UTC, the first rate comes after 96 bars of 15 minutes.
        opens = _opens(_at("2026-01-06 00:00 +0000"), 2 * 96 + 1, 15)
        closes = {"2026-01-05": 2.0, "2026-01-06": 1.25, "2026-01-07": 1.6}
        self.assertEqual(self.steps(opens, closes), [(opens[96], 1.25), (opens[192], 1.6)])

    def test_day_and_evening_session_in_asia(self):
        # Recorded: from a Thursday morning, the first rate comes on Monday at 09:15,
        # then a new one every day at 09:15. The pair's day ends at 17:00 in New York,
        # 06:00 here. Thursday's began at 06:00, before the run; Friday's ends on
        # Saturday at 06:00, after the evening session.
        def is_open(local):
            minute, weekday = local.hour * 60 + local.minute, local.weekday()
            return (weekday < 5 and (555 <= minute < 990 or minute >= 1035)
                    or 0 < weekday < 6 and minute < 180)

        opens = _opens(_at("2026-01-08 09:15 +0800"), 6 * 96 + 1, 15, is_open)
        closes = {"2026-01-08": 2.0, "2026-01-09": 1.25, "2026-01-12": 1.6, "2026-01-13": 1.75}
        self.assertEqual(self.steps(opens, {**self.NEW_YORK, "closes": closes}), [
            (_at("2026-01-12 09:15 +0800"), 1.25),
            (_at("2026-01-13 09:15 +0800"), 1.6),
            (_at("2026-01-14 09:15 +0800"), 1.75)])

    def test_new_york_session_from_18_to_17(self):
        # Recorded: from a Tuesday at 19:00, the first rate comes on Thursday at 18:00,
        # then a new one every day at 18:00. Wednesday's day of the pair began at
        # 17:00, two hours before the run. Friday's rate waits for Sunday at 18:00.
        def is_open(local):
            weekday, hour = local.weekday(), local.hour
            return hour != 17 and weekday != 5 and not (
                weekday == 4 and hour > 17 or weekday == 6 and hour < 17)

        opens = _opens(_at("2026-01-06 19:00 -0500"), 6 * 24, 60, is_open)
        closes = {"2026-01-07": 2.0, "2026-01-08": 1.25, "2026-01-09": 1.6, "2026-01-12": 1.75}
        self.assertEqual(self.steps(opens, {**self.NEW_YORK, "closes": closes}), [
            (_at("2026-01-08 18:00 -0500"), 1.25),
            (_at("2026-01-11 18:00 -0500"), 1.6),
            (_at("2026-01-12 18:00 -0500"), 1.75)])

    def test_the_pairs_hours_follow_its_local_clock(self):
        # New York puts its clocks forward on 8 March 2026: 17:00 there is 22:00 UTC
        # on the 6th and 21:00 UTC on the 9th.
        opens = _opens(_at("2026-03-05 00:00 +0000"), 6 * 24, 60)
        closes = {"2026-03-06": 1.25, "2026-03-09": 1.6}
        self.assertEqual(self.steps(opens, {**self.NEW_YORK, "closes": closes}), [
            (_at("2026-03-06 22:00 +0000"), 1.25), (_at("2026-03-09 21:00 +0000"), 1.6)])

    def test_bars_loaded_before_the_declared_origin_do_not_count(self):
        # pineforge.h: the chart script starts on the first bar at or after
        # series_origin_ms. The day of the 5th began with the loaded bars, before it.
        opens = _opens(_at("2026-01-05 00:00 +0000"), 3 * 24, 60)
        origin = _ms(_at("2026-01-05 22:00 +0000"))
        self.assertEqual(
            self.steps(opens, {"2026-01-05": 2.0, "2026-01-06": 1.25},
                       syminfo_metadata={"series_origin_ms": origin}),
            [(_at("2026-01-07 00:00 +0000"), 1.25)])

    def test_a_magnified_run_begins_with_the_charts_first_bar(self):
        # The chart's first bar opens with the pair's day. Its first minute has no price.
        midnight, minute = _ms(_at("2026-01-06 00:00 +0000")), 60_000
        for name, stamps in (("chart.csv", (0, 15)), ("minutes.csv", (1, 15))):
            rows = "".join(f"{midnight + stamp * minute},1,1,1,1,1\n" for stamp in stamps)
            (self.root / name).write_text("timestamp,open,high,low,close,volume\n" + rows,
                                          encoding="utf-8")
        plan = runner._declared_magnifier_plan(
            {"script_tf": "15"}, self.root / "chart.csv",
            self.options({"2026-01-05": 2.0, "2026-01-06": 1.25}),
            {runner.MAGNIFIER_FEED_ENV: str(self.root / "minutes.csv")})
        self.assertEqual(self.points(plan.ohlcv_path, plan.run_kwargs),
                         ([midnight + 24 * 60 * minute], [1.25]))

    def test_a_run_without_a_whole_day_gets_a_curve_that_begins_after_it(self):
        # A conversion is na only before the first point of a curve, so there has to be one.
        opens = _opens(_at("2026-01-06 10:00 +0000"), 8, 60)
        self.assertEqual(self.steps(opens, {"2026-01-05": 2.0, "2026-01-06": 1.25}), [])
        self.assertGreater(self.curve.call_args.args[1][0], _ms(opens[-1]))

    def test_ready_points_are_handed_on_as_they_are(self):
        opens = _opens(_at("2026-01-06 00:00 +0000"), 24, 60)
        before, inside = _at("2026-01-02 08:00 +0000"), _at("2026-01-06 08:00 +0000")
        ready = {"timestamps_ms": [_ms(before), _ms(inside)], "rates": [2.0, 1.25]}
        self.assertEqual(self.steps(opens, ready, key="account_currency_fx_series_json"),
                         [(opens[0], 2.0), (inside, 1.25)])

    def test_unreadable_hours_of_the_pair_are_refused(self):
        for hours in ({"timezone": "America/New_York"}, {"trading_hours": "1700-1700"},
                      {**self.NEW_YORK, "trading_hours": "17-17"},
                      {**self.NEW_YORK, "trading_hours": "2400-1700"},
                      {**self.NEW_YORK, "timezone": "Missing/Zone"}):
            with self.subTest(hours=hours), self.assertRaisesRegex(ValueError, "rates.json"):
                self.options({**hours, "closes": {"2026-01-06": 1.25}})


class TapeTimeTests(unittest.TestCase):
    def test_single_component_zone_uses_the_export_offset(self):
        zone = runner._tv_tzinfo({"tv_trades_csv_tz": "Japan"})
        self.assertEqual(zone, runner._tv_tzinfo({}))

    def test_missing_zone_data_uses_the_export_offset(self):
        zone = runner._tv_tzinfo({"tv_trades_csv_tz": "Missing/Zone"})
        self.assertEqual(runner._parse_trade_dt("1970-01-01 08:00", zone), 0)

    def test_omitted_zone_uses_the_export_clock(self):
        # expectation corrected: 02:00 -> 08:00, because an omitted export zone uses UTC+8.
        self.assertEqual(runner._parse_trade_dt("1970-01-01 08:00", runner._tv_tzinfo({})), 0)


class TradeCsvTests(unittest.TestCase):
    def test_full_trade_csv_preserves_doubles_and_main_csv_bytes(self):
        trade = dict(is_long=True, entry_time=0, exit_time=60000,
                     entry_price=10.123456789, exit_price=12.987654321, qty=3.123456789,
                     pnl=4.123456789, pnl_pct=5.123456789, max_runup=6.123456789,
                     max_drawdown=0.000000123456789, _engine_total=7.123456789,
                     entry_incarnation=42, open_at_end=True)
        original = (
            b"Trade #,Type,Date and time,Price,Qty,Net PnL,Net PnL %,Favorable excursion USD,"
            b"Adverse excursion USD,Cumulative PnL,Engine entry incarnation,Engine range-end\r\n"
            b"1,Exit long,1970-01-01 00:01,12.987654,3.12345679,4.123457,5.1235,"
            b"6.123457,-0.000000,7.123457,,open\r\n"
            b"1,Entry long,1970-01-01 00:00,10.123457,3.12345679,4.123457,5.1235,"
            b"6.123457,-0.000000,7.123457,42,\r\n"
        )
        source = Mock(counts={"T": 1})
        source.records.return_value = [trade]
        for trades in ([trade], runner._SinkRows(source, "T", dict)):
            with self.subTest(path=type(trades).__name__), tempfile.TemporaryDirectory() as tmp:
                main = Path(tmp) / "engine_trades.csv"
                full = Path(tmp) / "engine_trades_full.csv"
                runner.write_engine_trades_csv(trades, main)
                with full.open(newline="") as f, main.open(newline="") as m:
                    precise, legacy = csv.DictReader(f), csv.DictReader(m)
                    self.assertEqual(precise.fieldnames, legacy.fieldnames)
                    rows, original_rows = list(precise), list(legacy)
                self.assertEqual(main.read_bytes(), original)
                self.assertEqual(len(rows), len(original_rows))
                for row, old, price in zip(rows, original_rows, ("exit_price", "entry_price")):
                    values = {
                        "Price": trade[price], "Qty": trade["qty"], "Net PnL": trade["pnl"],
                        "Favorable excursion USD": trade["max_runup"],
                        "Adverse excursion USD": -trade["max_drawdown"],
                        "Cumulative PnL": trade["_engine_total"],
                    }
                    for key, value in values.items():
                        self.assertEqual(float(row[key]), value, key)
                    self.assertEqual(row, {**old, **{k: repr(v) for k, v in values.items()}})

    def export(self, *profits, sink=False):
        trades = [
            dict(is_long=True, entry_time=0, exit_time=60000,
                 entry_price=1.0, exit_price=1.0000001, qty=1.000000001,
                 pnl=profit, pnl_pct=0.00001, max_runup=0.0000001,
                 max_drawdown=0.0000002)
            for profit in profits
        ]
        if sink:
            source = Mock(counts={"T": len(trades)})
            source.records.return_value = trades
            trades = runner._SinkRows(source, "T", dict)
        with tempfile.TemporaryDirectory() as tmp:
            path = Path(tmp) / "trades.csv"
            runner.write_engine_trades_csv(trades, path)
            with path.open(newline="", encoding="utf-8") as stream:
                return list(csv.DictReader(stream))

    def test_quantity_trims_zeros_after_eight_places(self):
        self.assertEqual(self.export(1.0)[0]["Qty"], "1")

    def test_prices_use_six_decimal_places(self):
        exit_row, entry_row = self.export(1.0)
        self.assertEqual((exit_row["Price"], entry_row["Price"]), ("1.000000", "1.000000"))

    def test_profit_uses_fixed_ledger_precision(self):
        rows = self.export(0.100000001, 16777217.0)
        self.assertEqual([row["Net PnL"] for row in rows[::2]], ["16777217.000000", "0.100000"])

    def test_small_percentage_uses_four_places(self):
        self.assertEqual(self.export(1.0)[0]["Net PnL %"], "0.0000")

    def test_small_runup_uses_six_places(self):
        self.assertEqual(self.export(1.0)[0]["Favorable excursion USD"], "0.000000")

    def test_small_drawdown_keeps_its_sign_when_rounded(self):
        self.assertEqual(self.export(1.0)[0]["Adverse excursion USD"], "-0.000000")

    def test_cumulative_profit_rounds_after_summing_the_ledger(self):
        for sink in (False, True):
            with self.subTest(sink=sink):
                rows = self.export(16777217.0, 1.0, sink=sink)
                self.assertEqual([row["Cumulative PnL"] for row in rows[::2]],
                                 ["16777218.000000", "16777217.000000"])


if __name__ == "__main__":
    unittest.main()
