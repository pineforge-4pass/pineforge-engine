#!/usr/bin/env python3
"""Tests for the optional trade-reasons CSV output."""

from __future__ import annotations

import contextlib
import csv
import io
import os
import sys
import tempfile
import unittest
from pathlib import Path
from unittest import mock

import run_strategy
from run_strategy import write_engine_trades_csv, write_trade_reasons_csv


def _invented_trades() -> list[dict]:
    return [
        {
            "entry_time": 1000,
            "exit_time": 2000,
            "entry_price": 10.0,
            "exit_price": 11.0,
            "pnl": 1.0,
            "pnl_pct": 10.0,
            "is_long": True,
            "max_runup": 1.0,
            "max_drawdown": 0.0,
            "qty": 2.0,
            "entry_id": "first-entry",
            "exit_id": "first-exit",
            "exit_comment": "",
            "close_cause": 1,
        },
        {
            "entry_time": 3000,
            "exit_time": 4000,
            "entry_price": 20.0,
            "exit_price": 19.0,
            "pnl": -2.0,
            "pnl_pct": -5.0,
            "is_long": False,
            "max_runup": 0.5,
            "max_drawdown": 2.0,
            "qty": 2.0,
            "entry_id": "second-entry",
            "exit_id": "second-exit",
            "exit_comment": "Margin call",
            "close_cause": 9,
        },
    ]


class _ArrayStrategy:
    declares_bar_magnifier = False
    trades: list[dict] = []

    def __init__(self, _so_path: Path) -> None:
        self.lib = None

    def run(self, _bars_csv: Path, **_kwargs) -> dict:
        return {
            "trades": [dict(trade) for trade in self.trades],
            "trace": [],
            "trace_names": [],
            "net_profit": sum(trade["pnl"] for trade in self.trades),
            "input_bars_processed": 0,
        }


def _main_with_array_trades(
    root: Path,
    output: Path,
    trades: list[dict],
    reasons: Path | None = None,
) -> None:
    strategy_dir = root / "strategy"
    strategy_dir.mkdir()
    feed = root / "bars.csv"
    feed.write_text("unused\n", encoding="utf-8")
    argv = [
        "run_strategy.py", str(strategy_dir), "--ohlcv", str(feed),
        "--no-trim-output", "-o", str(output),
    ]
    if reasons is not None:
        argv.extend(["--trade-reasons-csv", str(reasons)])
    _ArrayStrategy.trades = trades
    with mock.patch.object(run_strategy, "ensure_derived", lambda: None), \
            mock.patch.object(run_strategy, "find_strategy_lib",
                              lambda d, so_name="strategy.so": d / so_name), \
            mock.patch.object(run_strategy, "Strategy", _ArrayStrategy), \
            mock.patch.dict(os.environ, {run_strategy.REPORT_SINK_ENV: ""}), \
            mock.patch.object(sys, "argv", argv), \
            contextlib.redirect_stdout(io.StringIO()):
        self_rc = run_strategy.main()
    assert self_rc == 0


class TradeReasonsCsvTests(unittest.TestCase):
    def test_flag_writes_header_and_rows_in_trade_order(self) -> None:
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            output = root / "engine_trades.csv"
            reasons = root / "trade-reasons.csv"
            _main_with_array_trades(root, output, _invented_trades(), reasons)
            with reasons.open(newline="", encoding="utf-8") as handle:
                rows = list(csv.reader(handle))

        self.assertEqual(rows, [
            ["Trade #", "entry_id", "exit_id", "exit_comment", "close_cause"],
            ["1", "first-entry", "first-exit", "", "1"],
            ["2", "second-entry", "second-exit", "Margin call", "9"],
        ])

    def test_flag_off_keeps_engine_csv_bytes(self) -> None:
        trades = _invented_trades()
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            output = root / "engine_trades.csv"
            expected = root / "expected.csv"
            _main_with_array_trades(root, output, trades)
            write_engine_trades_csv(trades, expected)
            self.assertEqual(output.read_bytes(), expected.read_bytes())
            self.assertFalse((root / "trade-reasons.csv").exists())

    def test_sink_flag_refuses_before_writing(self) -> None:
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            output = root / "engine_trades.csv"
            reasons = root / "trade-reasons.csv"
            strategy_dir = root / "strategy"
            strategy_dir.mkdir()
            feed = root / "bars.csv"
            feed.write_text("unused\n", encoding="utf-8")
            argv = [
                "run_strategy.py", str(strategy_dir), "--ohlcv", str(feed),
                "--no-trim-output", "-o", str(output),
                "--trade-reasons-csv", str(reasons),
            ]
            stdout = io.StringIO()
            with mock.patch.dict(os.environ, {
                run_strategy.REPORT_SINK_ENV: "1",
            }), mock.patch.object(sys, "argv", argv), \
                    contextlib.redirect_stdout(stdout):
                with self.assertRaises(SystemExit) as refused:
                    run_strategy.main()

            self.assertEqual(
                refused.exception.code,
                "error: --trade-reasons-csv is not supported with report sink.")
            self.assertEqual(stdout.getvalue(), "")
            self.assertFalse(output.exists())
            self.assertFalse(reasons.exists())


if __name__ == "__main__":
    unittest.main()
