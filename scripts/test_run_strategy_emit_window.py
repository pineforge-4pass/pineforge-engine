#!/usr/bin/env python3
"""The first available chart bar in the recording starts the run.

An order can rest across a gap or for many bars before the first fill.
The requested start filters the list without discarding that history.
"""

from __future__ import annotations
import os as _pf_os

_pf_private_fixture = _pf_os.path.join(_pf_os.path.dirname(_pf_os.path.dirname(_pf_os.path.abspath(__file__))), "tests", "fixtures", "run_harness_window", "rh-diag-firstbar2-es115", "meta.json")
if not _pf_os.path.exists(_pf_private_fixture):
    print("SKIP private fixtures not present: tests/fixtures/run_harness_window/rh-diag-firstbar2-es115/meta.json")
    raise SystemExit(77)

import contextlib
import csv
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
    TvEntryWindow,
    _feed_timestamps,
    _filter_trades_to_window,
    _infer_bar_interval_ms,
    _load_bars,
    _load_tv_entry_span,
    _tv_entry_emit_window,
)

MIN15 = 15 * 60 * 1000
HOUR = 60 * MIN15 // 15
DAY = 24 * HOUR


def _utc_ms(y: int, m: int, d: int, hh: int = 0, mm: int = 0) -> int:
    return int(datetime(y, m, d, hh, mm, tzinfo=timezone.utc).timestamp() * 1000)


def _utc(ms: int) -> str:
    return datetime.fromtimestamp(ms / 1000.0, tz=timezone.utc).strftime("%Y-%m-%d %H:%M")


def _taipei(ms: int) -> str:
    """A tape stamp as the campaign's verifier writes it (utc_plus_8)."""
    tz = timezone(timedelta(hours=8))
    return datetime.fromtimestamp(ms / 1000.0, tz=tz).strftime("%Y-%m-%d %H:%M")


def _weekday_stamps(first: int, last: int, hh: int, mm: int) -> list[int]:
    """One bar per weekday from ``first`` to ``last`` (UTC dates) at hh:mm UTC."""
    out = []
    day = datetime.fromtimestamp(first / 1000.0, tz=timezone.utc)
    end = datetime.fromtimestamp(last / 1000.0, tz=timezone.utc)
    while day <= end:
        if day.weekday() < 5:
            out.append(_utc_ms(day.year, day.month, day.day, hh, mm))
        day += timedelta(days=1)
    return out


def _rth_15m_stamps(days: list[tuple[int, int, int]]) -> list[int]:
    """NASDAQ regular-hours 15m bars, 13:30..19:45 UTC, for each (y, m, d)."""
    out = []
    for y, m, d in days:
        start = _utc_ms(y, m, d, 13, 30)
        out.extend(range(start, _utc_ms(y, m, d, 19, 45) + 1, MIN15))
    return out


def _write_feed(path: Path, stamps: list[int]) -> None:
    with path.open("w", encoding="utf-8") as f:
        f.write("timestamp,open,high,low,close,volume\n")
        for ts in stamps:
            f.write(f"{ts},10,11,9,10.5,100\n")


def _write_tape(path: Path, rows: list[tuple[int, str, str, str, str]]) -> None:
    with path.open("w", encoding="utf-8-sig") as f:
        f.write("Trade number,Type,Date and time,Signal,Price USD\n")
        for n, typ, when, signal, price in rows:
            f.write(f"{n},{typ},{when},{signal},{price}\n")


# The export's range: every campaign tape runs 2025-04-01 to
# 2026-05-01, so the range-end bound never cuts the feeds below.
WS_METRICS = {
    "symbol": "NYSE:F", "interval": "1D",
    "from": "2025-04-01", "to": "2026-05-01",
    "deepBacktesting": True, "tapeChannel": "ws-report-v1",
    "rangeProvenance": {
        "schemaVersion": 1,
        "requestedRange": {"from": 1743465600000, "to": 1777593600000},
        "returnedRange": {"from": 1743514200000, "to": 1777555800000},
        "rangeProof": "covered",
    },
}
RANGE_TO_MS = 1777593600000


def _trade(entry_ms: int, exit_ms: int, *, is_long: bool = True) -> dict:
    return {
        "is_long": is_long, "entry_time": entry_ms, "exit_time": exit_ms,
        "entry_price": 10.0, "exit_price": 10.5, "qty": 1.0,
        "pnl": 0.5, "pnl_pct": 5.0, "max_runup": 0.5, "max_drawdown": 0.0,
        "commission": 0.0, "entry_bar_index": 0, "exit_bar_index": 1,
        "open_at_end": False,
    }


class _FakeStrategy:
    """Stands in for Strategy: records the run kwargs, returns ``trades``."""
    calls: list[dict] = []
    declares_bar_magnifier = False
    trades: list[dict] = []
    trades_by_call: list[list[dict]] | None = None

    def __init__(self, so_path: Path) -> None:
        self.lib = None

    def run(self, bars_csv: Path, params=None, **kwargs) -> dict:
        _FakeStrategy.calls.append({"bars_csv": bars_csv, **kwargs})
        trades = (_FakeStrategy.trades if _FakeStrategy.trades_by_call is None
                  else _FakeStrategy.trades_by_call[len(_FakeStrategy.calls) - 1])
        return {
            "trades": [dict(t) for t in trades],
            "trace": [], "trace_names": [],
            "net_profit": sum(t["pnl"] for t in trades),
            "input_bars_processed": 0,
        }


def _run_main(strategy_dir: Path, feed: Path, out: Path, trades: list[dict],
              *extra: str, trades_by_call: list[list[dict]] | None = None) -> str:
    """Drive run_strategy.main() end to end with the engine stubbed out;
    returns everything it printed."""
    _FakeStrategy.calls.clear()
    _FakeStrategy.trades = trades
    _FakeStrategy.trades_by_call = trades_by_call
    argv = ["run_strategy.py", str(strategy_dir), "--ohlcv", str(feed),
            "-o", str(out), *extra]
    buf = io.StringIO()
    with mock.patch.object(run_strategy, "ensure_derived", lambda: None), \
            mock.patch.object(run_strategy, "find_strategy_lib",
                              lambda d, so_name="strategy.so": d / so_name), \
            mock.patch.object(run_strategy, "Strategy", _FakeStrategy), \
            mock.patch.object(run_strategy, "REFERENCE_OHLCV", feed), \
            mock.patch.object(sys, "argv", argv), \
            contextlib.redirect_stdout(buf):
        rc = run_strategy.main()
    assert rc == 0, buf.getvalue()
    return buf.getvalue()


def _entry_rows(path: Path) -> list[str]:
    with path.open(encoding="utf-8") as f:
        return [r["Date and time"] for r in csv.DictReader(f)
                if r["Type"].startswith("Entry")]


