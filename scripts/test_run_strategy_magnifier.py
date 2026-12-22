#!/usr/bin/env python3
"""Test the declared magnifier with generated chart and minute data.

The chart sets the reporting window. When the runner selects the finer
input, the daily chart still supplies its own bars.
"""

from __future__ import annotations
import os as _pf_os

_pf_private_fixture = _pf_os.path.join(_pf_os.path.dirname(_pf_os.path.dirname(_pf_os.path.abspath(__file__))), "tests", "fixtures", "magnifier_intrabars", "mi-ltf-us_eq_b-1D", "meta.json")
if not _pf_os.path.exists(_pf_private_fixture):
    print("SKIP private fixtures not present: tests/fixtures/magnifier_intrabars/mi-ltf-us_eq_b-1D/meta.json")
    raise SystemExit(77)

import contextlib
import hashlib
import io
import json
import sys
import tempfile
import unittest
from datetime import datetime, timedelta, timezone
from pathlib import Path
from unittest import mock

import run_strategy
from run_strategy import (
    MAGNIFIER_FEED_ENV,
    MAGNIFIER_FEED_SHA256_ENV,
    _declared_magnifier_plan,
    _tf_seconds,
)

MIN = 60 * 1000
MIN15 = 15 * MIN
DAY = 96 * MIN15


def _taipei(ms: int) -> str:
    tz = timezone(timedelta(hours=8))
    return datetime.fromtimestamp(ms / 1000.0, tz=tz).strftime("%Y-%m-%d %H:%M")


def _write_feed(path: Path, stamps: list[int]) -> None:
    with path.open("w", encoding="utf-8") as f:
        f.write("timestamp,open,high,low,close,volume\n")
        for ts in stamps:
            f.write(f"{ts},10,11,9,10.5,100\n")


def _sha(path: Path) -> str:
    return hashlib.sha256(path.read_bytes()).hexdigest()


RANGE_START = 20000 * DAY
RANGE_END = RANGE_START + 3 * DAY
METRICS = {
    "symbol": "BINANCE:ETHUSDT.P", "interval": "15",
    "from": datetime.fromtimestamp(RANGE_START / 1000, timezone.utc).date().isoformat(),
    "to": datetime.fromtimestamp(RANGE_END / 1000, timezone.utc).date().isoformat(),
    "deepBacktesting": True, "tapeChannel": "ws-report-v1",
    "rangeProvenance": {
        "schemaVersion": 1,
        "requestedRange": {"from": RANGE_START, "to": RANGE_END},
        "returnedRange": {"from": RANGE_START, "to": RANGE_END},
        "rangeProof": "covered",
    },
}
ENTRY = RANGE_START + DAY + 49 * MIN15
EXIT = ENTRY + 3 * MIN15
# An engine entry ten minutes before TradingView's: inside the report bound a
# chart-feed window gives (one 15m bar before TV's first entry), outside the
# one a 1m-feed window would give (one minute before it).
EARLY = ENTRY - 10 * MIN


class TfSecondsTests(unittest.TestCase):
    def test_matches_tf_to_seconds(self) -> None:
        # Feed scheduling follows tf_to_clock_seconds in src/timeframe.cpp.
        for tf, seconds in (("", 0), ("1", 60), ("15", 900), ("240", 14400),
                            ("D", 86400), ("1D", 86400), ("3D", 259200),
                            ("W", 604800), ("1W", 604800), ("M", -1), ("12M", -1),
                            ("15S", 15), ("S", 0), ("x", 0)):
            with self.subTest(tf=tf):
                self.assertEqual(_tf_seconds(tf), seconds)


