#!/usr/bin/env python3
"""Runner tests for trade identity, quantity output, and corpus symbol metadata."""

from __future__ import annotations

import contextlib
import csv
import io
import sys
import tempfile
import unittest
from datetime import datetime, timedelta, timezone
from pathlib import Path
from unittest import mock

import run_strategy

from pf_release_run import report_trades_to_runstrategy_shape
from run_strategy import format_trade_qty, write_engine_trades_csv


class EngineEntryIdentityCsvTests(unittest.TestCase):
    def test_writer_emits_incarnation_only_on_entry_row(self) -> None:
        trade = {
            "entry_time": 1_735_689_600_000,
            "exit_time": 1_735_689_660_000,
            "entry_price": 100.0,
            "exit_price": 101.0,
            "pnl": 1.0,
            "pnl_pct": 1.0,
            "is_long": True,
            "max_runup": 1.0,
            "max_drawdown": 0.0,
            "qty": 1.0,
            "entry_incarnation": 41,
        }

        with tempfile.TemporaryDirectory() as tmp:
            path = Path(tmp) / "engine_trades.csv"
            write_engine_trades_csv([trade], path)
            with path.open(newline="", encoding="utf-8") as handle:
                rows = list(csv.DictReader(handle))

        self.assertEqual(len(rows), 2)
        self.assertEqual(rows[0]["Type"], "Exit long")
        self.assertEqual(rows[0]["Engine entry incarnation"], "")
        self.assertEqual(rows[1]["Type"], "Entry long")
        self.assertEqual(rows[1]["Engine entry incarnation"], "41")

    def test_legacy_trade_without_incarnation_stays_blank(self) -> None:
        trade = {
            "entry_time": 1_735_689_600_000,
            "exit_time": 1_735_689_660_000,
            "entry_price": 100.0,
            "exit_price": 100.0,
            "pnl": 0.0,
            "pnl_pct": 0.0,
            "is_long": False,
            "max_runup": 0.0,
            "max_drawdown": 0.0,
            "qty": 1.0,
        }

        with tempfile.TemporaryDirectory() as tmp:
            path = Path(tmp) / "engine_trades.csv"
            write_engine_trades_csv([trade], path)
            with path.open(newline="", encoding="utf-8") as handle:
                rows = list(csv.DictReader(handle))

        self.assertTrue(all(
            row["Engine entry incarnation"] == "" for row in rows))

    def test_release_report_mapping_preserves_incarnation(self) -> None:
        mapped = report_trades_to_runstrategy_shape({"trades": [{
            "entry_time": 1,
            "exit_time": 2,
            "entry_price": 100.0,
            "exit_price": 101.0,
            "pnl": 1.0,
            "pnl_pct": 1.0,
            "side": "long",
            "max_runup": 1.0,
            "max_drawdown": 0.0,
            "qty": 1.0,
            "entry_incarnation": 73,
        }]})

        self.assertEqual(mapped[0]["entry_incarnation"], 73)


