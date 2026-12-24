"""Runner compatibility checks, independent of a reference trade export."""

import contextlib
import csv
import ctypes
import io
import json
import math
import os
import random
import struct
import sys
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


class RunnerSelectionTests(unittest.TestCase):
    def setUp(self):
        folder = tempfile.TemporaryDirectory()
        self.addCleanup(folder.cleanup)
        self.root = Path(folder.name)
        (self.root / "build").mkdir()
        (self.root / "strategy.so").touch()
        self.bars = self.root / "bars.csv"
        self.bars.write_text("timestamp,open,high,low,close,volume\n0,5,5,5,5,1\n")
        self.strategy = Mock(declares_bar_magnifier=False)
        trade = runner.TradeC(entry_price=5, exit_price=5, qty=1, is_long=1)
        rows = (runner.TradeC * 1)(trade)
        self.strategy.run.return_value = runner._report_to_dict(
            runner.ReportC(trades=rows, trades_len=1, total_trades=1, input_bars_processed=1))
        self.trace = ["--trace-json", str(self.root / "trace.json")]

    def invoke(self, name, *flags, env=None):
        args = ["run_strategy.py", str(self.root), "--ohlcv", str(self.bars),
                "--no-trim-output", "-o", str(self.root / name / "trades.csv"), *flags]
        errors = io.StringIO()
        with patch("sys.argv", args), patch.dict(os.environ, env or {}, clear=True), \
                patch.object(runner, "REPO_ROOT", self.root), \
                patch.object(runner, "Strategy", return_value=self.strategy), \
                patch("subprocess.run", side_effect=AssertionError("unexpected build or run")), \
                contextlib.redirect_stderr(errors), contextlib.redirect_stdout(io.StringIO()):
            self.assertEqual(runner.main(), 0)
        return errors.getvalue().splitlines()

    def test_trace_defaults_to_ctypes_with_the_same_files(self):
        def files(name):
            folder = self.root / name
            return {p.name: p.read_bytes() for p in folder.iterdir()}

        self.invoke("explicit", "--runner", "ctypes", *self.trace)
        trace = self.root / "trace.json"
        expected = trace.read_bytes()
        trace.rename(self.root / "expected.json")
        lines = self.invoke("automatic", *self.trace, env={
            "PINEFORGE_STRATEGY_PROGRAM": sys.executable, "PINEFORGE_STRATEGY_RUNNER": ""})
        self.assertEqual(len(lines), 1)
        self.assertRegex(lines[0], r"ctypes.*trace")
        self.assertEqual(files("automatic"), files("explicit"))
        self.assertEqual(trace.read_bytes(), expected)
        self.assertEqual(self.strategy.run.call_count, 2)
        self.assertTrue(self.strategy.run.call_args.kwargs["trace_enabled"])

    def test_program_refuses_trace_without_running_ctypes(self):
        for flags in (["--runner", "program"], []):
            env = {"PINEFORGE_STRATEGY_PROGRAM": sys.executable}
            if not flags:
                env["PINEFORGE_STRATEGY_RUNNER"] = "program"
            with self.subTest(flags=flags), self.assertRaisesRegex(SystemExit, "program.*trace"):
                self.invoke("explicit", *flags, *self.trace, env=env)
            self.strategy.run.assert_not_called()
            self.assertFalse((self.root / "explicit" / "trades.csv").exists())

    def test_missing_program_defaults_to_ctypes_without_building(self):
        lines = self.invoke("automatic")
        self.assertEqual(len(lines), 1)
        self.assertRegex(lines[0], r"ctypes.*pineforge-run")
        self.strategy.run.assert_called_once()
        self.assertTrue((self.root / "automatic" / "trades.csv").is_file())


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

    def test_every_field_of_the_market_is_taken(self):
        texts = {"ticker": "LANTERN", "country": "NL", "session_kind": "extended", "sector": "Paper"}
        numbers = {"pricescale": 100, "minmove": 5, "employees": 40.5}
        settings = {"bar_magnifier": True, "magnifier_distribution": "UNIFORM", "timezone": "UTC",
                    "mintick": 0.05}
        nothing = {"industry": "", "root": None, "delisted": True, "aliases": ["LAMP"], "shares": float("inf")}
        options = self.options(runtime_overrides={
            **texts, **numbers, **settings, **nothing, "tickerid": 4321,
            "variable_tick_size": "0.05 10 0.1", "syminfo_metadata": {"minmove": 10, "shareholders": 7}})
        # An id of digits is a text all the same, and the table counts over the flat number.
        self.assertEqual(options["syminfo_strings"], {**texts, "tickerid": "4321"})
        self.assertEqual(options["syminfo_metadata"], {**numbers, "minmove": 10, "shareholders": 7})
        self.assertEqual(options["syminfo_variable_tick_size"], "0.05 10 0.1")