class PlanTests(unittest.TestCase):
    def setUp(self) -> None:
        self.tmp = tempfile.TemporaryDirectory()
        d = Path(self.tmp.name)
        self.chart = d / "chart.csv"
        self.finer = d / "finer.csv"
        _write_feed(self.chart, list(range(RANGE_START, RANGE_END + 1, MIN15)))
        _write_feed(self.finer, list(range(RANGE_START, RANGE_END + MIN15, MIN)))
        self.kwargs = {"input_tf": "15", "script_tf": "15", "bar_magnifier": False,
                       "ohlcv_end_ms": RANGE_END, "ohlcv_start_ms": None}

    def tearDown(self) -> None:
        self.tmp.cleanup()

    def env(self, **extra: str) -> dict:
        return {MAGNIFIER_FEED_ENV: str(self.finer), **extra}

    def corpus_feeds(self) -> tuple[Path, Path, Path]:
        """A corpus root of the test's own, installed as the module's corpus
        feed paths until the test ends: the committed 1m feed and the two 15m
        chart feeds derived from it (full history and comparison window)."""
        data = Path(self.tmp.name) / "corpus" / "data"
        (data / "derived").mkdir(parents=True)
        source = data / "ohlcv_ETH-USDT-USDT_1m.csv"
        full = data / "derived" / "ohlcv_ETH-USDT-USDT_15m.csv"
        window = data / "derived" / "ohlcv_ETH-USDT-USDT_15m_window.csv"
        _write_feed(source, list(range(RANGE_START, RANGE_END + MIN15, MIN)))
        for chart in (full, window):
            _write_feed(chart, list(range(RANGE_START, RANGE_END + 1, MIN15)))
        for owner, name, path in ((run_strategy, "DERIVED_15M", full),
                                  (run_strategy, "DERIVED_15M_WINDOW", window),
                                  (run_strategy._derive_corpus_feeds, "SOURCE_1M", source)):
            patcher = mock.patch.object(owner, name, path)
            patcher.start()
            self.addCleanup(patcher.stop)
        return source, full, window

    def test_intraday_chart_runs_on_the_1m_feed(self) -> None:
        plan = _declared_magnifier_plan({"script_tf": "15"}, self.chart, self.kwargs,
                                        self.env(**{MAGNIFIER_FEED_SHA256_ENV: _sha(self.finer)}))
        self.assertEqual(plan.status, "declared")
        self.assertEqual(plan.ohlcv_path, self.finer.resolve())
        self.assertEqual(plan.run_kwargs["input_tf"], "1")
        self.assertEqual(plan.run_kwargs["script_tf"], "15")
        self.assertIs(plan.run_kwargs["bar_magnifier"], True)
        # The chart feed's loaded bars, minute for minute: from its first
        # bar, to the last minute of TradingView's last chart bar (opening at
        # the range end) -- its fifteen 1m bars, not only the first.
        self.assertEqual(plan.run_kwargs["ohlcv_start_ms"], RANGE_START)
        self.assertEqual(plan.run_kwargs["ohlcv_end_ms"], RANGE_END + MIN15 - 1)
        self.assertIn(f"sha256 {_sha(self.finer)}", plan.detail)
        # The caller's kwargs are not touched.
        self.assertEqual(self.kwargs["input_tf"], "15")
        self.assertEqual(self.kwargs["ohlcv_end_ms"], RANGE_END)

    def test_the_1m_run_reads_the_chart_feeds_span(self) -> None:
        # A 1m feed that starts a day earlier warms nothing the chart run does
        # not; a start bound the chart applies is the 1m run's too.
        _write_feed(self.finer, list(range(RANGE_START - 96 * MIN15, RANGE_END + MIN15, MIN)))
        plan = _declared_magnifier_plan({"script_tf": "15"}, self.chart, self.kwargs, self.env())
        self.assertEqual(plan.run_kwargs["ohlcv_start_ms"], RANGE_START)
        bounded = {**self.kwargs, "ohlcv_start_ms": RANGE_START + 7 * MIN}
        plan = _declared_magnifier_plan({"script_tf": "15"}, self.chart, bounded, self.env())
        self.assertEqual(plan.run_kwargs["ohlcv_start_ms"], RANGE_START + MIN15)
        # No end bound: the chart feed's last bar, whole.
        plan = _declared_magnifier_plan({"script_tf": "15"}, self.chart,
                                        {**self.kwargs, "ohlcv_end_ms": None}, self.env())
        self.assertEqual(plan.run_kwargs["ohlcv_end_ms"], RANGE_END + MIN15 - 1)
        # No chart bar inside the bounds: nothing to magnify.
        empty = {**self.kwargs, "ohlcv_start_ms": RANGE_END + DAY}
        plan = _declared_magnifier_plan({"script_tf": "15"}, self.chart, empty, self.env())
        self.assertEqual((plan.status, plan.detail),
                         ("declared-not-run", "the chart feed has no bar in the run's bounds"))

    def test_report_quote_is_pinned_and_does_not_change_execution_inputs(self) -> None:
        baseline = _declared_magnifier_plan({"script_tf": "15"}, self.chart, self.kwargs, self.env())
        supplied = self.env(**{
            run_strategy.REPORT_QUOTE_FEED_ENV: str(self.chart),
            run_strategy.REPORT_QUOTE_SHA256_ENV: _sha(self.chart),
        })
        quoted = _declared_magnifier_plan({"script_tf": "15"}, self.chart, self.kwargs, supplied)
        self.assertEqual(quoted.run_kwargs["report_terminal_quote"][0], RANGE_END)
        execution = dict(quoted.run_kwargs)
        execution.pop("report_terminal_quote")
        self.assertEqual(execution.pop("report_terminal_quote_source_sha256"), _sha(self.chart))
        self.assertEqual(execution, baseline.run_kwargs)
        self.assertEqual(quoted.ohlcv_path, baseline.ohlcv_path)
        self.assertNotIn("native_security_feeds", quoted.run_kwargs)
        exclusive = _declared_magnifier_plan({"script_tf": "15"}, self.chart,
            {**self.kwargs, "ohlcv_end_ms": RANGE_END - 1}, supplied)
        self.assertEqual(exclusive.run_kwargs["report_terminal_quote"][0], RANGE_END - MIN15)

    def test_report_quote_observable_checks_the_presented_rows(self) -> None:
        report = {"trades": [{"open_at_end": True, "exit_time": RANGE_END}],
                  "equity_curve_time_ms": [RANGE_END], "bar_magnifier_enabled": 1}
        quote = (RANGE_END, 112.0)
        self.assertTrue(run_strategy._report_terminal_quote_applied(report, quote, "15"))
        self.assertFalse(run_strategy._report_terminal_quote_applied(report, quote, "1D"))
        self.assertFalse(run_strategy._report_terminal_quote_applied(report, (RANGE_END + 1, 112.0), "15"))
        self.assertFalse(run_strategy._report_terminal_quote_applied({**report, "trades": []}, quote, "15"))
        self.assertFalse(run_strategy._report_terminal_quote_applied({**report, "bar_magnifier_enabled": 0}, quote, "15"))

    def test_report_quote_refuses_unpinned_or_different_chart_bytes(self) -> None:
        for supplied in (
            {run_strategy.REPORT_QUOTE_FEED_ENV: str(self.chart)},
            {run_strategy.REPORT_QUOTE_SHA256_ENV: _sha(self.chart)},
            {run_strategy.REPORT_QUOTE_FEED_ENV: str(self.chart),
             run_strategy.REPORT_QUOTE_SHA256_ENV: "0" * 64},
            {run_strategy.REPORT_QUOTE_FEED_ENV: str(self.finer),
             run_strategy.REPORT_QUOTE_SHA256_ENV: _sha(self.finer)},
        ):
            with self.subTest(supplied=supplied), self.assertRaises(ValueError):
                _declared_magnifier_plan({"script_tf": "15"}, self.chart, self.kwargs,
                    self.env(**supplied))

    def test_chart_tf_from_the_feed_when_the_probe_names_none(self) -> None:
        plan = _declared_magnifier_plan({}, self.chart, self.kwargs, self.env())
        self.assertEqual(plan.status, "declared")
        self.assertEqual(plan.run_kwargs["script_tf"], "15")

    def test_not_run(self) -> None:
        cases = (
            ({"script_tf": "2D"}, self.kwargs, self.env(), "chart 2D is coarser than one day"),
            ({"script_tf": "W"}, self.kwargs, self.env(), "chart W is coarser than one day"),
            ({"script_tf": "M"}, self.kwargs, self.env(), "chart M is coarser than one day"),
            ({"script_tf": "1"}, self.kwargs, self.env(),
             "chart 1 is not coarser than the 1m feed"),
            ({"script_tf": "15"}, self.kwargs, {}, f"no magnifier feed ({MAGNIFIER_FEED_ENV} unset)"),
            ({"script_tf": "15", "runtime_overrides": {"bar_magnifier": False}}, self.kwargs,
             self.env(), "runtime_overrides.bar_magnifier is false"),
            ({"script_tf": "15"}, {**self.kwargs, "aux_security_ohlcv_csv": self.finer},
             self.env(), "the run reads an auxiliary request.security feed"),
        )
        for params, kwargs, env, why in cases:
            with self.subTest(why=why):
                plan = _declared_magnifier_plan(params, self.chart, kwargs, env)
                self.assertEqual(plan.status, "declared-not-run")
                self.assertEqual(plan.detail, why)
                self.assertEqual(plan.ohlcv_path, self.chart)
                self.assertIs(plan.run_kwargs, kwargs)

    def test_a_feed_that_is_not_the_pinned_one_is_refused(self) -> None:
        with self.assertRaises(ValueError):
            _declared_magnifier_plan({"script_tf": "15"}, self.chart, self.kwargs,
                                     self.env(**{MAGNIFIER_FEED_SHA256_ENV: "0" * 64}))
        with self.assertRaises(FileNotFoundError):
            _declared_magnifier_plan({"script_tf": "15"}, self.chart, self.kwargs,
                                     {MAGNIFIER_FEED_ENV: str(self.finer) + ".missing"})

    def test_a_corpus_parity_run_magnifies_on_the_committed_1m_feed(self) -> None:
        # The corpus driver names no magnifier feed. A corpus parity run whose
        # chart is a 15m feed derived from the committed 1m feed, of a case
        # that pins no magnifier sampler setting, runs on that 1m feed exactly
        # as if the key had named it. runtime_overrides.bar_magnifier true
        # alone pins none: it says only that the magnifier is on.
        source, full, window = self.corpus_feeds()
        unpinned = ({"script_tf": "15"},
                    {"script_tf": "15", "runtime_overrides": {"bar_magnifier": True}})
        for params in unpinned:
            for chart in (full, window):
                with self.subTest(chart=chart.name, params=params):
                    plan = _declared_magnifier_plan(params, chart, self.kwargs,
                                                    {"PINEFORGE_CORPUS_PARITY": "1"})
                    self.assertEqual(plan.status, "declared", plan.detail)
                    self.assertEqual(plan.ohlcv_path, source.resolve())
                    self.assertEqual(plan.run_kwargs["input_tf"], "1")
                    self.assertEqual(plan.run_kwargs["script_tf"], "15")
                    self.assertIs(plan.run_kwargs["bar_magnifier"], True)
                    named = _declared_magnifier_plan(params, chart, self.kwargs,
                                                     {MAGNIFIER_FEED_ENV: str(source)})
                    self.assertEqual(plan, named)

    def test_a_corpus_parity_run_on_another_chart_feed_names_no_feed(self) -> None:
        # Only a chart feed derived from the committed 1m feed has that feed
        # as its finer feed; any other chart still needs the key.
        self.corpus_feeds()
        plan = _declared_magnifier_plan({"script_tf": "15"}, self.chart, self.kwargs,
                                        {"PINEFORGE_CORPUS_PARITY": "1"})
        self.assertEqual((plan.status, plan.detail),
                         ("declared-not-run", f"no magnifier feed ({MAGNIFIER_FEED_ENV} unset)"))
        self.assertIs(plan.run_kwargs, self.kwargs)

    def test_a_derived_feed_outside_corpus_parity_names_no_feed(self) -> None:
        _, full, _ = self.corpus_feeds()
        for env in ({}, {"PINEFORGE_CORPUS_PARITY": "0"}):
            with self.subTest(env=env):
                plan = _declared_magnifier_plan({"script_tf": "15"}, full, self.kwargs, env)
                self.assertEqual((plan.status, plan.detail),
                                 ("declared-not-run",
                                  f"no magnifier feed ({MAGNIFIER_FEED_ENV} unset)"))
                self.assertIs(plan.run_kwargs, self.kwargs)

    def test_a_named_feed_wins_over_the_committed_1m_feed(self) -> None:
        _, full, _ = self.corpus_feeds()
        plan = _declared_magnifier_plan({"script_tf": "15"}, full, self.kwargs,
                                        self.env(PINEFORGE_CORPUS_PARITY="1"))
        self.assertEqual(plan.status, "declared")
        self.assertEqual(plan.ohlcv_path, self.finer.resolve())

    def test_a_corpus_parity_case_pinning_its_sampler_keeps_its_run(self) -> None:
        # A case whose runtime_overrides pin a magnifier sampler setting keeps
        # its own run, as a named feed does: no default feed, its chart feed
        # and its kwargs, exactly as without corpus parity.
        _, full, _ = self.corpus_feeds()
        params = {"script_tf": "15", "runtime_overrides": {
            "bar_magnifier": True, "magnifier_distribution": "ENDPOINTS"}}
        kwargs = {**self.kwargs, "bar_magnifier": True, "magnifier_distribution": "ENDPOINTS"}
        plan = _declared_magnifier_plan(params, full, kwargs, {"PINEFORGE_CORPUS_PARITY": "1"})
        self.assertEqual((plan.status, plan.detail),
                         ("declared-not-run", f"no magnifier feed ({MAGNIFIER_FEED_ENV} unset)"))
        self.assertEqual(plan.ohlcv_path, full)
        self.assertIs(plan.run_kwargs, kwargs)