class EngineTradeQtyFormatTests(unittest.TestCase):
    """The exported ``Qty`` column must carry the ledger quantity to the lot
    step: ``%g``'s 6 significant digits truncated (and sometimes rounded UP)
    every OANDA:EURUSD-scale lot (synthetic example: 54321.12 units)."""

    def test_large_lots_keep_every_lot_step_digit(self) -> None:
        self.assertEqual(format_trade_qty(923941.16), "923941.16")
        self.assertEqual(format_trade_qty(897902.68), "897902.68")
        self.assertEqual(format_trade_qty(92293.36), "92293.36")
        self.assertEqual(format_trade_qty(1000000.0), "1000000")
        self.assertEqual(format_trade_qty(8741.59), "8741.59")

    def test_binary_noise_and_trailing_zeros_are_trimmed(self) -> None:
        self.assertEqual(format_trade_qty(0.30000000000000004), "0.3")
        self.assertEqual(format_trade_qty(2.7051000000000001), "2.7051")
        self.assertEqual(format_trade_qty(1.0), "1")
        self.assertEqual(format_trade_qty(44.0), "44")
        self.assertEqual(format_trade_qty(0.0001), "0.0001")
        self.assertEqual(format_trade_qty(0.0), "0")

    def test_values_the_old_formatter_rendered_exactly_are_unchanged(self) -> None:
        for qty in (55.2872, 5.4103, 0.0196, 44.9622, 48, 7.7232, 30.3796):
            self.assertEqual(format_trade_qty(float(qty)), f"{float(qty):g}")

    def test_writer_uses_lot_faithful_qty(self) -> None:
        trade = {
            "entry_time": 1_735_689_600_000,
            "exit_time": 1_735_689_660_000,
            "entry_price": 1.08232,
            "exit_price": 1.07836,
            "pnl": -3658.81,
            "pnl_pct": -0.37,
            "is_long": True,
            "max_runup": 0.0,
            "max_drawdown": 0.0,
            "qty": 923941.16,
        }
        with tempfile.TemporaryDirectory() as tmp:
            path = Path(tmp) / "engine_trades.csv"
            write_engine_trades_csv([trade], path)
            with path.open(newline="", encoding="utf-8") as handle:
                rows = list(csv.DictReader(handle))
        self.assertEqual([row["Qty"] for row in rows], ["923941.16", "923941.16"])


class _FakeStrategy:
    calls: list[dict] = []
    declares_bar_magnifier = False

    def __init__(self, so_path: Path) -> None:
        self.lib = None

    def run(self, bars_csv: Path, params=None, **kwargs) -> dict:
        _FakeStrategy.calls.append(kwargs)
        return {"trades": [], "trace": [], "trace_names": [], "net_profit": 0.0,
                "input_bars_processed": 0}


class CorpusMincontractTests(unittest.TestCase):
    def test_corpus_declares_the_eth_perpetual_mincontract(self) -> None:
        with tempfile.TemporaryDirectory() as tmp:
            d = Path(tmp)
            feed = d / "ohlcv_ETH-USDT-USDT_15m.csv"
            feed.write_text("timestamp,open,high,low,close,volume\n"
                            "0,10,10,10,10,1\n900000,10,10,10,10,1\n",
                            encoding="utf-8")
            (d / "inputs.json").write_text("{}", encoding="utf-8")
            argv = ["run_strategy.py", str(d), "--no-trim-output"]
            _FakeStrategy.calls.clear()
            with mock.patch.object(run_strategy, "DEFAULT_OHLCV", feed), \
                    mock.patch.object(run_strategy, "DERIVED_15M", feed), \
                    mock.patch.object(run_strategy, "ensure_derived", return_value=None), \
                    mock.patch.object(run_strategy, "find_strategy_lib",
                                      return_value=d / "strategy.so"), \
                    mock.patch.object(run_strategy, "Strategy", _FakeStrategy), \
                    mock.patch.dict(run_strategy.os.environ,
                                    {"PINEFORGE_CORPUS_PARITY": "1"}, clear=True), \
                    mock.patch.object(sys, "argv", argv), \
                    contextlib.redirect_stdout(io.StringIO()):
                self.assertEqual(run_strategy.main(), 0)
            count = len(_FakeStrategy.calls)
            self.assertEqual(count, 1,
                             f"NOT COMPARED: engine calls: got {count}, expected 1")
            self.assertEqual(_FakeStrategy.calls[0]["syminfo_metadata"],
                             {"mincontract": 0.0001})


class _TimingClock:
    """Simulate sleeps without depending on host scheduling or timer resolution."""

    def __init__(self):
        self.elapsed = 0.0

    def sleep(self, seconds):
        self.elapsed += seconds

    def perf_counter(self):
        return self.elapsed

    def time(self):
        # A different wall clock makes using time() for the interval observable.
        return 1000.0 + 2 * self.elapsed


