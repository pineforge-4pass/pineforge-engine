#!/usr/bin/env python3
"""run_strategy.py declares the reference run's first computed chart bar to the
engine as the series origin.

TradingView computes a script from the first chart bar of its backtest range
and from no earlier bar. A tape's metrics.json records that bar as
``rangeProvenance.returnedRange.from`` (_tv_first_bar). When it is recorded,
the driver declares it to the engine as ``series_origin_ms``; when it is not,
nothing is declared. The chart ta.ema seeding does not hang on the
declaration: the engine's default is already TradingView's (na for length - 1
bars, then the simple average of the first length values), and the driver
never writes ``chart_ema_na_warmup`` itself.

What the rows hold apart:

* the origin is the reference's first computed bar: not the bar the trading
  window opens on, not the loaded feed's first bar, not ``ohlcv_start_ms``;
* the loaded feed is left as it is: bars loaded before the origin stay loaded,
  and a feed that starts after the origin is not padded;
* unless the probe sets its own security value, the driver omits
  ``security_range_start_na_warmup`` when the chart starts on the declared
  origin and runs alone (even if magnified). With request feeds, the chart
  must be daily or the only feed must be a same-symbol D or 1D request;
  neither a running magnifier nor probe requests are allowed on this route.
  The first request bar does not affect the choice. Other declared runs set
  the warm-up explicitly to the origin;
* a probe's own ``chart_ema_na_warmup``, ``security_range_start_na_warmup`` or
  ``series_origin_ms`` wins.

Public synthetic feeds, tapes and metrics only; the engine is stubbed out, so
the rows read what the driver hands the strategy library.
"""

from __future__ import annotations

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
import pf_release_run

MIN15 = 15 * 60 * 1000
DAY = 96 * MIN15
ORIGIN_KEY = "series_origin_ms"
CHART_KEY = "chart_ema_na_warmup"
SECURITY_KEY = "security_range_start_na_warmup"


def _utc_ms(y: int, m: int, d: int, hh: int = 0, mm: int = 0) -> int:
    return int(datetime(y, m, d, hh, mm, tzinfo=timezone.utc).timestamp() * 1000)


def _taipei(ms: int) -> str:
    """A tape stamp as the campaign's verifier writes it (utc_plus_8)."""
    tz = timezone(timedelta(hours=8))
    return datetime.fromtimestamp(ms / 1000.0, tz=tz).strftime("%Y-%m-%d %H:%M")


# TradingView's first computed bar, its first entry and that trade's exit.
ORIGIN = _utc_ms(2025, 4, 1)
ENTRY = ORIGIN + 60 * MIN15
EXIT = ENTRY + 8 * MIN15
RANGE_TO = _utc_ms(2026, 5, 1)
FEED_END = ORIGIN + 3 * 96 * MIN15
# expectation corrected: 0 -> ORIGIN, because the driver declares the warm-up
# at the origin on runs where the engine does not derive it and the probe sets no value.
WARMUP_AT_ORIGIN = f"request.security warm-up declared at the same instant ({SECURITY_KEY}={ORIGIN})"

RECORDED = {
    "symbol": "BINANCE:ETHUSDT.P", "interval": "15",
    "from": "2025-04-01", "to": "2026-05-01", "deepBacktesting": True,
    "rangeProvenance": {
        "schemaVersion": 1,
        "requestedRange": {"from": ORIGIN, "to": RANGE_TO},
        "returnedRange": {"from": ORIGIN, "to": RANGE_TO},
        "rangeProof": "covered",
    },
}
# A date-only export: no returned range, so no first computed bar.
DATE_ONLY = {"symbol": "BINANCE:ETHUSDT.P", "interval": "15",
             "from": "2025-04-01", "to": "2026-05-01", "deepBacktesting": True}


def _feed(first: int) -> list[int]:
    return list(range(first, FEED_END + 1, MIN15))


def _trade(entry_ms: int, exit_ms: int) -> dict:
    return {
        "is_long": True, "entry_time": entry_ms, "exit_time": exit_ms,
        "entry_price": 10.0, "exit_price": 10.5, "qty": 1.0,
        "pnl": 0.5, "pnl_pct": 5.0, "max_runup": 0.5, "max_drawdown": 0.0,
        "commission": 0.0, "entry_bar_index": 0, "exit_bar_index": 1,
        "open_at_end": False,
    }


class _FakeStrategy:
    """Stands in for Strategy: records the run kwargs, returns ``trades``."""
    calls: list[dict] = []
    declares_bar_magnifier = False
    trades_by_call: list[list[dict]] = []

    def __init__(self, so_path: Path) -> None:
        self.lib = None

    def run(self, bars_csv: Path, params=None, **kwargs) -> dict:
        _FakeStrategy.calls.append({"bars_csv": bars_csv, **kwargs})
        index = min(len(_FakeStrategy.calls), len(_FakeStrategy.trades_by_call)) - 1
        trades = _FakeStrategy.trades_by_call[index]
        return {
            "trades": [dict(t) for t in trades],
            "trace": [], "trace_names": [],
            "net_profit": sum(t["pnl"] for t in trades),
            "input_bars_processed": 0,
        }


def _probe(d: Path, stamps: list[int], *, metrics: dict | None = RECORDED,
           inputs: dict | None = None, entry: int = ENTRY,
           exit_: int = EXIT) -> tuple[Path, Path]:
    feed = d / "feed.csv"
    with feed.open("w", encoding="utf-8") as f:
        f.write("timestamp,open,high,low,close,volume\n")
        for ts in stamps:
            f.write(f"{ts},10,11,9,10.5,100\n")
    with (d / "tv_trades.csv").open("w", encoding="utf-8-sig") as f:
        f.write("Trade number,Type,Date and time,Signal,Price USD\n")
        f.write(f"1,Exit long,{_taipei(exit_)},X,10.5\n")
        f.write(f"1,Entry long,{_taipei(entry)},L,10\n")
    if metrics is not None:
        (d / "metrics.json").write_text(json.dumps(metrics), encoding="utf-8")
    (d / "inputs.json").write_text(
        json.dumps({"tv_trades_csv_tz": "utc_plus_8", **(inputs or {})}), encoding="utf-8")
    return feed, d / "engine_trades.csv"