class _Lib:
    """A loaded library: ``flag`` None lacks the export."""
    def __init__(self, flag: int | None) -> None:
        if flag is not None:
            self.strategy_declares_bar_magnifier = lambda: flag


class DeclarationTests(unittest.TestCase):
    def test_the_export_is_read(self) -> None:
        for flag, declared in ((None, False), (1, True), (0, False)):
            with self.subTest(flag=flag):
                strat = object.__new__(run_strategy.Strategy)
                strat.lib = _Lib(flag)
                self.assertIs(strat.declares_bar_magnifier, declared)


class _FakeStrategy:
    calls: list[dict] = []
    declares_bar_magnifier = True

    def __init__(self, so_path: Path) -> None:
        self.lib = None

    def run(self, bars_csv: Path, params=None, **kwargs) -> dict:
        _FakeStrategy.calls.append({"bars_csv": bars_csv, **kwargs})
        trades = [{"is_long": True, "entry_time": entry, "exit_time": EXIT,
                   "entry_price": 10.0, "exit_price": 10.5, "qty": 1.0, "pnl": 0.5,
                   "pnl_pct": 5.0, "max_runup": 0.5, "max_drawdown": 0.0,
                   "commission": 0.0, "entry_bar_index": 0, "exit_bar_index": 1,
                   "open_at_end": False} for entry in (EARLY, ENTRY)]
        return {"trades": trades, "trace": [], "trace_names": [],
                "net_profit": 1.0, "input_bars_processed": 0}


