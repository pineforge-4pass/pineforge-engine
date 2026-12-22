"""Runner compatibility checks, independent of a reference trade export."""

import csv
import os
import tempfile
import unittest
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