class _TimedLibrary:
    def __init__(self, clock, durations=(0.25,), *, retry=False, fail=False):
        self.clock = clock
        self.durations = iter(durations)
        self.retry = retry
        self.fail = fail
        self.runs = 0
        self.starts = []

    def strategy_create(self, _params):
        return 7

    def strategy_set_input(self, _state, _name, _value):
        self.clock.sleep(1.0)

    def strategy_set_trade_start_time(self, _state, start):
        self.starts.append(start)

    def run_backtest_full(self, _state, bars, count, *_rest):
        self.clock.sleep(next(self.durations))
        self.runs += 1
        report = _rest[-1]._obj
        report.input_bars_processed = report.script_bars_processed = count
        if self.retry:
            # The first attempt enters before the reference window. The
            # second enters at the reference fill on the fifth synthetic bar.
            index = 0 if self.runs == 1 else 4
            trade = run_strategy.TradeC(
                entry_time=bars[index].timestamp,
                exit_time=bars[index + 1].timestamp,
                entry_price=10.0, exit_price=11.0, qty=1.0, pnl=1.0,
                pnl_pct=10.0, is_long=1,
                entry_bar_index=index, exit_bar_index=index + 1,
            )
            self.trades = (run_strategy.TradeC * 1)(trade)
            report.trades = self.trades
            report.trades_len = report.total_trades = 1
            report.net_profit = 1.0

    def strategy_get_last_error(self, _state):
        return b"injected execution failure" if self.fail else b""

    def strategy_get_run_warnings(self, _state):
        return b'[{"args":{},"code":"fixture_warning"}]'

    def report_free(self, _report):
        pass

    def strategy_free(self, _state):
        pass