def _run_main(strategy_dir: Path, feed: Path, out: Path, *extra: str,
              trades_by_call: list[list[dict]] | None = None) -> str:
    """Drive run_strategy.main() end to end with the engine stubbed out;
    returns everything it printed (stdout, then stderr)."""
    _FakeStrategy.calls.clear()
    _FakeStrategy.trades_by_call = trades_by_call or [[_trade(ENTRY, EXIT)]]
    argv = ["run_strategy.py", str(strategy_dir), "--ohlcv", str(feed),
            "-o", str(out), *extra]
    printed = io.StringIO()
    errors = io.StringIO()
    with mock.patch.object(run_strategy, "ensure_derived", lambda: None), \
            mock.patch.object(run_strategy, "find_strategy_lib",
                              lambda d, so_name="strategy.so": d / so_name), \
            mock.patch.object(run_strategy, "Strategy", _FakeStrategy), \
            mock.patch.object(run_strategy, "REFERENCE_OHLCV", feed), \
            mock.patch.object(sys, "argv", argv), \
            contextlib.redirect_stdout(printed), contextlib.redirect_stderr(errors):
        rc = run_strategy.main()
    assert rc == 0, printed.getvalue() + errors.getvalue()
    return printed.getvalue() + errors.getvalue()


def _metadata(call: dict) -> dict:
    """The syminfo metadata of one engine run, in the order it is applied."""
    return dict(call.get("syminfo_metadata") or {})


def _origin_line(printed: str) -> str:
    lines = [line for line in printed.splitlines() if line.startswith("  series-origin: ")]
    return lines[0] if len(lines) == 1 else ""