class OldSettingNameTests(unittest.TestCase):
    """The setting names of 1.x that an inputs.json may still give."""

    def options(self, runtime):
        said = io.StringIO()
        with contextlib.redirect_stderr(said):
            options = runner.inputs_run_kwargs({"runtime_overrides": runtime},
                                               Path("."), Path("bars.csv"), env={})[1]
        return options, said.getvalue().splitlines()

    def take(self, given):
        """What the run gets and what the screen says, in the table and beside it."""
        (table, said), (flat, flat_said) = self.options({"syminfo_metadata": given}), self.options(given)
        self.assertEqual((flat["syminfo_metadata"], flat_said), (table["syminfo_metadata"], said))
        return table["syminfo_metadata"], said

    def test_a_setting_without_effect_is_left_out_and_said(self):
        for name in ("security_chart_only_range", "chart_ema_na_warmup"):
            with self.subTest(name=name):
                taken, said = self.take({name: 1, "series_origin_ms": 60_000})
                self.assertEqual(taken, {"series_origin_ms": 60_000})
                self.assertEqual(len(said), 1)
                self.assertIn(name, said[0])

    def test_a_renamed_setting_gets_its_new_name_and_is_said(self):
        taken, said = self.take({"security_range_start_na_warmup": 120_000})
        self.assertEqual(taken, {"security_range_start_ms": 120_000})
        self.assertEqual(len(said), 1)
        self.assertRegex(said[0], "security_range_start_na_warmup.*security_range_start_ms")

    def test_a_range_start_of_zero_still_means_the_first_loaded_bar(self):
        self.assertEqual(self.take({"security_range_start_na_warmup": 0})[0],
                         {"security_range_start_ms": None})

    def test_the_new_name_is_untouched_and_counts_beside_the_old_one(self):
        self.assertEqual(self.take({"security_range_start_ms": 60_000}),
                         ({"security_range_start_ms": 60_000}, []))
        for given in ({"security_range_start_ms": 60_000, "security_range_start_na_warmup": 120_000},
                      {"security_range_start_na_warmup": 120_000, "security_range_start_ms": 60_000}):
            with self.subTest(first=next(iter(given))):
                taken, said = self.take(given)
                self.assertEqual(taken, {"security_range_start_ms": 60_000})
                self.assertEqual(len(said), 1)

    def test_the_text_that_split_a_session_into_days_is_left_out_and_said(self):
        # A comma in the session text always begins a day now.
        options, said = self.options({"session": "1500-0500,0845-1345", "session_legs": "leg"})
        self.assertIsNone(options["syminfo_strings"])
        self.assertEqual(len(said), 1)
        self.assertIn("session_legs", said[0])

    def test_every_other_name_goes_to_the_engine_as_it_is(self):
        # The engine refuses what it no longer knows (tests/test_removed_settings.cpp).
        # expectation corrected: session_legs is handed over -> it is left out, because
        # an inputs.json of 1.x gave it for what every run does now.
        given = {"day_starts_before_first_trade": 1, "series_end_ms": 1,
                 "margin_zero_cover_full_liquidation": 1, "no_setting_of_ours": 2}
        self.assertEqual(self.take(given), (given, []))

    def test_the_hours_are_handed_over_as_they_are_written(self):
        for session in ("1800-1700", "1700-1700", "1800-1700:23456", None):
            with self.subTest(session=session):
                options, said = self.options({"session": session})
                self.assertEqual((options["syminfo_session"], said), (session, []))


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

    def test_a_table_of_price_steps_is_handed_over_as_prices_and_steps(self):
        self.lib.strategy_set_syminfo_tick_table = setter = Mock(return_value=0)
        self.execute(syminfo_variable_tick_size="0.05 10 0.1 50 0.5")
        _, prices, steps, count = setter.call_args.args
        self.assertEqual((list(prices), list(steps), count), ([10.0, 50.0], [0.05, 0.1, 0.5], 2))
        for text in ("", "0.05", "0.05 10"):
            with self.subTest(text=text), self.assertRaisesRegex(ValueError, "variable_tick_size"):
                self.execute(syminfo_variable_tick_size=text)
        setter.assert_called_once()

    def test_requested_series_begin_with_the_first_loaded_bar(self):
        bars = (runner.BarC(timestamp=60_000), runner.BarC(timestamp=120_000))
        with patch.dict(os.environ, {runner.REPORT_SINK_ENV: "0"}):
            self.strategy.run(Path("bars.csv"), preloaded_bars=(bars, 2), syminfo_metadata={
                "series_origin_ms": 120_000, "security_range_start_ms": None})
        self.assertEqual(
            [call.args[1:] for call in self.lib.strategy_set_syminfo_metadata.call_args_list],
            [(b"series_origin_ms", 120_000.0), (b"security_range_start_ms", 60_000.0)])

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
        # on the 5th and 21:00 UTC on the 8th and the 9th.
        # expectation corrected: 2026-03-06 22:00 -> 2026-03-08 21:00, because Friday's close
        # counts from the opening of the pair's next day. Recorded on a chart that is open at the
        # weekend: until Sunday evening, on Saturday too, the rate is Thursday's close.
        opens = _opens(_at("2026-03-04 00:00 +0000"), 7 * 24, 60)
        closes = {"2026-03-05": 1.5, "2026-03-06": 1.25, "2026-03-09": 1.6}
        self.assertEqual(self.steps(opens, {**self.NEW_YORK, "closes": closes}), [
            (_at("2026-03-05 22:00 +0000"), 1.5), (_at("2026-03-08 21:00 +0000"), 1.25),
            (_at("2026-03-09 21:00 +0000"), 1.6)])

    def test_the_last_close_waits_for_the_pairs_next_day(self):
        # The file ends with a Friday. The recording above: a pair's days open on Sunday,
        # Monday, Tuesday, Wednesday and Thursday evening.
        opens = _opens(_at("2026-01-07 00:00 +0000"), 6 * 24, 60)
        closes = {"2026-01-08": 1.25, "2026-01-09": 1.6}
        self.assertEqual(self.steps(opens, {**self.NEW_YORK, "closes": closes}), [
            (_at("2026-01-08 22:00 +0000"), 1.25), (_at("2026-01-11 22:00 +0000"), 1.6)])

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
        # expectation corrected: -0.000000 -> 0.000000, because a value that rounds to zero has no sign.
        original = (
            b"Trade #,Type,Date and time,Price,Qty,Net PnL,Net PnL %,Favorable excursion USD,"
            b"Adverse excursion USD,Cumulative PnL,Engine entry incarnation,Engine range-end\r\n"
            b"1,Exit long,1970-01-01 00:01,12.987654,3.12345679,4.123457,5.1235,"
            b"6.123457,0.000000,7.123457,,open\r\n"
            b"1,Entry long,1970-01-01 00:00,10.123457,3.12345679,4.123457,5.1235,"
            b"6.123457,0.000000,7.123457,42,\r\n"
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

    def test_a_value_that_rounds_to_zero_has_no_sign(self):
        # expectation corrected: a small drawdown was printed as -0.000000.
        for sink in (False, True):
            with self.subTest(sink=sink):
                row = self.export(-1e-9, sink=sink)[0]
                self.assertEqual([row["Net PnL"], row["Adverse excursion USD"], row["Cumulative PnL"]],
                                 ["0.000000"] * 3)
        self.assertEqual(runner._trade_cells("Net PnL %", [-0.00001, -10.0, -0.0001])[0],
                         ["0.0000", "-10.0000", "-0.0001"])
        self.assertEqual(runner._trade_cells("Net PnL", [-10.0, -0.0, -0.000001])[0],
                         ["-10.000000", "0.000000", "-0.000001"])

    def test_cumulative_profit_rounds_after_summing_the_ledger(self):
        for sink in (False, True):
            with self.subTest(sink=sink):
                rows = self.export(16777217.0, 1.0, sink=sink)
                self.assertEqual([row["Cumulative PnL"] for row in rows[::2]],
                                 ["16777218.000000", "16777217.000000"])


class TradingViewDigitsTests(unittest.TestCase):
    """TradingView's trade list shows prices and profits as 32-bit floats.

    From 2^n to 2^(n+1) those lie 2^(n-23) apart. A cell shows the nearest one,
    in the fewest digits that read back as the same float.
    """

    def export(self, *trades):
        """The rows of the list, newest trade first. Both writers must agree."""
        usual = dict(is_long=True, entry_time=0, exit_time=60000, entry_price=1.0,
                     exit_price=1.0, qty=1.0, pnl=0.0, pnl_pct=0.0, max_runup=0.0,
                     max_drawdown=0.0)
        trades = [{**usual, **trade} for trade in trades]
        source = Mock(counts={"T": len(trades)})
        source.records.return_value = trades
        lists = []
        for given in (trades, runner._SinkRows(source, "T", dict)):
            with tempfile.TemporaryDirectory() as tmp:
                runner.write_engine_trades_csv(given, Path(tmp) / "trades.csv")
                with (Path(tmp) / "trades_tv_digits.csv").open(newline="") as stream:
                    lists.append(list(csv.DictReader(stream)))
        self.assertEqual(lists[0], lists[1])
        return lists[0]

    def test_only_the_size_keeps_all_its_digits(self):
        exit_row, entry_row = self.export(dict(
            entry_price=1234567.89, exit_price=123456.789, qty=0.30000000000000004,
            pnl=992.662865, pnl_pct=12.3456789, max_runup=4321.98765,
            max_drawdown=250.123456, _engine_total=123456789.0))
        expected = {
            "Price": "123456.79",  # 1/128 apart: 123456.7890625
            "Qty": "0.30000000000000004",
            "Net PnL": "992.66284",  # 1/16384 apart: 992.662841796875
            "Net PnL %": "12.345679",  # 1/1048576 apart: 12.3456792831...
            "Favorable excursion USD": "4321.988",  # 1/2048 apart: 4321.98779296875
            "Adverse excursion USD": "-250.12346",  # 1/65536 apart: 250.1234588623...
            "Cumulative PnL": "123456790",  # 8 apart: 123456792
        }
        self.assertEqual({column: exit_row[column] for column in expected}, expected)
        self.assertEqual(entry_row["Price"], "1234567.9")  # 1/8 apart: 1234567.875

    def test_profits_are_added_in_full_and_rounded_once(self):
        # The float nearest to 0.53 is 8891924/2^24 = 0.52999997138977. A hundred
        # of those make 52.99999713897705, which would show as 52.999996.
        rows = self.export(*[dict(pnl=0.53)] * 100)
        self.assertEqual({row["Net PnL"] for row in rows}, {"0.53"})
        self.assertEqual((rows[-1]["Cumulative PnL"], rows[0]["Cumulative PnL"]), ("0.53", "53"))

    def test_a_loss_is_rounded_like_a_gain(self):
        exit_row, _ = self.export(dict(pnl=-992.662865))
        self.assertEqual((exit_row["Net PnL"], exit_row["Cumulative PnL"]),
                         ("-992.66284", "-992.66284"))

    def test_zero_has_no_sign_and_a_whole_number_no_point(self):
        # As in the recorded list tests/fixtures/time_tradingday_tv/tv_trades.csv,
        # where a size is 1 and a trade that never lost has an adverse excursion of 0.
        exit_row, _ = self.export(dict(exit_price=20000.0, pnl=-0.0))
        self.assertEqual(
            (exit_row["Price"], exit_row["Qty"], exit_row["Net PnL"],
             exit_row["Adverse excursion USD"]),
            ("20000", "1", "0", "0"))

    def test_a_missing_number_is_an_empty_cell(self):
        # docs/pages/report-schema.md: a sum that meets a missing number is missing too.
        missing = float("nan")
        rows = self.export(dict(pnl=1.0), dict(pnl=missing, pnl_pct=missing), dict(pnl=2.0))
        self.assertEqual([row["Net PnL"] for row in rows[::2]], ["2", "", "1"])
        self.assertEqual([row["Cumulative PnL"] for row in rows[::2]], ["", "", "1"])
        self.assertEqual([row["Net PnL %"] for row in rows[::2]], ["0", "", "0"])

    def test_no_other_output_may_take_the_name_of_a_list(self):
        with tempfile.TemporaryDirectory() as tmp:
            for name in ("engine_trades_full.csv", "engine_trades_tv_digits.csv"):
                arguments = ["run_strategy.py", tmp, "--trace-json", str(Path(tmp) / name)]
                with self.subTest(name=name), patch("sys.argv", arguments), \
                        self.assertRaisesRegex(SystemExit, "names a trade list"):
                    runner.main()


class TradingViewPercentTests(unittest.TestCase):
    def export(self, *rows, capital=200.0, win=math.nan, loss=math.nan, rates=None):
        usual = dict(is_long=True, entry_time=0, exit_time=60000, entry_price=5.0,
                     exit_price=5.0, qty=2.0, pnl=0.0, pnl_pct=0.0, max_runup=0.0,
                     max_drawdown=0.0)
        trades = [{**usual, **row} for row in rows]
        source = Mock(counts={"T": len(trades)})
        source.records.return_value = trades
        report = runner.ReportC()
        report.metrics.all.largest_win_pct = win
        report.metrics.all.largest_loss_pct = loss
        outputs = []
        for given in (trades, runner._SinkRows(source, "T", dict)):
            with tempfile.TemporaryDirectory() as tmp:
                root = Path(tmp)
                (root / "strategy.so").touch()
                bars = root / "bars.csv"
                bars.write_text("timestamp,open,high,low,close,volume\n0,5,5,5,5,1\n")
                args = ["run_strategy.py", tmp, "--ohlcv", str(bars), "--no-trim-output",
                        "-o", str(root / "custom.csv")]
                with patch("sys.argv", args), patch.dict(os.environ, {}, clear=True), \
                        patch.object(runner, "Strategy") as strategy:
                    strategy.return_value.declares_bar_magnifier = False
                    strategy.return_value.run.return_value = dict(
                        runner._report_to_dict(report), trades=given, initial_capital=capital,
                        account_currency_fx_series=rates)
                    self.assertEqual(runner.main(), 0)
                outputs.append(((root / "custom_tv_percent.csv").read_bytes(),
                                (root / "custom_tv_figures.json").read_bytes()))
        self.assertEqual(*outputs)
        return list(csv.reader(io.StringIO(outputs[0][0].decode()))), json.loads(outputs[0][1])

    def test_excursions_use_the_converted_cost_and_shortest_float(self):
        # A profit of 5 at 10% implies a cost of 50, the entry fee of 1 in it. TradingView's
        # list has the fee in the base (recorded). Twice 6.17283945 rounds to 12.345679.
        rows, _ = self.export(dict(pnl=5.0, pnl_pct=10.0, entry_commission=1.0,
                                   max_runup=6.17283945, max_drawdown=0.625,
                                   _engine_total=4.0), rates=((0,), (5.0,)))
        self.assertEqual(rows, [
            ["Trade #", "Favorable excursion %", "Adverse excursion %", "Cumulative PnL %"],
            ["1", "12.345679", "-1.25", "2"],  # 4 of 200
        ])

    def test_an_even_trade_keeps_its_entry_value(self):
        # A move of 2 on 3 units pays the fee of 3 at either end. What is left of the profit
        # and of its percentage are roundings. 3.03 and 6.06 are 1 and 2 percent of 300 and
        # the entry fee; TradingView's list has it in the base (recorded).
        rows, _ = self.export(dict(entry_price=100.0, exit_price=102.0, qty=3.0, pnl=-4e-14,
                                   pnl_pct=1e-14, entry_commission=3.0, max_runup=3.03,
                                   max_drawdown=6.06))
        self.assertEqual(rows[1][:3], ["1", "1", "-2"])

    def test_the_base_of_an_excursion_is_what_the_entry_cost(self):
        # TradingView's list divides by the entry value and the entry fee in one sum, which then
        # loses the sign of the size. A unit below zero gets a fee by units back and pays one by
        # orders (both recorded). At a price below zero the two change places, recorded only
        # without a fee. The return has a base of its own for a size below zero: the value
        # without the sign and the fee as it was paid (recorded). These numbers are made up.
        fee = dict(entry_price=25.0, qty=4.0, entry_commission=5.0)
        for name, trade, best, worst, base in (
                # 4 units at 25 and the fee of 5 cost 105.
                ("a fee", dict(fee, max_runup=21.0, max_drawdown=5.25), "20", "-5", 105),
                ("no fee", dict(fee, entry_commission=0.0, max_runup=20.0, max_drawdown=5.0),
                 "20", "-5", 100),
                # -100 and -5, then -100 and 5.
                ("a size below zero, a fee by units", dict(
                    fee, qty=-4.0, entry_commission=-5.0, max_runup=-21.0, max_drawdown=-5.25),
                 "-20", "5", 95),
                ("a size below zero, a fee by orders", dict(
                    fee, qty=-4.0, max_runup=-19.0, max_drawdown=-4.75), "-20", "5", 105),
                # -100 and the fee of 5 are a cost of -95. A gain of 19 is 20 percent lost.
                ("a price below zero", dict(fee, entry_price=-25.0, max_runup=19.0,
                                            max_drawdown=4.75), "5", "-20", -95)):
            # With a list of rates the return tells the rate, and for an even trade the list.
            won = dict(pnl=base / 10, pnl_pct=10.0)
            for rates, result in ((None, {}), (None, won), (((0,), (1.0,)), {}),
                                  (((0,), (9.0,)), won)):
                with self.subTest(name=name, rates=rates, result=result):
                    rows, _ = self.export({**trade, **result}, rates=rates)
                    self.assertEqual(rows[1][1:3], [best, worst])

    def test_only_missing_entry_values_leave_excursions_blank(self):
        # A flat result still has an entry value: 5 times 2.
        rows, _ = self.export(dict(max_runup=1.0), dict(entry_price=0.0), dict(qty=0.0))
        self.assertEqual(rows[1:], [["3", "", "", "0"], ["2", "", "", "0"],
                                    ["1", "10", "0", "0"]])

    def test_cumulative_percent_rounds_once_across_blocks(self):
        # At 2^24 the floats are two apart. Add both units before
        # rounding the total, even on opposite sides of a block.
        rows, _ = self.export(*[{}] * (runner._TRADES_IN_A_BLOCK - 1),
                              dict(pnl=16777217.0), dict(pnl=1.0), capital=100.0)
        self.assertEqual([row[-1] for row in rows[1:3]], ["16777218", "16777216"])

    def test_run_figures_round_decimal_halves_away_from_zero(self):
        # The thirteenth place is a 5. Keep all twelve places, including zeros.
        _, figures = self.export(win=12.3456789012345, loss=1.9999999999995)
        self.assertEqual(figures, {"largest_win_pct": "12.345678901235",
                                   "largest_loss_pct": "2.000000000000"})


class TradeBlockTests(unittest.TestCase):
    """The writer takes the trades in blocks. What a cell says is defined for one cell."""

    def trades(self, count):
        """Trades with numbers of every kind, the same ones in every run."""
        rng = random.Random(1)
        # Beside a power of two the next floats lie unequally far.
        powers = [sign * 2.0 ** power for sign in (1, -1) for power in range(-151, 130)]
        kinds = (
            lambda: round(rng.uniform(0.01, 70000), 2),
            lambda: rng.uniform(-5000, 5000),
            lambda: rng.gauss(0, 1) * 10.0 ** rng.randint(-20, 45),
            lambda: struct.unpack("<f", rng.randbytes(4))[0],
            lambda: rng.choice((0.0, -0.0, 1e-7, 1e16, math.nan, math.inf, -math.inf)),
        )
        numbers = ("entry_price", "exit_price", "qty", "pnl_pct", "max_runup", "max_drawdown")
        trades = []
        for index in range(count):
            trade = {name: rng.choice(kinds)() for name in numbers}
            trade.update(is_long=rng.random() < 0.5, pnl=powers[index % len(powers)],
                         entry_time=rng.randrange(-10**11, 2 * 10**12),
                         exit_time=rng.randrange(-10**11, 2 * 10**12))
            if index % 3:
                trade.update(_engine_total=rng.choice(kinds)(), open_at_end=index % 5 == 1,
                             entry_incarnation=index % 7)
            trades.append(trade)
        return trades

    def cell_by_cell(self, trades):
        """The three lists, every cell made by itself."""
        numbered, total = [], 0.0
        for number, trade in enumerate(trades, 1):
            total = trade["_engine_total"] if "_engine_total" in trade else total + trade["pnl"]
            numbered.append((number, trade, total))
        texts = [io.StringIO(newline="") for _ in range(3)]
        writers = [csv.writer(text) for text in texts]
        for writer in writers:
            writer.writerow(runner._ENGINE_TRADES_HEADER)
        for number, trade, total in reversed(numbered):
            direction = "long" if trade["is_long"] else "short"
            for side in ("exit", "entry"):
                numbers = [trade[f"{side}_price"], trade["qty"], trade["pnl"], trade["pnl_pct"],
                           trade["max_runup"], -trade["max_drawdown"] or 0.0, total]
                fixed = [f"{each:.6f}" for each in numbers]
                full = [repr(each) for each in numbers]
                fixed[1] = runner.format_trade_qty(trade["qty"])
                fixed[3] = f"{trade['pnl_pct']:.4f}"
                # A value that rounds to zero has no sign.
                fixed = [text[1:] if text in ("-0.000000", "-0.0000") else text for text in fixed]
                full[3] = fixed[3]
                shown = [runner._tv_number(each, 64 if place == 1 else 32)
                         for place, each in enumerate(numbers)]
                start = [number, f"{side.title()} {direction}",
                         runner._fmt_time_utc(trade[f"{side}_time"])]
                if side == "exit":
                    end = ["", "open" if trade.get("open_at_end") else ""]
                else:
                    end = [trade.get("entry_incarnation") or "", ""]
                for writer, cells in zip(writers, (fixed, full, shown)):
                    writer.writerow([*start, *cells, *end])
        return [text.getvalue().encode() for text in texts]

    def test_a_block_writes_the_bytes_of_its_cells(self):
        block = runner._TRADES_IN_A_BLOCK
        every = self.trades(3 * block)
        for count in (0, 1, block, 3 * block - 1):
            trades = every[:count]
            expected = self.cell_by_cell(trades)
            source = Mock(counts={"T": count})
            source.records.return_value = trades
            for given in (trades, runner._SinkRows(source, "T", dict)):
                with self.subTest(count=count, road=type(given).__name__), \
                        tempfile.TemporaryDirectory() as tmp:
                    path = Path(tmp) / "trades.csv"
                    runner.write_engine_trades_csv(given, path)
                    for each, content in zip(runner._trade_csv_paths(path), expected):
                        self.assertEqual(each.read_bytes(), content, each.name)

    def calls(self, trades):
        """How many calls the writer makes for these trades."""
        count = 0

        def seen(_frame, event, _argument):
            nonlocal count
            count += event in ("call", "c_call")

        with tempfile.TemporaryDirectory() as tmp:
            before = sys.getprofile()
            sys.setprofile(seen)
            try:
                runner.write_engine_trades_csv(trades, Path(tmp) / "trades.csv")
            finally:
                sys.setprofile(before)
        return count

    def test_a_number_in_a_cell_costs_no_call(self):
        trade = dict(is_long=True, entry_time=0, exit_time=60000, entry_price=2350.25,
                     exit_price=2351.75, qty=0.4321, pnl=0.64815, pnl_pct=0.0638228,
                     max_runup=1.2345678, max_drawdown=0.87654321, _engine_total=1234.56789)
        each = (self.calls([trade] * 1280) - self.calls([trade] * 256)) / 1024
        # A trade fills two rows with seven numbers each, in three lists.
        self.assertLess(each, 2 * 7 * 3 / 2)


class ReportArrayTests(unittest.TestCase):
    """The report's arrays are read as blocks, not field by field."""

    def test_a_trade_keeps_its_fields_their_order_and_their_types(self):
        rows = (runner.TradeC * 3)()
        for index, row in enumerate(rows):
            for place, (name, kind) in enumerate(runner.TradeC._fields_, 1):
                value = 100 * index + place
                setattr(row, name, value + 0.25 if kind is ctypes.c_double else value)
        rows[1].is_long = rows[1].open_at_end = 0
        expected = [
            {name: (bool if name in ("is_long", "open_at_end") else lambda value: value)(
                getattr(row, name)) for name in (
                    "entry_time", "exit_time", "entry_price", "exit_price", "pnl", "pnl_pct",
                    "is_long", "max_runup", "max_drawdown", "qty", "commission",
                    "entry_commission", "entry_bar_index", "exit_bar_index", "open_at_end")}
            for row in rows]
        trades = runner._report_to_dict(runner.ReportC(trades=rows, trades_len=3))["trades"]
        # As text the order counts, and true is not 1.
        self.assertEqual(json.dumps(trades), json.dumps(expected))

    def steps(self, count):
        """How many instructions Python takes to read a report with so many points."""
        curve = (runner.EquityPointC * count)(
            *[(1_700_000_000_000 + 60_000 * index, 0.5, -0.5) for index in range(count)])
        report = runner.ReportC(equity_curve=curve, equity_curve_len=count)
        taken = 0

        def seen(frame, event, _argument):
            nonlocal taken
            frame.f_trace_opcodes = True
            taken += event == "opcode"
            return seen

        before = sys.gettrace()
        # Python 3.12 reports instructions only if a frame asked for them before the trace began.
        sys._getframe().f_trace_opcodes = True
        sys.settrace(seen)
        try:
            times = runner._report_to_dict(report)["equity_curve_time_ms"]
        finally:
            sys.settrace(before)
        self.assertEqual(times, [point.time_ms for point in curve])
        return taken

    def test_the_times_of_the_curve_take_no_step_for_each_point(self):
        few = self.steps(10)
        self.assertGreater(few, 0)
        self.assertEqual(self.steps(1000), few)


if __name__ == "__main__":
    unittest.main()