class MainTests(unittest.TestCase):
    def _run(self, d: Path, declares: bool, env: dict, script_tf: str = "15") -> str:
        chart = d / "chart.csv"
        _write_feed(chart, list(range(RANGE_START, RANGE_END + 1, MIN15)))
        with (d / "tv_trades.csv").open("w", encoding="utf-8-sig") as f:
            f.write("Trade number,Type,Date and time,Signal,Price USDT\n")
            f.write(f"1,Exit long,{_taipei(EXIT)},X,10.5\n")
            f.write(f"1,Entry long,{_taipei(ENTRY)},L,10\n")
        (d / "metrics.json").write_text(json.dumps(METRICS), encoding="utf-8")
        (d / "inputs.json").write_text(json.dumps({
            "tv_trades_csv_tz": "utc_plus_8", "input_tf": script_tf, "script_tf": script_tf}),
            encoding="utf-8")
        _FakeStrategy.calls.clear()
        _FakeStrategy.declares_bar_magnifier = declares
        argv = ["run_strategy.py", str(d), "--ohlcv", str(chart), "-o", str(d / "out.csv"),
                "--disable-trading-before-window"]
        buf = io.StringIO()
        with mock.patch.object(run_strategy, "ensure_derived", lambda: None), \
                mock.patch.object(run_strategy, "find_strategy_lib",
                                  lambda d, so_name="strategy.so": d / so_name), \
                mock.patch.object(run_strategy, "Strategy", _FakeStrategy), \
                mock.patch.object(run_strategy, "REFERENCE_OHLCV", chart), \
                mock.patch.dict(run_strategy.os.environ, env, clear=False), \
                mock.patch.object(sys, "argv", argv), \
                contextlib.redirect_stdout(buf):
            self.assertEqual(run_strategy.main(), 0)
        return buf.getvalue()

    def test_a_declaring_script_runs_magnified(self) -> None:
        with tempfile.TemporaryDirectory() as tmp:
            d = Path(tmp)
            finer = d / "finer.csv"
            # The 1m feed starts a day before the chart feed (and TV's range).
            _write_feed(finer, list(range(RANGE_START - DAY, RANGE_END + MIN15, MIN)))
            printed = self._run(d, True, {MAGNIFIER_FEED_ENV: str(finer),
                                          MAGNIFIER_FEED_SHA256_ENV: _sha(finer)})
            call = _FakeStrategy.calls[0]
            self.assertEqual(call["bars_csv"], finer.resolve())
            self.assertEqual((call["input_tf"], call["script_tf"], call["bar_magnifier"]),
                             ("1", "15", True))
            self.assertEqual(call["ohlcv_start_ms"], RANGE_START)
            self.assertEqual(call["ohlcv_end_ms"], RANGE_END + MIN15 - 1)
            self.assertIn(f"  magnifier: declared: run on the 1m feed finer.csv (sha256 "
                          f"{_sha(finer)}), input_tf=1 script_tf=15, magnifier on", printed)
            # TradingView's window is the chart feed's, exactly as for the
            # same probe unmagnified, and so are the rows written.
            rows = (d / "out.csv").read_text(encoding="utf-8")
            # Both entries are written: the report bound is the chart's.
            self.assertEqual(rows.count("Entry long"), 2)
            self._run(d, False, {MAGNIFIER_FEED_ENV: str(finer)})
            plain = _FakeStrategy.calls[0]
            self.assertEqual(call["trade_start_time_ms"], plain["trade_start_time_ms"])
            self.assertEqual(rows, (d / "out.csv").read_text(encoding="utf-8"))

    def test_unchanged_without_the_declaration_or_the_feed(self) -> None:
        for declares, env in ((False, {MAGNIFIER_FEED_ENV: "/nonexistent.csv"}),
                              (True, {MAGNIFIER_FEED_ENV: ""})):
            with self.subTest(declares=declares), tempfile.TemporaryDirectory() as tmp:
                d = Path(tmp)
                printed = self._run(d, declares, env)
                call = _FakeStrategy.calls[0]
                self.assertEqual(call["bars_csv"], (d / "chart.csv").resolve())
                # expectation corrected: False -> None, because nobody gave the switch
                # and False now turns a declared magnifier off, as in 1.16.0.
                self.assertEqual((call["input_tf"], call["script_tf"], call["bar_magnifier"]),
                                 ("15", "15", None))
                self.assertEqual(call["ohlcv_end_ms"], RANGE_END)
                if declares:
                    self.assertIn("  magnifier: declared-not-run: no magnifier feed", printed)
                else:
                    self.assertNotIn("magnifier:", printed)

    def test_one_covered_day_runs_the_declared_magnifier(self) -> None:
        with tempfile.TemporaryDirectory() as tmp:
            d = Path(tmp)
            finer = d / "finer.csv"
            _write_feed(finer, [RANGE_START])
            printed = self._run(d, True, {MAGNIFIER_FEED_ENV: str(finer)}, script_tf="1D")
            call = _FakeStrategy.calls[0]
            # One covered day is enough to use the magnifier.
            self.assertIs(call["bar_magnifier"], True)
            # The runner reports coverage instead of declining the other days.
            self.assertRegex(printed, r"  magnifier: declared: .*; 1 of \d+ daily bars have finer prices")

    def test_a_weekly_chart_reports_declared_not_run(self) -> None:
        with tempfile.TemporaryDirectory() as tmp:
            d = Path(tmp)
            finer = d / "finer.csv"
            _write_feed(finer, [RANGE_START])
            printed = self._run(d, True, {MAGNIFIER_FEED_ENV: str(finer)}, script_tf="W")
            call = _FakeStrategy.calls[0]
            # expectation corrected: False -> None, because nobody gave the switch
            # and False now turns a declared magnifier off, as in 1.16.0.
            self.assertIsNone(call["bar_magnifier"])
            self.assertIn("  magnifier: declared-not-run: chart W is coarser than one day", printed)


if __name__ == "__main__":
    unittest.main()