class DeclaredOriginTests(unittest.TestCase):
    """A tape that records TradingView's first computed bar."""

    def _run(self, first_feed_bar: int, **kwargs):
        with tempfile.TemporaryDirectory() as tmp:
            d = Path(tmp)
            feed, out = _probe(d, _feed(first_feed_bar), inputs=kwargs.pop("inputs", None))
            printed = _run_main(d, feed, out, **kwargs)
            # The driver hands the engine the resolved path.
            return printed, [dict(call) for call in _FakeStrategy.calls], feed.resolve()

    def test_a_feed_that_starts_on_the_reference_first_bar(self) -> None:
        printed, calls, feed = self._run(ORIGIN)
        self.assertEqual(len(calls), 1)
        metadata = _metadata(calls[0])
        # Chart-only feed starting on the origin: security_range_start_na_warmup
        # is absent so the engine derives request.security warm-up from the origin.
        self.assertEqual(list(metadata.items())[:1], [(ORIGIN_KEY, ORIGIN)])
        self.assertNotIn(SECURITY_KEY, metadata)
        self.assertNotIn(CHART_KEY, metadata)
        self.assertEqual(calls[0]["bars_csv"], feed)
        self.assertIsNone(calls[0].get("ohlcv_start_ms"))
        line = _origin_line(printed)
        self.assertIn("declared 2025-04-01 00:00 UTC", line)
        self.assertIn("metrics.json rangeProvenance.returnedRange.from", line)
        self.assertIn("where the loaded feed starts", line)

    def test_bars_loaded_before_the_origin_stay_loaded(self) -> None:
        first = ORIGIN - 20 * MIN15
        printed, calls, feed = self._run(first)
        self.assertEqual(len(calls), 1)
        metadata = _metadata(calls[0])
        # The origin is the reference's bar: not the feed's first bar, not the
        # bar the trading window opens on.
        self.assertEqual(metadata.get(ORIGIN_KEY), ORIGIN)
        self.assertEqual(calls[0]["trade_start_time_ms"], ENTRY - MIN15)
        self.assertNotEqual(metadata.get(ORIGIN_KEY), calls[0]["trade_start_time_ms"])
        self.assertNotEqual(metadata.get(ORIGIN_KEY), first)
        # The feed is handed over whole: nothing trims it to the origin.
        self.assertEqual(calls[0]["bars_csv"], feed)
        self.assertIsNone(calls[0].get("ohlcv_start_ms"))
        line = _origin_line(printed)
        self.assertIn("declared 2025-04-01 00:00 UTC", line)
        self.assertIn("20 bar(s) earlier, at 2025-03-31 19:00 UTC", line)

    def test_a_feed_that_starts_after_the_origin_lacks_reference_bars(self) -> None:
        first = ORIGIN + 8 * MIN15
        printed, calls, feed = self._run(first)
        self.assertEqual(len(calls), 1)
        metadata = _metadata(calls[0])
        # The reference's bar is declared as it is, earlier than the feed.
        # Chart starts after the origin (unread: no TradingView row).
        self.assertEqual(list(metadata.items())[:2],
                         [(ORIGIN_KEY, ORIGIN), (SECURITY_KEY, ORIGIN)])
        self.assertLess(metadata.get(ORIGIN_KEY, first), first)
        self.assertEqual(calls[0]["trade_start_time_ms"], ENTRY - MIN15)
        self.assertEqual(calls[0]["bars_csv"], feed)
        self.assertIsNone(calls[0].get("ohlcv_start_ms"))
        line = _origin_line(printed)
        self.assertIn("declared 2025-04-01 00:00 UTC", line)
        self.assertIn("starts later, at 2025-04-01 02:00 UTC", line)
        self.assertIn("without the reference's earlier bars", line)
        self.assertIn(WARMUP_AT_ORIGIN, line)

    def test_a_probe_trim_is_not_the_origin(self) -> None:
        # ohlcv_start_ms cuts the loaded feed; the origin stays the reference's.
        trim = ORIGIN + 4 * MIN15
        printed, calls, _ = self._run(ORIGIN - 20 * MIN15, inputs={"ohlcv_start_ms": trim})
        metadata = _metadata(calls[0])
        self.assertEqual(metadata.get(ORIGIN_KEY), ORIGIN)
        self.assertEqual(calls[0].get("ohlcv_start_ms"), trim)
        self.assertIn("starts later, at 2025-04-01 01:00 UTC", _origin_line(printed))

    def test_a_run_repeated_from_the_signal_bar_keeps_the_origin(self) -> None:
        # The first run opens its window on TradingView's first bar and enters
        # before TradingView's first entry, so it runs again from the signal
        # bar: the window moves, the origin does not.
        early = _trade(ORIGIN + 2 * MIN15, ORIGIN + 6 * MIN15)
        printed, calls, _ = self._run(
            ORIGIN, trades_by_call=[[early, _trade(ENTRY, EXIT)], [_trade(ENTRY, EXIT)]])
        self.assertEqual(len(calls), 2)
        self.assertEqual(calls[0]["trade_start_time_ms"], ORIGIN)
        self.assertEqual(calls[1]["trade_start_time_ms"], ENTRY - MIN15)
        for call in calls:
            self.assertEqual(_metadata(call).get(ORIGIN_KEY), ORIGIN)
        self.assertEqual(printed.count("  series-origin: "), 1)

    def test_a_probe_that_switches_the_chart_seeding_off_wins(self) -> None:
        printed, calls, _ = self._run(
            ORIGIN, inputs={"runtime_overrides": {"syminfo_metadata": {CHART_KEY: 0}}})
        metadata = _metadata(calls[0])
        keys = list(metadata)
        # Chart-only feed starting on the origin: security_range_start_na_warmup
        # is absent, so the probe's chart_ema_na_warmup follows the origin directly.
        self.assertEqual(keys[:2], [ORIGIN_KEY, CHART_KEY])
        self.assertNotIn(SECURITY_KEY, metadata)
        self.assertEqual(metadata.get(ORIGIN_KEY), ORIGIN)
        # Applied after the origin, so the engine's last writer is the probe.
        self.assertEqual(metadata.get(CHART_KEY), 0)
        self.assertGreater(keys.index(CHART_KEY), keys.index(ORIGIN_KEY))
        self.assertIn("chart_ema_na_warmup=0", _origin_line(printed))

    def test_a_probe_that_sets_the_security_warm_up_keeps_it(self) -> None:
        printed, calls, _ = self._run(
            ORIGIN, inputs={"runtime_overrides": {"syminfo_metadata": {SECURITY_KEY: ORIGIN}}})
        metadata = _metadata(calls[0])
        keys = list(metadata)
        self.assertEqual(keys[0], ORIGIN_KEY)
        self.assertEqual(metadata.get(ORIGIN_KEY), ORIGIN)
        self.assertEqual(metadata.get(SECURITY_KEY), ORIGIN)
        self.assertGreater(keys.index(SECURITY_KEY), keys.index(ORIGIN_KEY))
        self.assertIn("as the probe sets it", _origin_line(printed))

    def test_lot_metadata_is_kept(self) -> None:
        _, calls, _ = self._run(ORIGIN, inputs={"runtime_overrides": {"mincontract": 0.25}})
        metadata = _metadata(calls[0])
        # Chart-only feed starting on the origin: security_range_start_na_warmup
        # is absent, so the probe's lot metadata follows the origin directly.
        self.assertEqual(list(metadata.items())[:2], [(ORIGIN_KEY, ORIGIN), ("mincontract", 0.25)])
        self.assertNotIn(SECURITY_KEY, metadata)
        self.assertEqual(metadata.get("mincontract"), 0.25)

    def test_the_docker_runner_forwards_the_declared_origin(self) -> None:
        with tempfile.TemporaryDirectory() as tmp:
            d = Path(tmp)
            feed, out = _probe(d, _feed(ORIGIN))
            (d / "generated.cpp").write_text("// generated\n")
            calendar = d / "calendar.json"
            calendar.write_text(json.dumps({"schema": run_strategy.SESSION_CALENDAR_SCHEMA,
                                            "sessions": [[ORIGIN, ORIGIN + MIN15]]}))
            with mock.patch.dict(run_strategy.os.environ, {
                    run_strategy.SESSION_CALENDAR_ENV: str(calendar),
                    run_strategy.SESSION_CALENDAR_SHA256_ENV: "",
                    run_strategy.MAGNIFIER_FEED_ENV: ""}), \
                    mock.patch.object(pf_release_run, "run_release", return_value={}) as launch:
                printed = _run_main(d, feed, out, "--runner", "docker")
        launch.assert_called_once()
        metadata = launch.call_args.kwargs["syminfo"] or {}
        # Chart-only feed starting on the origin: security_range_start_na_warmup
        # is absent, so only the origin precedes the forwarded probe metadata.
        self.assertEqual(list(metadata["syminfo_metadata"].items())[:1],
                         [(ORIGIN_KEY, ORIGIN)])
        self.assertNotIn(SECURITY_KEY, metadata["syminfo_metadata"])
        self.assertEqual(metadata["syminfo_metadata"]["symbol_calendar_days"], 1)
        self.assertIn("--runner docker does not apply a declared bar magnifier or session calendar", printed)
        self.assertIn("--runner docker does not apply the declared series origin", printed)

    def test_the_docker_runner_forwards_the_declared_origin_and_warmup_when_feed_precedes_origin(self) -> None:
        with tempfile.TemporaryDirectory() as tmp:
            d = Path(tmp)
            feed, out = _probe(d, _feed(ORIGIN - 20 * MIN15))
            (d / "generated.cpp").write_text("// generated\n")
            calendar = d / "calendar.json"
            calendar.write_text(json.dumps({"schema": run_strategy.SESSION_CALENDAR_SCHEMA,
                                            "sessions": [[ORIGIN, ORIGIN + MIN15]]}))
            with mock.patch.dict(run_strategy.os.environ, {
                    run_strategy.SESSION_CALENDAR_ENV: str(calendar),
                    run_strategy.SESSION_CALENDAR_SHA256_ENV: "",
                    run_strategy.MAGNIFIER_FEED_ENV: ""}), \
                    mock.patch.object(pf_release_run, "run_release", return_value={}) as launch:
                printed = _run_main(d, feed, out, "--runner", "docker")
        launch.assert_called_once()
        metadata = launch.call_args.kwargs["syminfo"] or {}
        # Chart starts before the origin (unread: no TradingView row).
        self.assertEqual(list(metadata["syminfo_metadata"].items())[:2],
                         [(ORIGIN_KEY, ORIGIN), (SECURITY_KEY, ORIGIN)])
        self.assertEqual(metadata["syminfo_metadata"]["symbol_calendar_days"], 1)
        self.assertIn("--runner docker does not apply a declared bar magnifier or session calendar", printed)
        self.assertIn("--runner docker does not apply the declared series origin", printed)


