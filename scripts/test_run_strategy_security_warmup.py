#!/usr/bin/env python3
"""The requested ta.ema when run_strategy.py declares the chart's series origin.

A 15-minute strategy whose entry condition reads
``request.security(syminfo.tickerid, "240", ta.ema(close, 20))``
(tests/security_range_start_driver_strategy.cpp, built as a module) is run
through the driver's main() with metrics.json giving the first computed bar.
Both runs load only the chart feed, starting on that bar. The driver declares
``series_origin_ms`` and omits ``security_range_start_na_warmup``, so the
engine counts the requested EMA from the origin: na until 20 requested bars
exist, then the simple average of their closes, then the recursion.

Two rows, one per kind of symbol:

* a session-bound symbol: 15-minute bars of a 0930-1600 America/New_York
  session, two 240-minute bars a session (0930-1330 and 1330-1600);
* a symbol that trades around the clock: 15-minute bars from 00:00 UTC, six
  240-minute bars a day.

Invented bars, trades and metrics only: no TradingView measurement and no
private data. The expectation is the definition of the seeding over the
requested closes, which each row derives from the feed it wrote. The chart bar
on which a completed requested bar is first read is not these rows' target:
they accept the chart bar that closes the requested bar or the next one.

The module is named by PINEFORGE_SECURITY_WARMUP_DRIVER_SO (ctest sets it); a
run without it fails, it does not skip.
"""

from __future__ import annotations

import contextlib
import io
import json
import math
import os
import sys
import tempfile
import unittest
from datetime import datetime, timedelta, timezone
from pathlib import Path
from unittest import mock

import run_strategy

MIN15 = 15 * 60 * 1000
LENGTH = 20
REQUESTED_BARS = 26
MODULE_ENV = "PINEFORGE_SECURITY_WARMUP_DRIVER_SO"
MODULE = os.environ.get(MODULE_ENV, "")
TRACE_NAME = "requested_ema"
RANGE_TO = int(datetime(2026, 5, 1, tzinfo=timezone.utc).timestamp() * 1000)


def _stamp(ms: int) -> str:
    """A trade timestamp in UTC (tv_trades_csv_tz = utc)."""
    return datetime.fromtimestamp(ms / 1000.0, tz=timezone.utc).strftime("%Y-%m-%d %H:%M")


def _around_the_clock() -> list[list[int]]:
    """The chart bars of each 240-minute bar: sixteen 15-minute bars, from
    2025-04-01 00:00 UTC on."""
    origin = int(datetime(2025, 4, 1, tzinfo=timezone.utc).timestamp() * 1000)
    return [[origin + (16 * k + i) * MIN15 for i in range(16)] for k in range(REQUESTED_BARS)]


def _session_bound() -> list[list[int]]:
    """The chart bars of each 240-minute bar of weekday 0930-1600 New York
    sessions (daylight time: 13:30-20:00 UTC) from Monday 2025-06-02: sixteen
    bars for 0930-1330, ten for 1330-1600."""
    buckets: list[list[int]] = []
    day = datetime(2025, 6, 2, 13, 30, tzinfo=timezone.utc)
    while len(buckets) < REQUESTED_BARS:
        if day.weekday() < 5:
            opening = int(day.timestamp() * 1000)
            buckets.append([opening + i * MIN15 for i in range(16)])
            buckets.append([opening + i * MIN15 for i in range(16, 26)])
        day += timedelta(days=1)
    return buckets


def _sma_seeded_ema(values: list[float], length: int) -> list[float]:
    """The definition: na for length - 1 values, then the simple average of
    the first length values, then the recursion."""
    alpha = 2.0 / (length + 1.0)
    out: list[float] = []
    previous = math.nan
    for index, value in enumerate(values):
        if index + 1 < length:
            previous = math.nan
        elif index + 1 == length:
            previous = sum(values[:length]) / length
        else:
            previous = previous + alpha * (value - previous)
        out.append(previous)
    return out


def _probe(d: Path, stamps: list[int], closes: list[float], *, session: str,
           tz: str) -> Path:
    """The probe directory of one run: the feed, invented trades, the
    metrics.json that records the first computed bar, and the inputs."""
    feed = d / "feed.csv"
    with feed.open("w", encoding="utf-8") as f:
        f.write("timestamp,open,high,low,close,volume\n")
        for ts, close in zip(stamps, closes):
            f.write(f"{ts},{close - 0.25},{close + 0.5},{close - 0.75},{close},100\n")
    # Two invented trades. The first enters on the feed's second bar, so the
    # run's window opens on the first bar and stays there; the last entry is
    # where the driver ends the trace.
    with (d / "tv_trades.csv").open("w", encoding="utf-8-sig") as f:
        f.write("Trade number,Type,Date and time,Signal,Price USD\n")
        f.write(f"2,Exit long,{_stamp(stamps[-1])},X,{closes[-1]}\n")
        f.write(f"2,Entry long,{_stamp(stamps[-9])},L,{closes[-9]}\n")
        f.write(f"1,Exit long,{_stamp(stamps[5])},X,{closes[5]}\n")
        f.write(f"1,Entry long,{_stamp(stamps[1])},L,{closes[1]}\n")
    origin = stamps[0]
    metrics = {
        "symbol": "TEST:INVENTED", "interval": "15",
        "from": datetime.fromtimestamp(origin / 1000.0, tz=timezone.utc).strftime("%Y-%m-%d"),
        "to": "2026-05-01", "deepBacktesting": True,
        "rangeProvenance": {
            "schemaVersion": 1,
            "requestedRange": {"from": origin, "to": RANGE_TO},
            "returnedRange": {"from": origin, "to": RANGE_TO},
            "rangeProof": "covered",
        },
    }
    (d / "metrics.json").write_text(json.dumps(metrics), encoding="utf-8")
    (d / "inputs.json").write_text(json.dumps({
        "tv_trades_csv_tz": "utc", "input_tf": "15", "script_tf": "15",
        "runtime_overrides": {"session": session, "timezone": tz},
    }), encoding="utf-8")
    return feed