class EngineLoopTimingTests(unittest.TestCase):
    def setUp(self):
        temporary = tempfile.TemporaryDirectory()
        self.addCleanup(temporary.cleanup)
        self.root = Path(temporary.name).resolve()
        self.directory = self.root / "strategy"
        self.directory.mkdir()
        self.feed = self.directory / "bars.csv"
        self.feed.write_text(
            "timestamp,open,high,low,close,volume\n"
            + "".join(f"{i * 60000},10,11,9,10,1\n" for i in range(1, 9)),
            encoding="utf-8",
        )
        # The real wrapper installs this input before the timed call.
        (self.directory / "inputs.json").write_text(
            '{"lookback": 2}', encoding="utf-8")
        self.clock = _TimingClock()
        self.stdout = io.StringIO()

    def _run_main(self, library, *extra):
        strategy = run_strategy.Strategy.__new__(run_strategy.Strategy)
        strategy.lib = library
        read_report = run_strategy._report_to_dict

        def slow_report(report):
            self.clock.sleep(1.0)
            return read_report(report)

        argv = ["run_strategy.py", str(self.directory),
                "--ohlcv", str(self.feed), *extra]
        with mock.patch.object(run_strategy, "REPO_ROOT", self.root), \
                mock.patch.dict(run_strategy.os.environ, {}, clear=True), \
                mock.patch.object(run_strategy, "Strategy", return_value=strategy), \
                mock.patch.object(run_strategy, "time", self.clock), \
                mock.patch.object(run_strategy, "_report_to_dict", slow_report), \
                mock.patch.object(sys, "argv", argv), \
                contextlib.redirect_stdout(self.stdout):
            return run_strategy.main()

    def _loop_seconds(self):
        lines = [line for line in self.stdout.getvalue().splitlines()
                 if line.startswith("engine.loop:")]
        self.assertEqual(len(lines), 1,
                         f"NOT COMPARED: timing lines: got {len(lines)}, expected 1")
        self.assertRegex(lines[0], r"^engine\.loop: [0-9]+\.[0-9]{6}s$")
        return float(lines[0].split()[1][:-1])

    def test_trade_start_must_fit_the_native_timestamp_before_running(self):
        strategy = run_strategy.Strategy.__new__(run_strategy.Strategy)
        library = strategy.lib = _TimedLibrary(self.clock, durations=(0.25,) * 3)
        low, high = -(1 << 63), (1 << 63) - 1
        for stamp in (low - 1, high + 1, True, False, 1.5, float("nan"), float("inf")):
            with self.subTest(stamp=stamp), self.assertRaisesRegex(ValueError, "trade_start_time_ms"):
                strategy.run(self.feed, trade_start_time_ms=stamp)
        self.assertEqual((library.starts, library.runs), ([], 0))
        for stamp in (low, 0, high):
            strategy.run(self.feed, trade_start_time_ms=stamp)
        self.assertEqual((library.starts, library.runs), ([low, 0, high], 3))

    def test_ctypes_loop_excludes_input_setup_and_report_read(self):
        library = _TimedLibrary(self.clock)
        self.assertEqual(self._run_main(library, "--no-trim-output"), 0)
        self.assertEqual(library.runs, 1)
        lines = self.stdout.getvalue().splitlines()
        # This library exports no trade totals, and the runner says so first.
        self.assertEqual(lines[0],
                         "  Cumulative PnL: library lacks trade totals; "
                         "using the sum of listed profits.")
        self.assertEqual(lines[1],
                         "strategy: 0 trades, net_profit=0.00, bars=8, "
                         "4.50s -> engine_trades.csv")
        loop_seconds = self._loop_seconds()
        # These exact simulated sleeps cost 1 + 0.25 + 1 seconds. Either
        # adjacent sleep inside the interval would reach the upper bound.
        self.assertGreaterEqual(loop_seconds, 0.25)
        self.assertLess(loop_seconds, 1.25)
        self.assertEqual(loop_seconds, 0.25)
        self.assertEqual(lines[2:], [
            "engine.loop: 0.250000s",
            'diagnostics.warnings: [{"args":{},"code":"fixture_warning"}]',
        ])

    def test_ctypes_loop_uses_only_the_emit_window_retry(self):
        # A synthetic reference with its first entry on bar five and no
        # known chart range. A known range would start the run once.
        zone = timezone(timedelta(hours=8))

        def stamp(minutes):
            return datetime.fromtimestamp(minutes * 60, zone).strftime(
                "%Y-%m-%d %H:%M")

        with (self.directory / "tv_trades.csv").open(
                "w", newline="", encoding="utf-8") as file:
            csv.writer(file).writerows([
                ["Trade number", "Type", "Date and time", "Signal"],
                [1, "Exit long", stamp(6), "X"],
                [1, "Entry long", stamp(5), "E"],
            ])
        library = _TimedLibrary(self.clock, (0.25, 0.5), retry=True)
        self.assertEqual(self._run_main(library), 0)
        self.assertEqual(library.runs, 2)
        self.assertEqual(library.starts, [60000, 240000])
        self.assertIn("run again from", self.stdout.getvalue())
        self.assertEqual(self._loop_seconds(), 0.5)

    def test_docker_cli_has_no_local_engine_loop(self):
        library = _TimedLibrary(self.clock)
        report = {"trades": [], "net_profit": 0.0, "input_bars_processed": 8}
        with mock.patch.object(run_strategy, "_run_via_docker",
                               return_value=report) as docker:
            self.assertEqual(self._run_main(
                library, "--no-trim-output", "--runner", "docker"), 0)
        docker.assert_called_once()
        self.assertEqual(library.runs, 0)
        self.assertEqual(self.stdout.getvalue().splitlines(), [
            "strategy: 0 trades, net_profit=0.00, bars=8, "
            "0.00s -> engine_trades.csv",
        ])

    def test_failed_ctypes_run_has_no_engine_loop(self):
        library = _TimedLibrary(self.clock, fail=True)
        with self.assertRaisesRegex(RuntimeError, "injected execution failure"):
            self._run_main(library, "--no-trim-output")
        self.assertEqual(library.runs, 1)
        self.assertNotIn("engine.loop:", self.stdout.getvalue())
        self.assertNotIn("net_profit=", self.stdout.getvalue())


if __name__ == "__main__":
    unittest.main()