class UndeclaredOriginTests(unittest.TestCase):
    """Runs the driver declares nothing for."""

    def test_a_tape_without_a_returned_range(self) -> None:
        cases = (
            ("date-only export", DATE_ONLY, None),
            ("no metrics.json", None, None),
            ("date-only export with probe metadata", DATE_ONLY,
             {"runtime_overrides": {"mincontract": 0.25}}),
        )
        for name, metrics, inputs in cases:
            with self.subTest(case=name), tempfile.TemporaryDirectory() as tmp:
                d = Path(tmp)
                feed, out = _probe(d, _feed(ORIGIN), metrics=metrics, inputs=inputs)
                printed = _run_main(d, feed, out)
                self.assertEqual(len(_FakeStrategy.calls), 1)
                metadata = _metadata(_FakeStrategy.calls[0])
                if inputs is not None:
                    self.assertEqual(list(metadata.items())[:1], [("mincontract", 0.25)])
                    self.assertIn("not declared", _origin_line(printed))
                self.assertNotIn(ORIGIN_KEY, metadata)
                self.assertNotIn(SECURITY_KEY, metadata)
                self.assertNotIn(CHART_KEY, metadata)

    def test_a_tape_without_a_returned_range_says_so(self) -> None:
        with tempfile.TemporaryDirectory() as tmp:
            d = Path(tmp)
            feed, out = _probe(d, _feed(ORIGIN), metrics=DATE_ONLY)
            printed = _run_main(d, feed, out)
        self.assertIn("not declared", _origin_line(printed))

    def test_a_run_without_a_tape_window(self) -> None:
        # --no-trim-output and --emit-window-ohlcv measure the feed they were
        # given: no tape window, no range end, no origin.
        for extra in (("--no-trim-output",), ("--emit-window-ohlcv", "FEED")):
            for inputs in (None, {"runtime_overrides": {"mincontract": 0.25}}):
                with self.subTest(extra=extra, inputs=inputs), tempfile.TemporaryDirectory() as tmp:
                    d = Path(tmp)
                    feed, out = _probe(d, _feed(ORIGIN), inputs=inputs)
                    argv = [str(feed) if value == "FEED" else value for value in extra]
                    printed = _run_main(d, feed, out, *argv)
                    self.assertEqual(len(_FakeStrategy.calls), 1)
                    metadata = _metadata(_FakeStrategy.calls[0])
                    if inputs is not None:
                        self.assertEqual(list(metadata.items())[:1], [("mincontract", 0.25)])
                    self.assertNotIn(ORIGIN_KEY, metadata)
                    self.assertNotIn(SECURITY_KEY, metadata)
                    self.assertEqual(_origin_line(printed), "")

    def test_a_probe_that_declares_its_own_origin_keeps_it(self) -> None:
        own = ORIGIN - 4 * MIN15
        cases = (
            ("feed at recorded origin", ORIGIN, {ORIGIN_KEY: own}),
            ("feed at probe origin with lot metadata", own,
             {ORIGIN_KEY: own, "mincontract": 0.25}),
        )
        for name, first_bar, syminfo in cases:
            with self.subTest(case=name), tempfile.TemporaryDirectory() as tmp:
                d = Path(tmp)
                feed, out = _probe(d, _feed(first_bar), inputs={
                    "runtime_overrides": {"syminfo_metadata": syminfo}})
                printed = _run_main(d, feed, out)
                self.assertEqual(len(_FakeStrategy.calls), 1)
                metadata = _metadata(_FakeStrategy.calls[0])
                # The probe's declaration is passed on as written: its own origin, and
                # no key of the driver's beside it.
                self.assertEqual(metadata.get(ORIGIN_KEY), own)
                if "mincontract" in syminfo:
                    self.assertEqual(list(metadata.items())[:2],
                                     [(ORIGIN_KEY, own), ("mincontract", 0.25)])
                self.assertNotIn(SECURITY_KEY, metadata)
                self.assertIn("the probe's own series_origin_ms", _origin_line(printed))


class SeriesOriginPlanTests(unittest.TestCase):
    """The rule itself (_series_origin_plan), away from main()."""

    SOURCE = "metrics.json rangeProvenance.returnedRange.from"

    def _plan(self, metadata, tv_first_bar, feed_ts, **kwargs):
        plan = getattr(run_strategy, "_series_origin_plan", None)
        self.assertIsNotNone(plan, "run_strategy._series_origin_plan is missing")
        if not kwargs:
            return plan(metadata, tv_first_bar, feed_ts)
        try:
            return plan(metadata, tv_first_bar, feed_ts, **kwargs)
        except TypeError as err:
            self.fail(f"run_strategy._series_origin_plan refused {kwargs}: {err}")

    def test_the_declared_order(self) -> None:
        probe = {"qty_step": 0.5, CHART_KEY: 0, "mincontract": 0.25}
        before = dict(probe)
        # Neither route for deriving the warm-up was selected (unread: no TradingView row).
        plan = self._plan(probe, (ORIGIN, self.SOURCE), _feed(ORIGIN))
        self.assertEqual(list(plan.metadata.items()), [
            (ORIGIN_KEY, ORIGIN), (SECURITY_KEY, ORIGIN),
            ("qty_step", 0.5), (CHART_KEY, 0), ("mincontract", 0.25)])
        self.assertTrue(plan.declared)
        # The probe's own mapping is not written to.
        self.assertEqual(probe, before)

    def test_no_metadata_at_all(self) -> None:
        # Neither route for deriving the warm-up was selected (unread: no TradingView row).
        plan = self._plan(None, (ORIGIN, self.SOURCE), _feed(ORIGIN))
        self.assertEqual(list(plan.metadata.items()),
                         [(ORIGIN_KEY, ORIGIN), (SECURITY_KEY, ORIGIN)])
        self.assertTrue(plan.declared)

    def test_the_security_warm_up_is_declared_at_the_origin(self) -> None:
        reference = (ORIGIN, self.SOURCE)
        for first in (ORIGIN, ORIGIN + MIN15):
            feed = _feed(first)
            with self.subTest(first=first):
                plan = self._plan({"mincontract": 0.25}, reference, feed, chart_only=True)
                self.assertTrue(plan.declared)
                self.assertEqual(plan.metadata[ORIGIN_KEY], ORIGIN)
                if first == ORIGIN:
                    self.assertNotIn(SECURITY_KEY, plan.metadata)
                    self.assertIn("from the declared origin", plan.detail)
                else:
                    # Chart starts after the origin (unread: no TradingView row).
                    self.assertEqual(plan.metadata[SECURITY_KEY], ORIGIN)
                    self.assertIn(WARMUP_AT_ORIGIN, plan.detail)
            # A probe can switch the warm-up off or choose a different instant on either route.
            for own in (0, ORIGIN - MIN15):
                with self.subTest(first=first, own=own):
                    plan = self._plan({SECURITY_KEY: own}, reference, feed, chart_only=True)
                    self.assertTrue(plan.declared)
                    self.assertEqual(list(plan.metadata.items()),
                                     [(ORIGIN_KEY, ORIGIN), (SECURITY_KEY, own)])
                    self.assertIn(f"as the probe sets it ({SECURITY_KEY}={own})", plan.detail)

    def test_nothing_recorded_changes_nothing(self) -> None:
        for metadata in (None, {"mincontract": 0.25}, {CHART_KEY: 1}):
            with self.subTest(metadata=metadata):
                plan = self._plan(metadata, None, _feed(ORIGIN))
                self.assertFalse(plan.declared)
                self.assertEqual(plan.metadata, metadata)
                self.assertIn("not declared", plan.detail)

    def test_the_probe_origin_is_kept(self) -> None:
        own = {ORIGIN_KEY: ORIGIN - MIN15, "mincontract": 0.25}
        plan = self._plan(own, (ORIGIN, self.SOURCE), _feed(ORIGIN))
        self.assertFalse(plan.declared)
        self.assertEqual(list(plan.metadata.items()), list(own.items()))
        self.assertIn("the probe's own series_origin_ms", plan.detail)

    def test_an_empty_feed(self) -> None:
        # No first chart bar to match the origin (unread: no TradingView row).
        plan = self._plan(None, (ORIGIN, self.SOURCE), [], chart_only=True)
        self.assertTrue(plan.declared)
        self.assertEqual(plan.metadata.get(ORIGIN_KEY), ORIGIN)
        self.assertEqual(plan.metadata.get(SECURITY_KEY), ORIGIN)
        self.assertIn("no bar", plan.detail)

    def test_d2_chart_only_feed_at_origin_omits_security_override(self) -> None:
        probe = {"qty_step": 0.5, CHART_KEY: 0, "mincontract": 0.25}
        before = dict(probe)
        plan = self._plan(probe, (ORIGIN, self.SOURCE), _feed(ORIGIN), chart_only=True)
        self.assertEqual(list(plan.metadata.items()), [
            (ORIGIN_KEY, ORIGIN),
            ("qty_step", 0.5), (CHART_KEY, 0), ("mincontract", 0.25)])
        self.assertNotIn(SECURITY_KEY, plan.metadata)
        self.assertTrue(plan.declared)
        self.assertIn("request.security warm-up is the engine's own, from the declared origin",
                      plan.detail)
        # The probe's own mapping is not written to.
        self.assertEqual(probe, before)