def _run_driver(d: Path, feed: Path, module: Path) -> tuple[dict, str]:
    """Drive run_strategy.main() on the built module; returns the trace
    document it wrote and everything it printed."""
    trace_path = d / "trace.json"
    argv = ["run_strategy.py", str(d), "--ohlcv", str(feed),
            "-o", str(d / "engine_trades.csv"), "--trace-json", str(trace_path)]
    # No switch of the caller's environment reaches the run.
    environment = {k: v for k, v in os.environ.items() if not k.startswith("PINEFORGE_")}
    printed = io.StringIO()
    errors = io.StringIO()
    with mock.patch.dict(os.environ, environment, clear=True), \
            mock.patch.object(run_strategy, "ensure_derived", lambda: None), \
            mock.patch.object(run_strategy, "find_strategy_lib",
                              lambda strategy_dir, so_name="strategy.so": module), \
            mock.patch.object(run_strategy, "REFERENCE_OHLCV", feed), \
            mock.patch.object(sys, "argv", argv), \
            contextlib.redirect_stdout(printed), contextlib.redirect_stderr(errors):
        rc = run_strategy.main()
    text = printed.getvalue() + errors.getvalue()
    assert rc == 0, text
    return json.loads(trace_path.read_text(encoding="utf-8")), text


class _RequestedEmaRow:
    """One run of the module through the driver, and what the requested EMA
    read on each chart bar."""

    def _check(self, buckets: list[list[int]], *, session: str, tz: str) -> None:
        self.assertTrue(
            MODULE and Path(MODULE).is_file(),
            f"{MODULE_ENV} must name the built strategy module (ctest sets it): {MODULE!r}")
        stamps = [ts for bucket in buckets for ts in bucket]
        closes = [100.0 + 0.25 * index for index in range(len(stamps))]
        close_of = dict(zip(stamps, closes))
        # A requested bar closes on its last chart bar.
        requested = [close_of[bucket[-1]] for bucket in buckets]
        expected = _sma_seeded_ema(requested, LENGTH)
        origin = stamps[0]
        window_end = stamps[-9]
        seed_bar = buckets[LENGTH - 1][-1]   # closes the 20th requested bar
        next_bar = buckets[LENGTH][0]        # opens the 21st
        with tempfile.TemporaryDirectory() as tmp:
            d = Path(tmp)
            feed = _probe(d, stamps, closes, session=session, tz=tz)
            document, printed = _run_driver(d, feed, Path(MODULE))
        series = [(int(e["timestamp"]), float(e["value"]))
                  for e in document["trace"] if e["name"] == TRACE_NAME]
        read_on = dict(series)
        # The run is the declared one: its origin is the feed's first bar, and
        # every chart bar from there to the last reference entry has a read.
        self.assertIn(f"declared {run_strategy._fmt_utc_ms(origin)}", printed)
        missing = [ts for ts in stamps if ts <= window_end and ts not in read_on]
        self.assertEqual(missing, [], "chart bars inside the window without a read")
        # The target: counted from the origin, the requested EMA is na until
        # LENGTH requested bars exist.
        early = [(ts, value) for ts, value in series
                 if ts < seed_bar and not math.isnan(value)]
        self.assertEqual(
            early[:3], [],
            f"the requested ta.ema(close, {LENGTH}) read a number on {len(early)} chart "
            f"bar(s) before {LENGTH} requested bars existed after the origin: it is "
            "seeded from its first value, not from the simple average")
        finite = [(ts, value) for ts, value in series if not math.isnan(value)]
        self.assertTrue(finite, "the requested EMA is na on every chart bar of the window")
        first_ts, first_value = finite[0]
        self.assertIn(
            first_ts, (seed_bar, next_bar),
            f"the seed is first read on the chart bar that closes requested bar {LENGTH} "
            "or on the next one")
        seed = sum(requested[:LENGTH]) / LENGTH
        self.assertTrue(
            math.isclose(first_value, seed, rel_tol=1e-9),
            f"the first number read is {first_value!r}; the simple average of the first "
            f"{LENGTH} requested closes is {seed!r}")
        # Then the recursion: one new value per completed requested bar.
        distinct: list[float] = []
        for _, value in finite:
            if not distinct or value != distinct[-1]:
                distinct.append(value)
        self.assertGreaterEqual(len(distinct), 4, "the seed and at least three recursion steps")
        self.assertLessEqual(len(distinct), len(expected) - (LENGTH - 1),
                             "more values than completed requested bars")
        for offset, value in enumerate(distinct):
            want = expected[LENGTH - 1 + offset]
            self.assertTrue(
                math.isclose(value, want, rel_tol=1e-9),
                f"requested bar {LENGTH + offset}: read {value!r}, the definition gives {want!r}")


class SessionBoundSymbolTests(_RequestedEmaRow, unittest.TestCase):
    """A 15-minute chart on a 0930-1600 America/New_York session."""

    def test_the_requested_ema_warms_up_from_the_origin_on_a_session(self) -> None:
        self._check(_session_bound(), session="0930-1600", tz="America/New_York")


class AroundTheClockSymbolTests(_RequestedEmaRow, unittest.TestCase):
    """15-minute bars around the clock."""

    def test_the_requested_ema_warms_up_from_the_origin_around_the_clock(self) -> None:
        self._check(_around_the_clock(), session="24x7", tz="UTC")


if __name__ == "__main__":
    unittest.main()