def _probe(d: Path, stamps: list[int], tape: list[tuple[int, str, str, str, str]] | None,
           *, inputs: dict | None = None, metrics: dict | None = WS_METRICS) -> tuple[Path, Path]:
    feed = d / "feed.csv"
    _write_feed(feed, stamps)
    if tape is not None:
        _write_tape(d / "tv_trades.csv", tape)
    if metrics is not None:
        (d / "metrics.json").write_text(json.dumps(metrics), encoding="utf-8")
    (d / "inputs.json").write_text(
        json.dumps({"tv_trades_csv_tz": "utc_plus_8", **(inputs or {})}), encoding="utf-8")
    return feed, d / "engine_trades.csv"


# --- the six round-7 tapes ---------------------------------------------

# (probe, chart feed bars around the first TV entry, first TV entry = TV's
#  fill bar, the bar the entry was placed on, bar interval = script TF).
# The old gate was ``first entry - interval - script TF``; every signal bar
# below lies before it, inside the loaded history.
SIX_TAPES = [
    ("jos-protrader NQ1@1D",
     [_utc_ms(2025, 6, 24, 22), _utc_ms(2025, 6, 25, 22), _utc_ms(2025, 6, 26, 22),
      _utc_ms(2025, 6, 29, 22), _utc_ms(2025, 6, 30, 22)],
     _utc_ms(2025, 6, 29, 22), _utc_ms(2025, 6, 26, 22), DAY),
    ("rakesh NIFTY@1D",
     [_utc_ms(2025, 11, 12, 3, 45), _utc_ms(2025, 11, 13, 3, 45), _utc_ms(2025, 11, 14, 3, 45),
      _utc_ms(2025, 11, 17, 3, 45), _utc_ms(2025, 11, 18, 3, 45)],
     _utc_ms(2025, 11, 17, 3, 45), _utc_ms(2025, 11, 14, 3, 45), DAY),
    ("vasanth F@1D",
     [_utc_ms(2025, 10, 1, 13, 30), _utc_ms(2025, 10, 2, 13, 30), _utc_ms(2025, 10, 3, 13, 30),
      _utc_ms(2025, 10, 6, 13, 30), _utc_ms(2025, 10, 7, 13, 30)],
     _utc_ms(2025, 10, 6, 13, 30), _utc_ms(2025, 10, 3, 13, 30), DAY),
    ("stockhunter2025 XAUUSD@1D",
     [_utc_ms(2026, 1, 6, 22), _utc_ms(2026, 1, 7, 22), _utc_ms(2026, 1, 8, 22),
      _utc_ms(2026, 1, 11, 22), _utc_ms(2026, 1, 12, 22)],
     _utc_ms(2026, 1, 11, 22), _utc_ms(2026, 1, 8, 22), DAY),
    ("heneralmomo25 XAUUSD@1D (DST shift)",
     [_utc_ms(2025, 10, 28, 21), _utc_ms(2025, 10, 29, 21), _utc_ms(2025, 10, 30, 21),
      _utc_ms(2025, 11, 2, 22), _utc_ms(2025, 11, 3, 22)],
     _utc_ms(2025, 11, 2, 22), _utc_ms(2025, 10, 30, 21), DAY),
    ("ayusattv AAPL@15",
     [_utc_ms(2025, 4, 9, 19, 15), _utc_ms(2025, 4, 9, 19, 30), _utc_ms(2025, 4, 9, 19, 45),
      _utc_ms(2025, 4, 10, 13, 30), _utc_ms(2025, 4, 10, 13, 45)],
     _utc_ms(2025, 4, 10, 13, 30), _utc_ms(2025, 4, 9, 19, 45), MIN15),
]

# The old gates the diagnosis named (signal bar vs gate), UTC.
OLD_GATES = {
    "jos-protrader NQ1@1D": _utc_ms(2025, 6, 27, 22),
    "rakesh NIFTY@1D": _utc_ms(2025, 11, 15, 3, 45),
    "vasanth F@1D": _utc_ms(2025, 10, 4, 13, 30),
    "stockhunter2025 XAUUSD@1D": _utc_ms(2026, 1, 9, 22),
    "heneralmomo25 XAUUSD@1D (DST shift)": _utc_ms(2025, 10, 31, 22),
    "ayusattv AAPL@15": _utc_ms(2025, 4, 10, 13),
}


def _unrecorded(feed, first, last, interval):
    """Exercise the signal gate with the chart interval supplied by the fixture."""
    with mock.patch.object(run_strategy, "_infer_bar_interval_ms", return_value=interval):
        return run_strategy._tv_run_window(
            Path("feed.csv"), feed, (first, last), None, None, None, {})


class SixTapesTests(unittest.TestCase):
    def test_each_gap_keeps_the_order_bar_in_the_run(self) -> None:
        for name, feed, first_entry, signal_bar, tf in SIX_TAPES:
            with self.subTest(name):
                plan = _unrecorded(feed, first_entry, first_entry, tf)
                old_start = first_entry - tf
                self.assertEqual(old_start - tf, OLD_GATES[name])
                # The defect: the signal bar sat before the old gate.
                self.assertLess(signal_bar, OLD_GATES[name])
                self.assertEqual(plan.emit, TvEntryWindow(feed[0], first_entry))
                self.assertEqual(plan.signal_start_ms, signal_bar)
                self.assertLess(plan.signal_start_ms, old_start)
                self.assertEqual(plan.report, (old_start, first_entry))
                self.assertEqual(
                    [t["entry_time"] for t in _filter_trades_to_window(
                        [_trade(signal_bar, first_entry), _trade(first_entry, first_entry + tf)],
                        plan.report)],
                    [first_entry])


# --- the rule on synthetic feeds --------------------------------------