class ChartOnlySecurityWarmupTests(unittest.TestCase):
    """Which request feeds take their warm-up from the declared chart origin."""

    @staticmethod
    def _write_csv(path: Path, stamps: list[int]) -> Path:
        with path.open("w", encoding="utf-8") as f:
            f.write("timestamp,open,high,low,close,volume\n")
            for ts in stamps:
                f.write(f"{ts},10,11,9,10.5,100\n")
        return path

    def test_d1_chart_only_feed_at_origin_omits_security_override(self) -> None:
        with tempfile.TemporaryDirectory() as tmp:
            d = Path(tmp)
            feed, out = _probe(d, _feed(ORIGIN))
            printed = _run_main(d, feed, out)
            self.assertEqual(len(_FakeStrategy.calls), 1)
            metadata = _metadata(_FakeStrategy.calls[0])
            self.assertEqual(list(metadata.items())[:1], [(ORIGIN_KEY, ORIGIN)])
            self.assertNotIn(SECURITY_KEY, metadata)
            self.assertIn(
                "request.security warm-up is the engine's own, from the declared origin",
                _origin_line(printed))

    def test_control_feed_starts_before_origin(self) -> None:
        # Chart starts before the origin (unread: no TradingView row).
        with tempfile.TemporaryDirectory() as tmp:
            d = Path(tmp)
            feed, out = _probe(d, _feed(ORIGIN - 20 * MIN15))
            printed = _run_main(d, feed, out)
            self.assertEqual(len(_FakeStrategy.calls), 1)
            metadata = _metadata(_FakeStrategy.calls[0])
            self.assertEqual(list(metadata.items())[:2],
                             [(ORIGIN_KEY, ORIGIN), (SECURITY_KEY, ORIGIN)])
            self.assertIn(WARMUP_AT_ORIGIN, _origin_line(printed))

    def test_control_auxiliary_request_feed_attached(self) -> None:
        # Intraday chart with a finer auxiliary feed (unread: no TradingView row).
        with tempfile.TemporaryDirectory() as tmp:
            d = Path(tmp)
            self._write_csv(d / "aux.csv", _feed(ORIGIN))
            feed, out = _probe(d, _feed(ORIGIN), inputs={
                "aux_security_ohlcv_csv": "aux.csv",
                "aux_security_input_tf": "1",
            })
            printed = _run_main(d, feed, out)
            self.assertEqual(len(_FakeStrategy.calls), 1)
            metadata = _metadata(_FakeStrategy.calls[0])
            self.assertEqual(list(metadata.items())[:2],
                             [(ORIGIN_KEY, ORIGIN), (SECURITY_KEY, ORIGIN)])
            self.assertIn(WARMUP_AT_ORIGIN, _origin_line(printed))

    def _auxiliary_plan(self, *, magnifier_status=None, requests=None):
        with tempfile.TemporaryDirectory() as tmp:
            d = Path(tmp)
            end = EXIT + MIN15
            finer = self._write_csv(d / "aux.csv", list(range(ORIGIN, end, 60_000)))
            magnifier = magnifier_status is not None
            feed, out = _probe(d, list(range(ORIGIN, end, MIN15)), inputs={
                "script_tf": "15", "input_tf": "15",
                "aux_security_ohlcv_csv": finer.name, "aux_security_input_tf": "1",
                "runtime_overrides": {"bar_magnifier": magnifier},
            })
            with mock.patch.object(run_strategy, "load_probe_requests", return_value=requests), \
                    mock.patch.object(_FakeStrategy, "declares_bar_magnifier", magnifier), \
                    mock.patch.dict(run_strategy.os.environ, {
                        run_strategy.MAGNIFIER_FEED_ENV: str(finer),
                    }, clear=True):
                printed = _run_main(d, feed, out)
            if magnifier:
                self.assertIn(f"  magnifier: {magnifier_status}:", printed)
            self.assertEqual(len(_FakeStrategy.calls), 1)
            call = _FakeStrategy.calls[0]
            self.assertEqual(call["bars_csv"], feed.resolve())
            self.assertEqual(call["script_tf"], "15")
            self.assertEqual(call["aux_security_ohlcv_csv"], finer.resolve())
            self.assertEqual(call["aux_security_input_tf"], "1")
            self.assertFalse(call.get("native_security_feeds"))
            self.assertIs(call.get("probe_requests"), requests)
            self.assertEqual(call["bar_magnifier"], magnifier)
            return _metadata(call), _origin_line(printed)

    def test_intraday_finer_auxiliary_feed_declares_warmup(self) -> None:
        # Finer intraday request without a running magnifier (unread: no TradingView row).
        for status in (None, "declared-not-run"):
            with self.subTest(status=status):
                metadata, line = self._auxiliary_plan(magnifier_status=status)
                self.assertEqual(list(metadata.items())[:2],
                                 [(ORIGIN_KEY, ORIGIN), (SECURITY_KEY, ORIGIN)])
                self.assertIn(WARMUP_AT_ORIGIN, line)

    def test_magnified_auxiliary_feed_declares_warmup(self) -> None:
        # Running magnifier with an auxiliary feed (unread: no TradingView row).
        # The planner declines an attached auxiliary feed. Supply its declared
        # result here to exercise the origin rule with that feed still attached.
        def declared(params, chart, kwargs):
            return run_strategy.MagnifierPlan("declared", "auxiliary feed attached", chart, kwargs)

        with mock.patch.object(run_strategy, "_declared_magnifier_plan", declared):
            metadata, line = self._auxiliary_plan(magnifier_status="declared")
        self.assertEqual(list(metadata.items())[:2], [(ORIGIN_KEY, ORIGIN), (SECURITY_KEY, ORIGIN)])
        self.assertIn(WARMUP_AT_ORIGIN, line)

    def test_auxiliary_feed_with_probe_requests_declares_warmup(self) -> None:
        # Auxiliary feed with probe requests (unread: no TradingView row).
        requests = {"feeds": [], "recorded": [
            {"key": "daily", "rows": 1, "open_ms": [ORIGIN], "values": [10.0]}]}
        metadata, line = self._auxiliary_plan(requests=requests)
        self.assertEqual(list(metadata.items())[:2], [(ORIGIN_KEY, ORIGIN), (SECURITY_KEY, ORIGIN)])
        self.assertIn(WARMUP_AT_ORIGIN, line)

    def _native_plan(self, feeds, *, chart_start=ORIGIN, auxiliary=False, inputs=None):
        with tempfile.TemporaryDirectory() as tmp:
            d = Path(tmp)
            files = {tf: self._write_csv(d / f"native_{tf}.csv", stamps).name
                     for tf, stamps in feeds.items()}
            options = {"native_security_feeds": files, **(inputs or {})}
            if auxiliary:
                options["aux_security_ohlcv_csv"] = self._write_csv(
                    d / "aux.csv", [ORIGIN, ORIGIN + 60_000]).name
                options["aux_security_input_tf"] = "1"
            feed, out = _probe(d, _feed(chart_start), inputs=options)
            printed = _run_main(d, feed, out)
            self.assertEqual(len(_FakeStrategy.calls), 1)
            call = _FakeStrategy.calls[0]
            self.assertEqual(set(call["native_security_feeds"]), set(feeds))
            if auxiliary:
                self.assertEqual(call.get("aux_security_ohlcv_csv"), (d / "aux.csv").resolve())
                self.assertEqual(call.get("aux_security_input_tf"), "1")
            return _metadata(call), _origin_line(printed)

    def test_native_feeds_start_in_range(self) -> None:
        for first in (ORIGIN, ORIGIN + DAY):
            with self.subTest(first=first):
                metadata, line = self._native_plan({"D": [first]})
                self.assertEqual(list(metadata.items())[:1], [(ORIGIN_KEY, ORIGIN)])
                self.assertNotIn(SECURITY_KEY, metadata)
                self.assertIn("request.security warm-up is the engine's own, from the declared origin",
                              line)

    def test_midweek_intraday_native_feeds_declare_warmup(self) -> None:
        # Multiple native requests on an intraday chart (unread: no TradingView row).
        # The chart starts on Tuesday; its weekly bar opened on Monday.
        metadata, line = self._native_plan({
            "60": [ORIGIN], "D": [ORIGIN], "W": [ORIGIN - DAY],
        })
        self.assertEqual(list(metadata.items())[:2], [(ORIGIN_KEY, ORIGIN), (SECURITY_KEY, ORIGIN)])
        self.assertIn(WARMUP_AT_ORIGIN, line)

    def test_intraday_native_feed_history_declares_warmup(self) -> None:
        # Multiple native requests with history before the chart origin (unread: no TradingView row).
        metadata, line = self._native_plan({"60": [ORIGIN], "D": [ORIGIN - DAY, ORIGIN]})
        self.assertEqual(list(metadata.items())[:2], [(ORIGIN_KEY, ORIGIN), (SECURITY_KEY, ORIGIN)])
        self.assertIn(WARMUP_AT_ORIGIN, line)

    def test_empty_native_feed_declaration_uses_origin(self) -> None:
        # Only the declaration is under test; execution refuses an empty native feed.
        metadata, _ = self._native_plan({"D": []})
        self.assertEqual(list(metadata.items())[:1], [(ORIGIN_KEY, ORIGIN)])
        self.assertNotIn(SECURITY_KEY, metadata)

    def test_native_chart_must_start_on_origin(self) -> None:
        # Chart starts before or after the origin with a daily feed (unread: no TradingView row).
        for first in (ORIGIN - MIN15, ORIGIN + MIN15):
            with self.subTest(first=first):
                metadata, _ = self._native_plan({"D": [ORIGIN]}, chart_start=first)
                self.assertEqual(list(metadata.items())[:2],
                                 [(ORIGIN_KEY, ORIGIN), (SECURITY_KEY, ORIGIN)])

    def test_intraday_native_and_auxiliary_feeds_declare_warmup(self) -> None:
        # Both request feed types on an intraday chart (unread: no TradingView row).
        metadata, line = self._native_plan({"D": [ORIGIN]}, auxiliary=True)
        self.assertEqual(list(metadata.items())[:2], [(ORIGIN_KEY, ORIGIN), (SECURITY_KEY, ORIGIN)])
        self.assertIn(WARMUP_AT_ORIGIN, line)

    def test_native_and_probe_requests_declare_warmup(self) -> None:
        # Native feed with probe requests (unread: no TradingView row).
        requests = {"feeds": [], "recorded": [
            {"key": "daily", "rows": 1, "open_ms": [ORIGIN], "values": [10.0]}]}
        with mock.patch.object(run_strategy, "load_probe_requests", return_value=requests):
            metadata, _ = self._native_plan({"D": [ORIGIN]})
        self.assertIs(_FakeStrategy.calls[0]["probe_requests"], requests)
        self.assertEqual(list(metadata.items())[:2], [(ORIGIN_KEY, ORIGIN), (SECURITY_KEY, ORIGIN)])

    def test_native_feed_respects_probe_warmup(self) -> None:
        for value in (0, ORIGIN + MIN15):
            with self.subTest(value=value):
                metadata, line = self._native_plan({"D": [ORIGIN]}, inputs={
                    "runtime_overrides": {"syminfo_metadata": {SECURITY_KEY: value}}})
                self.assertEqual(list(metadata.items())[:2],
                                 [(ORIGIN_KEY, ORIGIN), (SECURITY_KEY, value)])
                self.assertIn("as the probe sets it", line)

    def test_same_symbol_daily_request_feed_uses_the_origin(self) -> None:
        for timeframe in ("D", "1D"):
            for route in ("native", "auxiliary"):
                with self.subTest(timeframe=timeframe, route=route), tempfile.TemporaryDirectory() as tmp:
                    d = Path(tmp)
                    daily = self._write_csv(
                        d / "daily.csv", [ORIGIN + i * DAY for i in range(-1, 7)])
                    if route == "native":
                        feed, out = _probe(d, _feed(ORIGIN), inputs={
                            "native_security_feeds": {timeframe: daily.name},
                        })
                        printed = _run_main(d, feed, out)
                    else:
                        # Auxiliary inputs must be finer than the chart timeframe.
                        entry, exit_ = ORIGIN + 2 * DAY, ORIGIN + 4 * DAY
                        feed, out = _probe(
                            d, [ORIGIN + i * 2 * DAY for i in range(4)],
                            metrics={**RECORDED, "interval": "2D"},
                            inputs={
                                "input_tf": "2D", "script_tf": "2D",
                                "aux_security_ohlcv_csv": daily.name,
                                "aux_security_input_tf": timeframe,
                            },
                            entry=entry, exit_=exit_,
                        )
                        printed = _run_main(d, feed, out, trades_by_call=[[_trade(entry, exit_)]])
                    self.assertEqual(len(_FakeStrategy.calls), 1)
                    call = _FakeStrategy.calls[0]
                    if route == "native":
                        self.assertIn(timeframe, call["native_security_feeds"])
                    else:
                        self.assertEqual(call["aux_security_input_tf"], timeframe)
                    metadata = _metadata(call)
                    self.assertEqual(list(metadata.items())[:1], [(ORIGIN_KEY, ORIGIN)])
                    self.assertNotIn(SECURITY_KEY, metadata)
                    self.assertIn(
                        "request.security warm-up is the engine's own, from the declared origin",
                        _origin_line(printed))

    def test_control_probe_sets_security_warmup(self) -> None:
        with tempfile.TemporaryDirectory() as tmp:
            d = Path(tmp)
            feed, out = _probe(d, _feed(ORIGIN), inputs={
                "runtime_overrides": {"syminfo_metadata": {SECURITY_KEY: 0}},
            })
            printed = _run_main(d, feed, out)
            self.assertEqual(len(_FakeStrategy.calls), 1)
            metadata = _metadata(_FakeStrategy.calls[0])
            self.assertEqual(list(metadata.items())[:2],
                             [(ORIGIN_KEY, ORIGIN), (SECURITY_KEY, 0)])
            line = _origin_line(printed)
            self.assertIn("as the probe sets it", line)
            self.assertIn(f"{SECURITY_KEY}=0", line)

    def test_control_pinned_probe_requests(self) -> None:
        # Pinned cross-symbol request (unread: no TradingView row).
        with tempfile.TemporaryDirectory() as tmp:
            slug = "probe-xsym"
            d = Path(tmp) / slug
            d.mkdir()
            feed, out = _probe(d, _feed(ORIGIN))
            requests_root = Path(tmp) / "requests"
            probe_req_dir = requests_root / slug
            (probe_req_dir / "files").mkdir(parents=True)
            req_feed_bytes = (
                "timestamp,time_close,open,high,low,close,volume\n"
                f"{ORIGIN},{ORIGIN + MIN15 - 1},100,101,99,100.5,50\n"
            ).encode("utf-8")
            req_feed_sha = hashlib.sha256(req_feed_bytes).hexdigest()
            (probe_req_dir / "files" / req_feed_sha).write_bytes(req_feed_bytes)
            manifest = {
                "schemaVersion": run_strategy.REQUESTS_SCHEMA,
                "probe": {
                    "probeId": slug,
                    "slug": slug,
                    "symbol": "BINANCE:ETHUSDT.P",
                    "timeframe": "15",
                    "strategySha256": "0" * 64,
                },
                "window": {"fromMs": ORIGIN, "toMs": RANGE_TO},
                "symbols": {
                    "BINANCE:BTCUSDT.P": {
                        "canonical": "BINANCE:BTCUSDT.P",
                        "valid": True,
                        "facts": {
                            "type": "crypto",
                            "timezone": "UTC",
                            "session": "24x7",
                            "currency": "USDT",
                            "mintick": 0.01,
                        },
                        "factsSha256": "1" * 64,
                    },
                },
                "feeds": [
                    {
                        "symbol": "BINANCE:BTCUSDT.P",
                        "timeframe": "1D",
                        "sha256": req_feed_sha,
                        "bytes": len(req_feed_bytes),
                        "columns": [
                            "timestamp", "time_close", "open", "high",
                            "low", "close", "volume",
                        ],
                        "provenanceSha256": "2" * 64,
                    },
                ],
                "recorded": [],
                "libraries": [],
            }
            (probe_req_dir / "requests.json").write_text(
                json.dumps(manifest), encoding="utf-8")
            with mock.patch.dict(run_strategy.os.environ, {
                    run_strategy.REQUESTS_ROOT_ENV: str(requests_root)}):
                printed = _run_main(d, feed, out)
            self.assertEqual(len(_FakeStrategy.calls), 1)
            self.assertIsNotNone(_FakeStrategy.calls[0].get("probe_requests"))
            metadata = _metadata(_FakeStrategy.calls[0])
            self.assertEqual(list(metadata.items())[:2],
                             [(ORIGIN_KEY, ORIGIN), (SECURITY_KEY, ORIGIN)])
            self.assertIn(WARMUP_AT_ORIGIN, _origin_line(printed))

    def test_control_daily_declared_magnifier(self) -> None:
        # Running daily magnifier adds a native request feed (unread: no TradingView row).
        with tempfile.TemporaryDirectory() as tmp:
            d = Path(tmp)
            daily_stamps = [ORIGIN + i * DAY for i in range(4)]
            tv_entry = ORIGIN + DAY
            tv_exit = ORIGIN + 2 * DAY
            feed, out = _probe(
                d, daily_stamps,
                metrics={**RECORDED, "interval": "1D"},
                inputs={"input_tf": "1D", "script_tf": "1D"},
                entry=tv_entry, exit_=tv_exit,
            )
            finer = self._write_csv(
                d / "finer.csv", [ORIGIN + i * DAY for i in range(5)])
            with mock.patch.object(_FakeStrategy, "declares_bar_magnifier", True), \
                    mock.patch.dict(run_strategy.os.environ, {
                        run_strategy.MAGNIFIER_FEED_ENV: str(finer),
                        run_strategy.MAGNIFIER_FEED_SHA256_ENV: "",
                        run_strategy.REQUESTS_ROOT_ENV: "",
                    }):
                printed = _run_main(
                    d, feed, out, trades_by_call=[[_trade(tv_entry, tv_exit)]])
            self.assertEqual(len(_FakeStrategy.calls), 1)
            call = _FakeStrategy.calls[0]
            self.assertTrue(call.get("bar_magnifier"))
            self.assertIn("1D", call.get("native_security_feeds") or {})
            self.assertIn("  magnifier: declared:", printed)
            metadata = _metadata(call)
            self.assertEqual(list(metadata.items())[:2],
                             [(ORIGIN_KEY, ORIGIN), (SECURITY_KEY, ORIGIN)])
            self.assertIn(WARMUP_AT_ORIGIN, _origin_line(printed))

    def test_control_intraday_chart_only_magnifier(self) -> None:
        with tempfile.TemporaryDirectory() as tmp:
            d = Path(tmp)
            end = EXIT + MIN15
            feed, out = _probe(d, list(range(ORIGIN, end, MIN15)))
            finer = self._write_csv(d / "finer.csv", list(range(ORIGIN, end, 60_000)))
            with mock.patch.object(_FakeStrategy, "declares_bar_magnifier", True), \
                    mock.patch.dict(run_strategy.os.environ, {
                        run_strategy.MAGNIFIER_FEED_ENV: str(finer),
                    }, clear=True):
                printed = _run_main(d, feed, out)
            self.assertEqual(len(_FakeStrategy.calls), 1)
            call = _FakeStrategy.calls[0]
            self.assertTrue(call.get("bar_magnifier"))
            self.assertEqual(call["script_tf"], "15")
            self.assertEqual(call["bars_csv"], finer.resolve())
            self.assertFalse(call.get("native_security_feeds"))
            self.assertIsNone(call.get("aux_security_ohlcv_csv"))
            self.assertIsNone(call.get("probe_requests"))
            metadata = _metadata(call)
            self.assertEqual(list(metadata.items())[:1], [(ORIGIN_KEY, ORIGIN)])
            self.assertNotIn(SECURITY_KEY, metadata)
            self.assertIn("from the declared origin", _origin_line(printed))

    def test_request_warmup_by_chart_timeframe(self) -> None:
        steps = {"5": 5 * 60_000, "15": MIN15, "60": 4 * MIN15,
                 "D": DAY, "1D": DAY, "W": 7 * DAY}
        cases = (
            # Finer auxiliary feed on an intraday chart (unread: no TradingView row).
            ("15", "5", (), False),
            # Multiple native feeds on an intraday chart (unread: no TradingView row).
            ("15", None, ("60", "W"), False),
            ("1D", "5", (), True),
            ("D", None, ("60", "W"), True),
            ("15", "1D", (), True),
        )
        for chart_tf, aux_tf, native_tfs, derived in cases:
            with self.subTest(chart=chart_tf, auxiliary=aux_tf, native=native_tfs), \
                    tempfile.TemporaryDirectory() as tmp:
                d = Path(tmp)
                feeds = {
                    tf: self._write_csv(d / f"request_{tf}.csv", [ORIGIN, ORIGIN + steps[tf]])
                    for tf in ((aux_tf,) if aux_tf else native_tfs)
                }
                inputs = {"input_tf": chart_tf, "script_tf": chart_tf}
                if aux_tf:
                    inputs["aux_security_ohlcv_csv"] = feeds[aux_tf].name
                    inputs["aux_security_input_tf"] = aux_tf
                else:
                    inputs["native_security_feeds"] = {tf: feeds[tf].name for tf in native_tfs}
                bars = [ORIGIN + i * steps[chart_tf] for i in range(4)]
                entry, exit_ = bars[1:3]
                feed, out = _probe(d, bars, metrics={**RECORDED, "interval": chart_tf},
                                   inputs=inputs, entry=entry, exit_=exit_)
                _run_main(d, feed, out, trades_by_call=[[_trade(entry, exit_)]])
                self.assertEqual(len(_FakeStrategy.calls), 1)
                call = _FakeStrategy.calls[0]
                self.assertEqual(call["script_tf"], chart_tf)
                self.assertEqual(call.get("aux_security_ohlcv_csv"), feeds.get(aux_tf))
                self.assertEqual(call.get("aux_security_input_tf"), aux_tf)
                self.assertEqual(set(call.get("native_security_feeds") or {}), set(native_tfs))
                self.assertFalse(call["bar_magnifier"])
                self.assertIsNone(call.get("probe_requests"))
                metadata = _metadata(call)
                self.assertEqual(metadata.get(ORIGIN_KEY), ORIGIN)
                if derived:
                    self.assertNotIn(SECURITY_KEY, metadata)
                else:
                    self.assertEqual(metadata.get(SECURITY_KEY), ORIGIN)


if __name__ == "__main__":
    unittest.main()