class EmitWindowRuleTests(unittest.TestCase):
    # NYSE:F 1D: weekday bars at 13:30 UTC, 2025-09-29 .. 2025-10-10.
    F_1D = _weekday_stamps(_utc_ms(2025, 9, 29), _utc_ms(2025, 10, 10), 13, 30)
    MONDAY = _utc_ms(2025, 10, 6, 13, 30)
    FRIDAY = _utc_ms(2025, 10, 3, 13, 30)

    def test_friday_signal_monday_fill(self) -> None:
        plan = _unrecorded(self.F_1D, self.MONDAY, self.MONDAY + 3 * DAY, DAY)
        self.assertEqual(plan.signal_start_ms, self.FRIDAY)
        self.assertEqual(plan.report, (self.MONDAY - DAY, self.MONDAY + 3 * DAY))
        w = _tv_entry_emit_window(self.F_1D, self.MONDAY + 3 * DAY, self.FRIDAY)
        self.assertEqual(w, TvEntryWindow(self.FRIDAY, self.MONDAY + 3 * DAY))

    def test_overnight_gap_on_a_15m_feed(self) -> None:
        # The start falls between sessions. The preceding close is outside.
        feed = _rth_15m_stamps([(2025, 4, 9), (2025, 4, 10)])
        first = _utc_ms(2025, 4, 10, 13, 30)
        plan = _unrecorded(feed, first, first, MIN15)
        self.assertEqual(plan.signal_start_ms, _utc_ms(2025, 4, 9, 19, 45))
        self.assertEqual(plan.report, (_utc_ms(2025, 4, 10, 13, 15), first))
        w = _tv_entry_emit_window(feed, first, first - MIN15)
        self.assertEqual(w.start_ms, first)

    def test_gapless_feed_includes_the_recorded_bar(self) -> None:
        feed = list(range(_utc_ms(2026, 4, 29), _utc_ms(2026, 4, 30) + 1, MIN15))
        first = _utc_ms(2026, 4, 29, 9, 45)
        plan = _unrecorded(feed, first, first + HOUR, MIN15)
        self.assertEqual(plan.signal_start_ms, first - MIN15)
        self.assertEqual(plan.report, (first - MIN15, first + HOUR))
        midweek = _utc_ms(2025, 10, 8, 13, 30)
        daily = _unrecorded(self.F_1D, midweek, midweek, DAY)
        self.assertEqual(daily.signal_start_ms, _utc_ms(2025, 10, 7, 13, 30))
        self.assertEqual(daily.report[0], daily.signal_start_ms)
        w = _tv_entry_emit_window(feed, first + HOUR, first)
        self.assertEqual(w, TvEntryWindow(first, first + HOUR))
        self.assertEqual(_tv_entry_emit_window(self.F_1D, self.MONDAY + 2 * DAY,
                                               self.MONDAY).start_ms, self.MONDAY)

    def test_weekend_first_gap_keeps_the_earlier_report_bound(self) -> None:
        feed = _weekday_stamps(_utc_ms(2025, 10, 3), _utc_ms(2025, 10, 10), 13, 30)
        wednesday = _utc_ms(2025, 10, 8, 13, 30)
        with tempfile.TemporaryDirectory() as tmp:
            chart = Path(tmp) / "feed.csv"
            _write_feed(chart, feed)
            self.assertEqual(_infer_bar_interval_ms(chart), 3 * DAY)
            plan = run_strategy._tv_run_window(
                chart, feed, (wednesday, wednesday), None, None, None, {})
        self.assertEqual(plan.emit.start_ms, wednesday - 3 * DAY)
        self.assertEqual(plan.report[0], plan.emit.start_ms)
        self.assertIsNone(plan.signal_start_ms)
        self.assertEqual(_unrecorded(feed, wednesday, wednesday, DAY).signal_start_ms,
                         _utc_ms(2025, 10, 7, 13, 30))
        self.assertEqual(_tv_entry_emit_window(feed, wednesday).start_ms, self.FRIDAY)
        for name, bars, first, signal, tf in SIX_TAPES:
            for interval in (tf, 3 * tf, tf // 3):
                with self.subTest(name, interval=interval):
                    plan = _unrecorded(bars, first, first, interval)
                    gate = plan.signal_start_ms if plan.signal_start_ms is not None else plan.emit.start_ms
                    self.assertEqual(gate, min(signal, first - interval))
                    self.assertLessEqual(gate, first - interval)
                    self.assertEqual(plan.report, (first - interval, first))
            with self.subTest(name):
                w = _tv_entry_emit_window(bars, first, signal + 1)
                self.assertGreater(first - signal, tf)
                self.assertEqual(w.start_ms, first)

    def test_off_grid_start_resolves_to_the_next_bar(self) -> None:
        feed = list(range(_utc_ms(2026, 4, 29), _utc_ms(2026, 4, 30) + 1, MIN15))
        stamp = _utc_ms(2026, 4, 29, 9, 50)
        plan = _unrecorded(feed, stamp, stamp, MIN15)
        self.assertEqual(plan.signal_start_ms, _utc_ms(2026, 4, 29, 9, 30))
        self.assertEqual(plan.report[0], stamp - MIN15)
        self.assertEqual(_unrecorded(feed, stamp + 10 * 60000, stamp + HOUR, MIN15).signal_start_ms,
                         _utc_ms(2026, 4, 29, 9, 45))
        w = _tv_entry_emit_window(feed, stamp + HOUR, stamp)
        self.assertEqual(w.start_ms, _utc_ms(2026, 4, 29, 10))

    def test_first_entry_on_the_feeds_first_row(self) -> None:
        first = self.F_1D[0]
        plan = _unrecorded(self.F_1D, first, first, DAY)
        self.assertIsNone(plan.signal_start_ms)
        self.assertEqual(plan.emit, TvEntryWindow(first - DAY, first))
        self.assertEqual(plan.report, (first - DAY, first))
        self.assertEqual(_tv_entry_emit_window(self.F_1D, first), TvEntryWindow(first, first))

    def test_first_entry_earlier_than_the_feed_and_an_empty_feed(self) -> None:
        early = self.F_1D[0] - 5 * DAY
        w = _tv_entry_emit_window(self.F_1D, early)
        self.assertEqual(w, TvEntryWindow(self.F_1D[0], early))
        self.assertEqual(_filter_trades_to_window([_trade(early, self.MONDAY)], w), [])
        for feed in ([], self.F_1D):
            with self.subTest(bars=len(feed)):
                plan = _unrecorded(feed, early, early, DAY)
                self.assertIsNone(plan.signal_start_ms)
                self.assertEqual(plan.emit, TvEntryWindow(early - DAY, early))
                self.assertEqual(plan.report, (early - DAY, early))
            with self.subTest(bars=len(feed)), self.assertRaisesRegex(ValueError, "no chart bar"):
                _tv_entry_emit_window(feed, early, self.F_1D[-1] + DAY)

    def test_first_entry_past_the_feeds_last_bar(self) -> None:
        late = self.F_1D[-1] + 7 * DAY
        w = _tv_entry_emit_window(self.F_1D, late)
        self.assertEqual(w, TvEntryWindow(self.F_1D[0], late))
        trades = [_trade(ts, ts + DAY) for ts in self.F_1D]
        self.assertEqual(_filter_trades_to_window(trades, w), trades)
        plan = _unrecorded(self.F_1D, late, late, DAY)
        self.assertEqual(plan.signal_start_ms, self.F_1D[-2])
        self.assertEqual(plan.report, (late - DAY, late))
        self.assertEqual(_filter_trades_to_window(trades, plan.report), [])


# --- the loaded feed ---------------------------------------------------

class FeedTimestampsTests(unittest.TestCase):
    def test_bounds_match_load_bars(self) -> None:
        stamps = EmitWindowRuleTests.F_1D
        with tempfile.TemporaryDirectory() as tmp:
            feed = Path(tmp) / "feed.csv"
            _write_feed(feed, stamps)
            for start, end in ((None, None), (stamps[3], None), (None, stamps[6]),
                               (stamps[2], stamps[7]), (stamps[-1] + 1, None)):
                with self.subTest(start=start, end=end):
                    bars, n, _ = _load_bars(feed, ohlcv_start_ms=start, ohlcv_end_ms=end)
                    self.assertEqual(_feed_timestamps(feed, ohlcv_start_ms=start,
                                                      ohlcv_end_ms=end),
                                     [bars[i].timestamp for i in range(n)])
            self.assertEqual(_infer_bar_interval_ms(feed), DAY)

    def test_range_start_trim_decides_the_first_available_bar(self) -> None:
        stamps = EmitWindowRuleTests.F_1D
        monday, friday = EmitWindowRuleTests.MONDAY, EmitWindowRuleTests.FRIDAY
        with tempfile.TemporaryDirectory() as tmp:
            feed = Path(tmp) / "feed.csv"
            _write_feed(feed, stamps)
            at_fill = _tv_entry_emit_window(
                _feed_timestamps(feed, ohlcv_start_ms=monday), monday, friday)
            self.assertEqual(at_fill.start_ms, monday)
            at_signal = _tv_entry_emit_window(
                _feed_timestamps(feed, ohlcv_start_ms=friday), monday, friday)
            self.assertEqual(at_signal.start_ms, friday)
            for trim, gate in ((monday, monday - DAY), (friday, friday)):
                with self.subTest(trim=trim):
                    loaded = _feed_timestamps(feed, ohlcv_start_ms=trim)
                    plan = run_strategy._tv_run_window(
                        feed, loaded, (monday, monday), None, None, None, {})
                    self.assertEqual(plan.emit.start_ms, gate)
                    self.assertEqual(plan.report[0], monday - DAY)
                    self.assertIsNone(plan.signal_start_ms)


# --- the tape ----------------------------------------------------------

class TapeSpanTests(unittest.TestCase):
    MONDAY = EmitWindowRuleTests.MONDAY

    def test_entry_rows_in_the_tapes_timezone(self) -> None:
        with tempfile.TemporaryDirectory() as tmp:
            d = Path(tmp)
            _write_tape(d / "tv_trades.csv", [
                (2, "Exit short", _taipei(self.MONDAY + 9 * DAY), "X", "9"),
                (2, "Entry short", _taipei(self.MONDAY + 7 * DAY), "S", "10"),
                (1, "Exit long", _taipei(self.MONDAY + 3 * DAY), "X", "10.5"),
                (1, "Entry long", _taipei(self.MONDAY), "L", "10"),
            ])
            self.assertEqual(_load_tv_entry_span(d, {"tv_trades_csv_tz": "utc_plus_8"}),
                             (self.MONDAY, self.MONDAY + 7 * DAY))
            # An IANA zone: 09:30 New York on 2025-10-06 is 13:30 UTC.
            _write_tape(d / "ny.csv", [
                (1, "Exit long", "2025-10-09 09:30", "X", "10.5"),
                (1, "Entry long", "2025-10-06 09:30", "L", "10"),
            ])
            self.assertEqual(
                _load_tv_entry_span(d, {"tv_trades_csv": "ny.csv",
                                        "tv_trades_csv_tz": "America/New_York"}),
                (self.MONDAY, self.MONDAY))

    def test_no_tape_or_no_entry_rows(self) -> None:
        with tempfile.TemporaryDirectory() as tmp:
            d = Path(tmp)
            self.assertIsNone(_load_tv_entry_span(d, {}))
            _write_tape(d / "tv_trades.csv", [])
            self.assertIsNone(_load_tv_entry_span(d, {}))
            _write_tape(d / "tv_trades.csv",
                        [(1, "Exit long", _taipei(self.MONDAY), "Open", "10.5")])
            self.assertIsNone(_load_tv_entry_span(d, {}))


# --- main() end to end -------------------------------------------------

# --- a run that starts on TradingView's first computed bar ---------------

# BINANCE:ETHUSDT.P 15 over successive sessions, as lab tv exported
# rh-inrange-preplaced (tests/fixtures/run_harness_window): TradingView
# computed from returnedRange.from (bar_index 0
# there, rh-diag-firstbar) and filled S1 on a later bar from a stop the script
# placed earlier in that session.
ETH_FIRST_BAR = _utc_ms(2025, 4, 1)
ETH_METRICS = {
    "symbol": "BINANCE:ETHUSDT.P", "interval": "15",
    "from": "2025-04-01", "to": "2025-04-08",
    "deepBacktesting": True, "tapeChannel": "ws-report-v1",
    "rangeProvenance": {
        "schemaVersion": 1,
        "requestedRange": {"from": ETH_FIRST_BAR, "to": _utc_ms(2025, 4, 8)},
        "returnedRange": {"from": ETH_FIRST_BAR, "to": _utc_ms(2025, 4, 8)},
        "rangeProof": "covered",
    },
}
S1_PLACED = _utc_ms(2025, 4, 1, 1)
S1_FILL = _utc_ms(2025, 4, 1, 6, 30)
S1_EXIT = _utc_ms(2025, 4, 1, 12, 15)
L1_FILL = _utc_ms(2025, 4, 2, 22, 45)
L1_EXIT = _utc_ms(2025, 4, 3, 12, 15)


WINDOW_TAPES = Path(__file__).resolve().parent.parent / "tests" / "fixtures" / "run_harness_window"


def _tape_trades(directory: Path) -> list[dict]:
    """The tape's trades in number order: entry/exit UTC ms, signal, price, qty."""
    tz = timezone(timedelta(hours=8))
    trades: dict[int, dict] = {}
    with (directory / "tv_trades.csv").open(encoding="utf-8-sig") as f:
        for row in csv.DictReader(f):
            when = int(datetime.strptime(row["Date and time"], "%Y-%m-%d %H:%M")
                       .replace(tzinfo=tz).timestamp() * 1000)
            side = "entry" if row["Type"].startswith("Entry") else "exit"
            price = next(v for k, v in row.items() if k.startswith("Price"))
            trades.setdefault(int(row["Trade number"]), {})[side] = {
                "ms": when, "signal": row["Signal"], "price": float(price),
                "qty": float(row["Size (qty)"])}
    return [trades[n] for n in sorted(trades)]


class TradingViewFirstBarTapeTests(unittest.TestCase):
    """TradingView's rule, read off its own tapes (lab tv --no-note exports of
    synthetic probes, tests/fixtures/run_harness_window)."""

    def test_the_first_computed_bar_is_the_returned_range_start(self) -> None:
        # rh-diag-firstbar2: a market entry on bar_index 0 fills at bar 1's
        # open, so TradingView's first entry is its first computed bar plus
        # one chart bar -- on every lane, the returnedRange.from it records.
        lanes = {
            "eth15full": (_utc_ms(2025, 4, 1), MIN15),
            "eurusd15": (_utc_ms(2025, 4, 1), MIN15),
            "xauusd15": (_utc_ms(2025, 4, 1), MIN15),
            "es115": (_utc_ms(2025, 4, 1), MIN15),
            "f15": (_utc_ms(2025, 4, 1, 13, 30), MIN15),
            "nifty15": (_utc_ms(2025, 4, 1, 3, 45), MIN15),
            "btc1d": (_utc_ms(2025, 4, 1), DAY),
            "xau1d": (_utc_ms(2025, 4, 1, 21), DAY),
        }
        for lane, (first_bar, bar) in lanes.items():
            with self.subTest(lane=lane):
                d = WINDOW_TAPES / f"rh-diag-firstbar2-{lane}"
                metrics = json.loads((d / "metrics.json").read_text(encoding="utf-8"))
                provenance, _ = run_strategy._metrics_range_provenance(metrics)
                self.assertEqual(provenance["requestedRange"]["from"],
                                 _utc_ms(2025, 4, 1))
                self.assertEqual(run_strategy._tv_first_bar(d, {})[0], first_bar)
                b0 = _tape_trades(d)[0]["entry"]
                self.assertEqual(b0["signal"], "B0")
                self.assertEqual(b0["ms"], first_bar + bar)
                # D1 fires on bar_index 4, the first bar at/after 00:00 UTC
                # once four bars exist: no bar precedes the returned start.
                self.assertEqual(_tape_trades(d)[1]["entry"]["qty"], 5)

    def test_no_bar_before_the_range_start(self) -> None:
        d = WINDOW_TAPES / "rh-diag-firstbar"
        self.assertEqual(run_strategy._tv_first_bar(d, {})[0], ETH_FIRST_BAR)
        trades = _tape_trades(d)
        self.assertEqual([t["entry"]["signal"] for t in trades], ["D1", "D2", "D3"])
        # bar_index + 1, the steps from the first bar, the pre-range bars + 1.
        self.assertEqual([t["entry"]["qty"] for t in trades], [1, 1, 1])
        self.assertEqual(trades[0]["entry"]["ms"], ETH_FIRST_BAR + MIN15)
        # Orders a script places on 2025-03-31 bars never exist.
        self.assertEqual(_tape_trades(WINDOW_TAPES / "rh-prerange-stop"), [])
        self.assertEqual(_tape_trades(WINDOW_TAPES / "rh-prerange-limit"), [])
        fills = _tape_trades(WINDOW_TAPES / "rh-prerange-fills")
        self.assertEqual([t["entry"]["signal"] for t in fills], ["IN"])
        self.assertEqual(fills[0]["entry"]["ms"], _utc_ms(2025, 4, 2, 0, 15))

    def test_an_order_placed_before_the_first_fill_makes_it(self) -> None:
        # S1's stop was placed at 01:00 UTC, before the 06:15 signal bar.
        trades = _tape_trades(WINDOW_TAPES / "rh-inrange-preplaced")
        self.assertEqual([(t["entry"]["signal"], t["entry"]["ms"], t["entry"]["price"])
                          for t in trades],
                         [("S1", S1_FILL, 1850.0), ("L1", L1_FILL, 1790.0)])
        self.assertLess(S1_PLACED, S1_FILL - MIN15)


class TvFirstBarTests(unittest.TestCase):
    def test_read_from_the_export_range(self) -> None:
        with tempfile.TemporaryDirectory() as tmp:
            d = Path(tmp)
            (d / "metrics.json").write_text(json.dumps(ETH_METRICS), encoding="utf-8")
            self.assertEqual(run_strategy._tv_first_bar(d, {}), (
                ETH_FIRST_BAR, "metrics.json rangeProvenance.returnedRange.from"))
            # A session-bound lane: NYSE:F's range opens at 13:30 UTC.
            (d / "metrics.json").write_text(json.dumps(WS_METRICS), encoding="utf-8")
            self.assertEqual(run_strategy._tv_first_bar(d, {})[0], _utc_ms(2025, 4, 1, 13, 30))

    def test_range_provenance_members_and_sources(self) -> None:
        returned = {"returnedRange": {"from": ETH_FIRST_BAR}}
        old_member = "wsProvenance"
        new_result = (ETH_FIRST_BAR, "metrics.json rangeProvenance.returnedRange.from")
        old_result = (ETH_FIRST_BAR, f"metrics.json {old_member}.returnedRange.from")
        cases = [
            ("new member", {"rangeProvenance": returned}, new_result),
            ("old member", {old_member: returned}, old_result),
            ("both members", {"rangeProvenance": returned,
                              old_member: {"returnedRange": {"from": ETH_FIRST_BAR + MIN15}}},
             new_result),
            ("neither member", {}, None),
            ("empty new dict", {"rangeProvenance": {}, old_member: returned}, None),
            ("invalid new range", {"rangeProvenance": {"returnedRange": None},
                                   old_member: returned}, None),
            ("neither member is a dict", {"rangeProvenance": [], old_member: "invalid"}, None),
        ]
        cases.extend(
            (f"new member {value!r}", {"rangeProvenance": value, old_member: returned}, old_result)
            for value in (None, False, True, 0, "", "invalid", [], [1])
        )
        with tempfile.TemporaryDirectory() as tmp:
            d = Path(tmp)
            for name, metrics, expected in cases:
                with self.subTest(case=name):
                    (d / "metrics.json").write_text(json.dumps(metrics), encoding="utf-8")
                    self.assertEqual(run_strategy._tv_first_bar(d, {}), expected)

    def test_none_without_a_returned_range(self) -> None:
        browser = {"symbol": "BINANCE:ETHUSDT.P", "interval": "15",
                   "from": "2025-04-01", "to": "2026-05-01", "deepBacktesting": True}
        with tempfile.TemporaryDirectory() as tmp:
            d = Path(tmp)
            self.assertIsNone(run_strategy._tv_first_bar(d, {}))
            # expectation corrected: a returned range start of 0 is the
            # epoch, a time, not None (tests/test_tv_first_bar_epoch.py).
            for metrics in (browser, {"rangeProvenance": {"returnedRange": None}},
                            {"rangeProvenance": {"returnedRange": {"from": True}}},
                            {"rangeProvenance": {"returnedRange": {"from": "1743465600000"}}},
                            []):
                with self.subTest(metrics=metrics):
                    (d / "metrics.json").write_text(json.dumps(metrics), encoding="utf-8")
                    self.assertIsNone(run_strategy._tv_first_bar(d, {}))
            (d / "metrics.json").write_text("{not json", encoding="utf-8")
            self.assertIsNone(run_strategy._tv_first_bar(d, {}))

    def test_the_window_opens_on_tvs_first_bar_when_the_feed_starts_there(self) -> None:
        feed = list(range(ETH_FIRST_BAR, _utc_ms(2025, 4, 4) + 1, MIN15))
        w = _tv_entry_emit_window(feed, L1_FILL, ETH_FIRST_BAR)
        self.assertEqual(w, TvEntryWindow(ETH_FIRST_BAR, L1_FILL))
        plan = run_strategy._tv_run_window(
            Path("feed.csv"), feed, (S1_FILL, L1_FILL), (ETH_FIRST_BAR, "fixture"), None, None, {})
        self.assertEqual(plan.emit, w)
        self.assertEqual(plan.report, (ETH_FIRST_BAR, L1_FILL))
        self.assertIsNone(plan.signal_start_ms)
        unrecorded = _unrecorded(feed, S1_FILL, L1_FILL, MIN15)
        self.assertEqual(unrecorded.signal_start_ms, S1_FILL - MIN15)
        self.assertEqual(unrecorded.report, (S1_FILL - MIN15, L1_FILL))
        # S1's stop, placed at 01:00, is inside the window; the signal bar
        # alone (06:15) put it outside.
        self.assertLessEqual(w.start_ms, S1_PLACED)
        self.assertGreater(unrecorded.signal_start_ms, S1_PLACED)

    def test_a_feed_with_earlier_bars_opens_on_the_returned_bar(self) -> None:
        # A warmed full-history (or from-1d padded) feed: its script state
        # before TradingView's first bar is not TradingView's.
        feed = list(range(_utc_ms(2025, 3, 30), _utc_ms(2025, 4, 4) + 1, MIN15))
        w = _tv_entry_emit_window(feed, L1_FILL, ETH_FIRST_BAR)
        self.assertEqual(w.start_ms, ETH_FIRST_BAR)
        self.assertGreater(w.start_ms, feed[0])

    def test_a_late_feed_opens_on_its_first_bar(self) -> None:
        feed = list(range(_utc_ms(2025, 4, 1, 3), _utc_ms(2025, 4, 4) + 1, MIN15))
        w = _tv_entry_emit_window(feed, L1_FILL, ETH_FIRST_BAR)
        self.assertEqual(w.start_ms, feed[0])
        self.assertGreater(w.start_ms, ETH_FIRST_BAR)

    def test_a_first_fill_on_the_returned_bar_is_included(self) -> None:
        feed = list(range(ETH_FIRST_BAR, _utc_ms(2025, 4, 2) + 1, MIN15))
        w = _tv_entry_emit_window(feed, S1_FILL, ETH_FIRST_BAR)
        rows = [_trade(ETH_FIRST_BAR, S1_FILL)]
        self.assertEqual(w.start_ms, ETH_FIRST_BAR)
        self.assertEqual(_filter_trades_to_window(rows, w), rows)

    def test_session_first_bar(self) -> None:
        # NYSE:F 15: TradingView's range opens on the 13:30 UTC session bar.
        feed = _rth_15m_stamps([(2025, 4, 1), (2025, 4, 2)])
        fill = _utc_ms(2025, 4, 2, 14, 0)
        w = _tv_entry_emit_window(feed, fill, _utc_ms(2025, 4, 1, 13, 30))
        self.assertEqual(w.start_ms, _utc_ms(2025, 4, 1, 13, 30))
        self.assertEqual(w.end_ms, fill)


class MainEmitWindowTests(unittest.TestCase):
    F_1D = EmitWindowRuleTests.F_1D
    MONDAY = EmitWindowRuleTests.MONDAY
    FRIDAY = EmitWindowRuleTests.FRIDAY
    THURSDAY_EXIT = _utc_ms(2025, 10, 9, 13, 30)

    def _tape(self) -> list[tuple[int, str, str, str, str]]:
        return [(1, "Exit long", _taipei(self.THURSDAY_EXIT), "X", "10.5"),
                (1, "Entry long", _taipei(self.MONDAY), "L", "10")]

    def _engine_trades(self) -> list[dict]:
        return [
            _trade(_utc_ms(2025, 9, 30, 13, 30), self.FRIDAY),   # before the first listed fill
            _trade(self.FRIDAY, self.MONDAY),                    # a fill ON the signal bar
            _trade(self.MONDAY, self.THURSDAY_EXIT),             # TV's trade
            _trade(_utc_ms(2025, 10, 10, 13, 30), RANGE_TO_MS),  # after TV's last entry
        ]

    def test_friday_signal_monday_fill_1d_feed(self) -> None:
        with tempfile.TemporaryDirectory() as tmp:
            d = Path(tmp)
            feed, out = _probe(d, self.F_1D, self._tape())
            printed = _run_main(d, feed, out, self._engine_trades())
            call = _FakeStrategy.calls[0]
            # Entries before the first listed fill still count in the range.
            metrics = json.loads((d / "metrics.json").read_text(encoding="utf-8"))
            first_computed_ms = metrics["rangeProvenance"]["returnedRange"]["from"]
            expected_start = _feed_timestamps(feed, ohlcv_start_ms=first_computed_ms)[0]
            self.assertEqual([c["trade_start_time_ms"] for c in _FakeStrategy.calls],
                             [expected_start])
            self.assertEqual(call["ohlcv_end_ms"], RANGE_TO_MS)
            self.assertIsNone(call.get("ohlcv_start_ms"))
            self.assertEqual(_entry_rows(out), ["2025-10-06 13:30", "2025-10-03 13:30",
                                                "2025-09-30 13:30"])
            self.assertIn(f"  emit-window: start {_utc(expected_start)} UTC", printed)
            self.assertEqual(printed.count("range-end:"), 1)
            self.assertIn("3 trades (4 raw)", printed)

    def test_broker_flags_keep_their_meaning(self) -> None:
        with tempfile.TemporaryDirectory() as tmp:
            d = Path(tmp)
            feed, out = _probe(d, self.F_1D, self._tape())
            # --allow-trading-before-window: no gate, the same rows.
            _run_main(d, feed, out, self._engine_trades(), "--allow-trading-before-window")
            self.assertIsNone(_FakeStrategy.calls[0]["trade_start_time_ms"])
            self.assertEqual(_entry_rows(out), ["2025-10-06 13:30", "2025-10-03 13:30",
                                                "2025-09-30 13:30"])
            # --disable-trading-before-window is what a tape implies anyway.
            _run_main(d, feed, out, self._engine_trades(), "--disable-trading-before-window")
            metrics = json.loads((d / "metrics.json").read_text(encoding="utf-8"))
            first_computed_ms = metrics["rangeProvenance"]["returnedRange"]["from"]
            expected_start = _feed_timestamps(feed, ohlcv_start_ms=first_computed_ms)[0]
            self.assertEqual(_FakeStrategy.calls[0]["trade_start_time_ms"], expected_start)
            # --no-trim-output: no window at all, every trade written.
            printed = _run_main(d, feed, out, self._engine_trades(), "--no-trim-output")
            self.assertIsNone(_FakeStrategy.calls[0]["trade_start_time_ms"])
            self.assertEqual(len(_entry_rows(out)), 4)
            self.assertNotIn("emit-window:", printed)

    def test_overnight_gap_15m_feed(self) -> None:
        # The overnight-gap probe on AAPL@15 places a short on a session's last bar;
        # it fills on the next session's first bar, using the fixture stamps below.
        stamps = _rth_15m_stamps([(2025, 4, 8), (2025, 4, 9), (2025, 4, 10), (2025, 4, 11)])
        signal, fill = _utc_ms(2025, 4, 9, 19, 45), _utc_ms(2025, 4, 10, 13, 30)
        exit_ = _utc_ms(2025, 4, 11, 13, 30)
        tape = [(1, "Exit short", _taipei(exit_), "SL", "9.5"),
                (1, "Entry short", _taipei(fill), "S", "10")]
        with tempfile.TemporaryDirectory() as tmp:
            d = Path(tmp)
            feed, out = _probe(d, stamps, tape, metrics={**WS_METRICS, "symbol": "NASDAQ:AAPL",
                                                         "interval": "15"})
            printed = _run_main(d, feed, out, [
                _trade(signal, fill, is_long=False),
                _trade(fill, exit_, is_long=False),
            ])
            # The preceding session belongs to the same run.
            metrics = json.loads((d / "metrics.json").read_text(encoding="utf-8"))
            first_computed_ms = metrics["rangeProvenance"]["returnedRange"]["from"]
            expected_start = _feed_timestamps(feed, ohlcv_start_ms=first_computed_ms)[0]
            self.assertEqual([c["trade_start_time_ms"] for c in _FakeStrategy.calls],
                             [expected_start])
            self.assertEqual(_entry_rows(out), [_utc(fill), _utc(signal)])
            self.assertIn(f"  emit-window: start {_utc(expected_start)} UTC", printed)

    def test_range_start_trim_is_the_loaded_feed(self) -> None:
        with tempfile.TemporaryDirectory() as tmp:
            d = Path(tmp)
            # Trimmed at the fill bar: no earlier bar is loaded.
            feed, out = _probe(d, self.F_1D, self._tape(), inputs={"ohlcv_start_ms": self.MONDAY})
            printed = _run_main(d, feed, out, self._engine_trades())
            call = _FakeStrategy.calls[0]
            self.assertEqual(call["ohlcv_start_ms"], self.MONDAY)
            self.assertEqual(call["trade_start_time_ms"], self.MONDAY)
            self.assertIn("emit-window: start 2025-10-06 13:30 UTC", printed)
            self.assertEqual(_entry_rows(out), ["2025-10-06 13:30"])
            # Trimmed at the signal bar: it is the first loaded bar.
            feed, out = _probe(d, self.F_1D, self._tape(), inputs={"ohlcv_start_ms": self.FRIDAY})
            _run_main(d, feed, out, self._engine_trades())
            self.assertEqual(_FakeStrategy.calls[0]["trade_start_time_ms"], self.FRIDAY)

    def test_no_tv_entries_falls_back_to_the_reference_window(self) -> None:
        with tempfile.TemporaryDirectory() as tmp:
            d = Path(tmp)
            feed, out = _probe(d, self.F_1D, [(1, "Exit long", _taipei(self.MONDAY), "Open", "10")])
            printed = _run_main(d, feed, out, self._engine_trades())
            self.assertIsNone(_FakeStrategy.calls[0]["trade_start_time_ms"])
            self.assertIsNone(_FakeStrategy.calls[0].get("ohlcv_end_ms"))
            self.assertNotIn("emit-window:", printed)
            self.assertNotIn("range-end:", printed)
            # The reference window (the feed's span here) reports every
            # trade entered inside it.
            self.assertEqual(_entry_rows(out), ["2025-10-10 13:30", "2025-10-06 13:30",
                                                "2025-10-03 13:30", "2025-09-30 13:30"])
            _run_main(d, feed, out, self._engine_trades(), "--disable-trading-before-window")
            self.assertEqual(_FakeStrategy.calls[0]["trade_start_time_ms"], self.F_1D[0])
            # No tape at all: the same.
            (d / "tv_trades.csv").unlink()
            printed = _run_main(d, feed, out, self._engine_trades())
            self.assertIsNone(_FakeStrategy.calls[0]["trade_start_time_ms"])
            self.assertNotIn("emit-window:", printed)

    def test_first_tv_entry_before_the_feed(self) -> None:
        early = _utc_ms(2025, 9, 1, 13, 30)
        tape = [(1, "Exit long", _taipei(self.THURSDAY_EXIT), "X", "10.5"),
                (1, "Entry long", _taipei(early), "L", "10")]
        with tempfile.TemporaryDirectory() as tmp:
            d = Path(tmp)
            feed, out = _probe(d, self.F_1D, tape)
            printed = _run_main(d, feed, out, self._engine_trades())
            self.assertEqual(_FakeStrategy.calls[0]["trade_start_time_ms"], self.F_1D[0])
            self.assertIn(f"emit-window: start {_utc(self.F_1D[0])} UTC", printed)
            # Entries up to TV's last (= first) entry only: none of the
            # engine's trades, as before.
            self.assertEqual(_entry_rows(out), [])

    def _eth_tape(self) -> list[tuple[int, str, str, str, str]]:
        return [(2, "Exit long", _taipei(L1_EXIT), "L1_X", "1797.78"),
                (2, "Entry long", _taipei(L1_FILL), "L1", "1790"),
                (1, "Exit long", _taipei(S1_EXIT), "S1_X", "1868.83"),
                (1, "Entry long", _taipei(S1_FILL), "S1", "1850")]

    def _eth_engine_trades(self) -> list[dict]:
        return [
            _trade(_utc_ms(2025, 4, 1, 3), _utc_ms(2025, 4, 1, 4)),  # before the first listed fill
            _trade(S1_FILL, S1_EXIT),
            _trade(L1_FILL, L1_EXIT),
        ]

    def test_a_run_trimmed_to_tvs_first_bar_trades_from_it(self) -> None:
        # The verifier's start-of-window candidate: the feed trimmed at the
        # tape's from (00:00 UTC), which is TradingView's first bar. The
        # engine fills nothing before TV's first entry, as TV did not.
        stamps = list(range(_utc_ms(2025, 3, 30), _utc_ms(2025, 4, 4) + 1, MIN15))
        tv_like = self._eth_engine_trades()[1:]
        with tempfile.TemporaryDirectory() as tmp:
            d = Path(tmp)
            feed, out = _probe(d, stamps, self._eth_tape(), metrics=ETH_METRICS,
                               inputs={"ohlcv_start_ms": ETH_FIRST_BAR})
            printed = _run_main(d, feed, out, tv_like, "--disable-trading-before-window")
            self.assertEqual(len(_FakeStrategy.calls), 1)
            call = _FakeStrategy.calls[0]
            self.assertEqual(call["ohlcv_start_ms"], ETH_FIRST_BAR)
            self.assertEqual(call["trade_start_time_ms"], ETH_FIRST_BAR)
            self.assertIn(f"emit-window: start {_utc(ETH_FIRST_BAR)} UTC", printed)
            self.assertNotIn("run again from", printed)
            self.assertEqual(_entry_rows(out), ["2025-04-02 22:45", "2025-04-01 06:30"])
            # Loading earlier history still gives the recorded start.
            feed, out = _probe(d, stamps, self._eth_tape(), metrics=ETH_METRICS)
            _run_main(d, feed, out, tv_like, "--disable-trading-before-window")
            self.assertEqual(len(_FakeStrategy.calls), 1)
            metrics = json.loads((d / "metrics.json").read_text(encoding="utf-8"))
            first_computed_ms = metrics["rangeProvenance"]["returnedRange"]["from"]
            expected_start = next(ts for ts in stamps if ts >= first_computed_ms)
            self.assertEqual(_FakeStrategy.calls[0]["trade_start_time_ms"], expected_start)
            self.assertEqual(_entry_rows(out), ["2025-04-02 22:45", "2025-04-01 06:30"])

    def test_an_entry_before_the_first_listed_fill_keeps_the_run(self) -> None:
        stamps = list(range(_utc_ms(2025, 3, 30), _utc_ms(2025, 4, 4) + 1, MIN15))
        early = self._eth_engine_trades()
        with tempfile.TemporaryDirectory() as tmp:
            d = Path(tmp)
            feed, out = _probe(d, stamps, self._eth_tape(), metrics=ETH_METRICS,
                               inputs={"ohlcv_start_ms": ETH_FIRST_BAR})
            _run_main(d, feed, out, early, "--disable-trading-before-window")
            self.assertEqual([c["trade_start_time_ms"] for c in _FakeStrategy.calls],
                             [ETH_FIRST_BAR])
            self.assertEqual(_entry_rows(out), [_utc(t["entry_time"]) for t in reversed(early)])
            at_bound = [_trade(S1_FILL - MIN15, S1_EXIT)] + self._eth_engine_trades()[2:]
            _run_main(d, feed, out, at_bound, "--disable-trading-before-window")
            self.assertEqual(len(_FakeStrategy.calls), 1)
            self.assertEqual(_entry_rows(out), [_utc(L1_FILL), _utc(S1_FILL - MIN15)])
            _run_main(d, feed, out, early, "--allow-trading-before-window")
            self.assertEqual([c["trade_start_time_ms"] for c in _FakeStrategy.calls], [None])

    def test_an_entry_before_the_report_retries_from_the_signal_without_a_range(self) -> None:
        stamps = list(range(ETH_FIRST_BAR, _utc_ms(2025, 4, 4) + 1, MIN15))
        early = self._eth_engine_trades()
        again = early[1:2]
        with tempfile.TemporaryDirectory() as tmp:
            d = Path(tmp)
            feed, out = _probe(d, stamps, self._eth_tape(), metrics=None)
            printed = _run_main(d, feed, out, [], "--disable-trading-before-window",
                                trades_by_call=[early, again])
            self.assertEqual([c["trade_start_time_ms"] for c in _FakeStrategy.calls],
                             [ETH_FIRST_BAR, S1_FILL - MIN15])
            self.assertIn(
                "  emit-window: the run from the loaded feed's first bar entered at "
                "2025-04-01 03:00 UTC, before TV's first entry, where TV filled nothing: "
                "run again from 2025-04-01 06:15 UTC", printed)
            self.assertEqual(_entry_rows(out), ["2025-04-01 06:30"])
            at_bound = [_trade(S1_FILL - MIN15, S1_EXIT)] + early[2:]
            printed = _run_main(d, feed, out, at_bound, "--disable-trading-before-window")
            self.assertEqual(len(_FakeStrategy.calls), 1)
            self.assertNotIn("run again from", printed)
            self.assertEqual(_entry_rows(out), [_utc(L1_FILL), _utc(S1_FILL - MIN15)])
            _run_main(d, feed, out, early, "--allow-trading-before-window")
            self.assertEqual([c["trade_start_time_ms"] for c in _FakeStrategy.calls], [None])

    def test_entry_on_the_first_available_bar_is_reported(self) -> None:
        stamps = list(range(ETH_FIRST_BAR, _utc_ms(2025, 4, 2) + 1, MIN15))
        fill = ETH_FIRST_BAR + 2 * MIN15
        tape = [(1, "Exit long", _taipei(fill + HOUR), "X", "10.5"),
                (1, "Entry long", _taipei(fill), "L", "10")]
        with tempfile.TemporaryDirectory() as tmp:
            d = Path(tmp)
            feed, out = _probe(d, stamps, tape, metrics=ETH_METRICS)
            printed = _run_main(d, feed, out, [_trade(ETH_FIRST_BAR, fill),
                                               _trade(fill, fill + HOUR)],
                                "--disable-trading-before-window")
            self.assertEqual([c["trade_start_time_ms"] for c in _FakeStrategy.calls],
                             [ETH_FIRST_BAR])
            self.assertNotIn("run again from", printed)
            self.assertEqual(_entry_rows(out), [_utc(fill), _utc(ETH_FIRST_BAR)])

    def test_no_rerun_when_the_signal_bar_gate_admits_every_bar(self) -> None:
        stamps = list(range(ETH_FIRST_BAR, _utc_ms(2025, 4, 2) + 1, MIN15))
        fill = ETH_FIRST_BAR + 2 * MIN15
        tape = [(1, "Exit long", _taipei(fill + HOUR), "X", "10.5"),
                (1, "Entry long", _taipei(fill), "L", "10")]
        with tempfile.TemporaryDirectory() as tmp:
            feed, out = _probe(Path(tmp), stamps, tape, metrics=None)
            printed = _run_main(Path(tmp), feed, out, [_trade(ETH_FIRST_BAR, fill),
                                                       _trade(fill, fill + HOUR)],
                                "--disable-trading-before-window")
            self.assertEqual([c["trade_start_time_ms"] for c in _FakeStrategy.calls],
                             [fill - MIN15])
            self.assertNotIn("run again from", printed)
            self.assertEqual(_entry_rows(out), ["2025-04-01 00:30"])

    def test_a_date_only_tape_runs_once_from_the_feed_start(self) -> None:
        # No returned range: TradingView's first bar is not on record.
        stamps = list(range(ETH_FIRST_BAR, _utc_ms(2025, 4, 4) + 1, MIN15))
        browser = {k: v for k, v in ETH_METRICS.items()
                   if k not in ("tapeChannel", "rangeProvenance")}
        with tempfile.TemporaryDirectory() as tmp:
            d = Path(tmp)
            feed, out = _probe(d, stamps, self._eth_tape(), metrics=browser)
            _run_main(d, feed, out, self._eth_engine_trades())
            self.assertEqual([c["trade_start_time_ms"] for c in _FakeStrategy.calls], [stamps[0]])

    def test_explicit_emit_window_reports_what_it_gates(self) -> None:
        with tempfile.TemporaryDirectory() as tmp:
            d = Path(tmp)
            feed, out = _probe(d, self.F_1D, self._tape())
            window = d / "window.csv"
            _write_feed(window, self.F_1D[4:8])   # 10-03 .. 10-08
            printed = _run_main(d, feed, out, self._engine_trades(),
                                "--emit-window-ohlcv", str(window),
                                "--disable-trading-before-window")
            self.assertEqual(_FakeStrategy.calls[0]["trade_start_time_ms"], self.FRIDAY)
            self.assertEqual(_entry_rows(out), ["2025-10-06 13:30", "2025-10-03 13:30"])
            self.assertNotIn("emit-window:", printed)


if __name__ == "__main__":
    unittest.main()
