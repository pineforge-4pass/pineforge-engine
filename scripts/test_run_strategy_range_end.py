#!/usr/bin/env python3
"""The engine's measurement ends where TradingView's range ends.

The engine books a position still open after its FINAL bar as TradingView's
range-end close (open_at_end, at that bar's close). That final bar must be
TV's last bar, not the feed's: consider a synthetic BINANCE:ETHUSDT.P 15 feed
continuing beyond TradingView's range end T into a later session.
An Open row at T marks 2000.00, the final included bar's close.
Unbounded, the row would instead book at a later close of 2200.00:
a different bar 10% off the range-end mark, failing exit/pnl against
TV's Open row where it was previously simply absent.

The reference window bounds the run. A producer's exit cut belongs
to the comparison and is independent of the requested range.
The writer marks each range-end close "open" in the CSV's trailing ``Engine
range-end`` column. Not the tape's last trade row: a first cut did that
and the full-population gate failed hard.regression on
the session-breakout probe (110 -> 109 trades) — its last
closed trade ends mid-day, the feed was cut there, and the strategy
reads that day's daily close/EMA through a lookahead_on projection that sees
the day's FINAL value; the partial day flipped the trend filter and TV's
later entry never happened. The last row is a fallback when the reference
does not specify a range.

The same for every tape. The reference tape prints the range-end
position as an ordinary closed trade with an empty Signal (every 1D lane,
most 15m); the date-only tape prints the same row with Signal "Open" (227
of the 396 reference ETH tapes). Under v4 a marked tape was measured as the
baseline had measured it — unbounded, the marks withheld — because the
canonical grader paired the baseline's post-range closes with TV's Open
rows on entry time, and v2 (bound + emit) moved pnlP90 on the three
grid-bot probes by the cent rounding of TV's Net PnL summed into the
schedule aggregate across their open lots (round 3, 2026-09-02). The
grader now pairs the engine's marked rows with the tape's Open rows lot
for lot and keeps both out of every aggregate (verify_corpus.py
pair_range_end_marks, test_verify_corpus_open_mark.py), so the marker in
the CSV is what lets one regime serve both tapes. main() logs the bound,
its source, and how the tape spells its row.
"""

from __future__ import annotations

import contextlib
import csv
import io
import json
import os
import re
import subprocess
import sys
import tempfile
import unittest
from datetime import datetime, timezone
from pathlib import Path
from types import SimpleNamespace
from unittest import mock

import run_strategy
import symbol_calendar
from run_strategy import (
    ENGINE_RANGE_END_COLUMN,
    ENGINE_RANGE_END_OPEN,
    EXPECTED_PF_ABI,
    TradeC,
    _apply_range_end_regime,
    _load_bars,
    _load_tv_range_end,
    _load_tv_range_end_ms,
    _trim_ohlcv_csv,
    _tv_metrics_range_end,
    _tv_metrics_range_end_ms,
    _tv_tape_marks_open_rows,
    write_engine_trades_csv,
)

FIFTEEN_MIN = 15 * 60 * 1000
DAY = 24 * 60 * 60 * 1000


def _utc_ms(y: int, m: int, d: int, hh: int = 0, mm: int = 0) -> int:
    return int(datetime(y, m, d, hh, mm, tzinfo=timezone.utc).timestamp() * 1000)


# Each fixture tape has a requested start and end independent of its rows.
# The requested range, not the feed's tail, bounds a closed last trade.
RANGE_TO_MS = 1777593600000
assert RANGE_TO_MS == _utc_ms(2026, 5, 1)

# Recorded on TradingView (2026-12-15): "that bar belongs to the run as a whole".
# The chart feed extends past it.
FEED_START = _utc_ms(2026, 4, 29, 0, 0)
TV_LAST_BAR = RANGE_TO_MS
FEED_END = _utc_ms(2026, 5, 4, 15, 0)
# The range-bound fixture's last trade closes before the requested end.
LAST_EXIT = _utc_ms(2026, 4, 29, 18, 0)


def _write_eth_feed(path: Path, start: int = FEED_START) -> list[int]:
    stamps = list(range(start, FEED_END + 1, FIFTEEN_MIN))
    with path.open("w", encoding="utf-8") as f:
        f.write("timestamp,open,high,low,close,volume\n")
        for ts in stamps:
            close = 2261.44 if ts == TV_LAST_BAR else (2365.09 if ts == FEED_END else 2300.0)
            f.write(f"{ts},2300,2400,2200,{close},1\n")
    return stamps


def _write_tape(path: Path, rows: list[tuple[int, str, str, str, str]]) -> None:
    with path.open("w", encoding="utf-8-sig") as f:
        f.write("Trade number,Type,Date and time,Signal,Price USDT\n")
        for n, typ, when, signal, price in rows:
            f.write(f"{n},{typ},{when},{signal},{price}\n")


def _write_metrics(path: Path, metrics: dict) -> None:
    path.write_text(json.dumps(metrics, indent=2), encoding="utf-8")


# The date-only reference (ETH, AAPL 15, EURUSD): the range as dates.
BROWSER_METRICS = {
    "strategy": "waranyutrkm-asian-box-breakout-eda-tuned",
    "symbol": "BINANCE:ETHUSDT.P", "interval": "15",
    "from": "2025-04-01", "to": "2026-05-01",
    "appliedRange": "Apr 1, 2025 — May 1, 2026 DEEP",
    "deepBacktesting": True, "trades": 110,
}

# The recorded reference run (F, BTC, ES, NQ, XAU, NIFTY, AAPL 1D): the dates
# plus the exact window sent, and the range TV returned.
WS_METRICS_F_1D = {
    "validationEligible": True, "strategy": "orb-lite",
    "symbol": "NYSE:F", "interval": "1D",
    "from": "2025-04-01", "to": "2026-05-01",
    "deepBacktesting": True, "tapeChannel": "ws-report-v1",
    "rangeProvenance": {
        "schemaVersion": 1,
        "requestedRange": {"from": 1743465600000, "to": RANGE_TO_MS},
        "returnedRange": {"from": 1743514200000, "to": _utc_ms(2026, 4, 30, 13, 30)},
        "rangeProof": "covered",
    },
}

# Taipei-stamped (+8) tapes, as the campaign's verifier writes them.
TZ8 = {"tv_trades_csv_tz": "utc_plus_8"}

ASIAN_BOX_TAPE = [
    (109, "Exit long", "2026-04-27 05:15", "X", "2250.0"),
    (109, "Entry long", "2026-04-26 09:45", "L", "2240.0"),
    (110, "Exit long", "2026-04-30 02:00", "X", "2248.45"),   # 04-29 18:00 UTC
    (110, "Entry long", "2026-04-29 17:45", "L", "2342.15"),  # 04-29 09:45 UTC
]


class MetricsRangeEndTests(unittest.TestCase):
    """The range end is ``to`` at 00:00 UTC, whichever spelling carries it."""

    def test_ws_requested_range_to_is_the_bound(self) -> None:
        self.assertEqual(_tv_metrics_range_end_ms(WS_METRICS_F_1D), RANGE_TO_MS)

    def test_browser_to_date_is_utc_midnight(self) -> None:
        self.assertEqual(_tv_metrics_range_end_ms(BROWSER_METRICS), RANGE_TO_MS)

    def test_ws_integer_wins_over_the_date(self) -> None:
        m = json.loads(json.dumps(WS_METRICS_F_1D))
        m["to"] = "2026-04-15"
        self.assertEqual(_tv_metrics_range_end_ms(m), RANGE_TO_MS)

    def test_range_provenance_members_and_sources(self) -> None:
        requested = {"requestedRange": {"to": RANGE_TO_MS}}
        old_member = "wsProvenance"
        new_result = (RANGE_TO_MS, "metrics.json rangeProvenance.requestedRange.to")
        old_result = (RANGE_TO_MS, f"metrics.json {old_member}.requestedRange.to")
        cases = [
            ("new member", {"rangeProvenance": requested}, new_result),
            ("old member", {old_member: requested}, old_result),
            ("both members", {"rangeProvenance": requested,
                              old_member: {"requestedRange": {"to": LAST_EXIT}}}, new_result),
            ("neither member", {}, None),
            ("empty new dict", {"rangeProvenance": {}, old_member: requested}, None),
            ("invalid new range", {"rangeProvenance": {"requestedRange": None},
                                   old_member: requested}, None),
            ("neither member is a dict", {"rangeProvenance": [], old_member: "invalid"}, None),
        ]
        cases.extend(
            (f"new member {value!r}", {"rangeProvenance": value, old_member: requested}, old_result)
            for value in (None, False, True, 0, "", "invalid", [], [1])
        )
        with tempfile.TemporaryDirectory() as tmp:
            d = Path(tmp)
            _write_tape(d / "tv_trades.csv", ASIAN_BOX_TAPE)
            for name, metrics, expected in cases:
                with self.subTest(case=name):
                    self.assertEqual(_tv_metrics_range_end(metrics), expected)
                    self.assertEqual(_tv_metrics_range_end_ms(metrics),
                                     None if expected is None else expected[0])
                    if expected is not None:
                        _write_metrics(d / "metrics.json", metrics)
                        self.assertEqual(_load_tv_range_end(d, TZ8), expected)
                        kwargs: dict = {}
                        why = _apply_range_end_regime(d, TZ8, kwargs)
                        self.assertEqual(kwargs, {"ohlcv_end_ms": RANGE_TO_MS})
                        self.assertIn(f"({expected[1]})", why)

    def test_selected_range_dict_keeps_integer_and_date_rules(self) -> None:
        for value in (True, False, None, "1777593600000", 1777593600000.0):
            with self.subTest(value=value):
                metrics = {"rangeProvenance": {"requestedRange": {"to": value}},
                           "to": "2026-04-15"}
                self.assertEqual(_tv_metrics_range_end(metrics),
                                 (_utc_ms(2026, 4, 15), "metrics.json to"))
        for value in (0, -1):
            with self.subTest(value=value):
                self.assertEqual(
                    _tv_metrics_range_end({"rangeProvenance": {"requestedRange": {"to": value}}}),
                    (value, "metrics.json rangeProvenance.requestedRange.to"))

    def test_no_range(self) -> None:
        self.assertIsNone(_tv_metrics_range_end_ms({"symbol": "NYSE:F", "interval": "1D"}))
        self.assertIsNone(_tv_metrics_range_end_ms({"to": "May 1, 2026"}))
        self.assertIsNone(_tv_metrics_range_end_ms({"rangeProvenance": {"requestedRange": {"to": "x"}}}))
        self.assertIsNone(_tv_metrics_range_end_ms(None))  # type: ignore[arg-type]

    def test_rule_matches_every_lanes_returned_range(self) -> None:
        # TradingView's own returnedRange.to on the ws tapes (survey of the
        # reference lane directories, 2026-09-02) is the open of the last
        # bar at or before requestedRange.to = 05-01 00:00 UTC: the bar
        # OPENING at `to` is inside the range, the next one is not, and
        # `to` is UTC midnight even on CME's America/Chicago chart.
        returned_to = {
            "BINANCE:BTCUSDT 15": _utc_ms(2026, 5, 1, 0, 0),
            "CME_MINI:ES1! 15": _utc_ms(2026, 5, 1, 0, 0),
            "CME_MINI:NQ1! 15": _utc_ms(2026, 5, 1, 0, 0),
            "OANDA:XAUUSD 15": _utc_ms(2026, 5, 1, 0, 0),
            "NYSE:F 15": _utc_ms(2026, 4, 30, 19, 45),
            "NYSE:F 1D": _utc_ms(2026, 4, 30, 13, 30),
            "CME_MINI:ES1! 1D": _utc_ms(2026, 4, 30, 22, 0),
            "OANDA:XAUUSD 1D": _utc_ms(2026, 4, 30, 21, 0),
            "NSE:NIFTY 15": _utc_ms(2026, 4, 30, 9, 45),
            "NSE:NIFTY 1D": _utc_ms(2026, 4, 30, 3, 45),
        }
        for lane, last_bar in returned_to.items():
            with self.subTest(lane=lane):
                self.assertLessEqual(last_bar, RANGE_TO_MS)
        # A CME 15m bar after `to` (00:15 UTC) and the NYSE:F 05-01 session
        # bar (13:30 UTC, which exists on TV) are outside.
        self.assertGreater(_utc_ms(2026, 5, 1, 0, 15), RANGE_TO_MS)
        self.assertGreater(_utc_ms(2026, 5, 1, 13, 30), RANGE_TO_MS)


class CalendarProvenanceTests(unittest.TestCase):
    def test_range_provenance_members(self) -> None:
        new_range = {"from": _utc_ms(2025, 4, 1), "to": RANGE_TO_MS}
        old_range = {"from": _utc_ms(2025, 4, 2), "to": LAST_EXIT}
        new_provenance = {"symbol": "NYSE:F", "returnedRange": new_range}
        old_provenance = {"symbol": "NASDAQ:AAPL", "returnedRange": old_range}
        old_member = "wsProvenance"
        cases = [
            ("new member", {"rangeProvenance": new_provenance}, "NYSE:F", new_range),
            ("old member", {old_member: old_provenance}, "NASDAQ:AAPL", old_range),
            ("both members", {"rangeProvenance": new_provenance, old_member: old_provenance},
             "NYSE:F", new_range),
            ("neither member", {}, None, None),
            ("empty new dict", {"rangeProvenance": {}, old_member: old_provenance}, None, None),
            ("neither member is a dict", {"rangeProvenance": [], old_member: "invalid"}, None, None),
        ]
        cases.extend(
            (f"new member {value!r}", {"rangeProvenance": value, old_member: old_provenance},
             "NASDAQ:AAPL", old_range)
            for value in (None, False, True, 0, "", "invalid", [], [1])
        )
        with tempfile.TemporaryDirectory() as tmp:
            d = Path(tmp)
            (d / "strategy.pine").write_text('strategy("calendar")\n', encoding="utf-8")
            _write_tape(d / "tv_trades.csv", [
                (1, "Entry long", "2025-04-01 00:00",
                 "d|250401-0000|250401-0000~250402-0000", "10"),
            ])
            for name, metrics, expected_symbol, expected_range in cases:
                with self.subTest(case=name):
                    _write_metrics(d / "metrics.json",
                                   {"interval": "15", "tapeChannel": "ws-report-v1", **metrics})
                    doc = symbol_calendar.calendar_document(d)
                    self.assertEqual(doc["symbol"], expected_symbol)
                    self.assertEqual(doc["source"]["returnedRange"], expected_range)
                    self.assertEqual(doc["source"]["interval"], "15")
                    self.assertEqual(doc["source"]["channel"], "ws-report-v1")
                    self.assertEqual(doc["sessions"],
                                     [[_utc_ms(2025, 4, 1), _utc_ms(2025, 4, 2)]])


class CalendarExportTests(unittest.TestCase):
    def test_refused_calendar_leaves_destination_unchanged(self) -> None:
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            tape = root / "tape"
            tape.mkdir()
            (tape / "metrics.json").write_bytes(b'{"symbol":"NASDAQ:AAPL","interval":"15"}\n')
            (tape / "strategy.pine").write_bytes(b"// Calendar probe\n")
            csv_path = tape / "tv_trades.csv"
            out = root / "calendar.json"
            exporter = Path(__file__).resolve().with_name("symbol_calendar.py")
            command = [sys.executable, "-B", str(exporter), str(tape), str(out)]

            header = b"Signal\n"
            prefix = b"d|250101-0930|250101-0930~250101-1600|250102-0930~"
            csv_path.write_bytes(header + prefix + b"250102-1600\n")
            accepted = subprocess.run(command, capture_output=True, text=True)
            self.assertEqual(accepted.returncode, 0, accepted.stderr)
            self.assertEqual(accepted.stdout, "NASDAQ:AAPL: 2 session days\n")
            expected = (
                b'{"schema":"pineforge-symbol-calendar/v1","symbol":"NASDAQ:AAPL",'
                b'"source":{"tape":"tape","interval":"15","channel":null,"returnedRange":null,'
                b'"tvTradesSha256":"769d2daffb53b4af2ca05f899b349c80b31e7dfa9420c8cdec805d9de5e12646",'
                b'"pineSha256":"961312ab4d4a941c7ea3382b07732b654e3c987a003f65f36653db3e461fc871"},'
                b'"sessions":[[1735723800000,1735747200000],[1735810200000,1735833600000]]}'
                + os.linesep.encode("ascii")
            )
            self.assertEqual(out.read_bytes(), expected)

            for signal, error in (
                (prefix + b"250102-0930\n", "session day 1 is out of order"),
                (b"", "the calendar holds no session day"),
            ):
                csv_path.write_bytes(header + signal)
                for before in (expected, None):
                    with self.subTest(error=error, destination_exists=before is not None):
                        if before is None:
                            out.unlink(missing_ok=True)
                        else:
                            out.write_bytes(before)
                        refused = subprocess.run(command, capture_output=True, text=True)
                        self.assertNotEqual(refused.returncode, 0, refused.stdout)
                        self.assertIn(error, refused.stderr)
                        self.assertEqual(
                            out.read_bytes() if out.exists() else None, before, refused.stderr
                        )


class LoadTvRangeEndTests(unittest.TestCase):
    def test_closed_last_trade_bounds_at_the_range_end_not_the_tape(self) -> None:
        # A closed last exit can precede the range end by many bars;
        # the bound is still the range end.
        with tempfile.TemporaryDirectory() as tmp:
            d = Path(tmp)
            _write_tape(d / "tv_trades.csv", ASIAN_BOX_TAPE)
            _write_metrics(d / "metrics.json", BROWSER_METRICS)
            self.assertEqual(_load_tv_range_end_ms(d, TZ8), RANGE_TO_MS)
            self.assertNotEqual(_load_tv_range_end_ms(d, TZ8), LAST_EXIT)

    def test_open_position_row_sits_on_the_range_end(self) -> None:
        # Date-only reference: the Open row lies exactly on the range end.
        with tempfile.TemporaryDirectory() as tmp:
            d = Path(tmp)
            _write_tape(d / "tv_trades.csv", [
                (1, "Exit long", "2026-04-29 10:15", "X", "2310.5"),
                (1, "Entry long", "2026-04-28 09:00", "A", "2290.0"),
                (2, "Exit long", "2026-05-01 08:00", "Open", "2261.44"),
                (2, "Entry long", "2026-04-30 20:45", "B", "2280.0"),
            ])
            _write_metrics(d / "metrics.json", BROWSER_METRICS)
            self.assertEqual(_load_tv_range_end_ms(d, TZ8), TV_LAST_BAR)

    def test_ws_tape_bound_is_the_requested_to(self) -> None:
        # NYSE:F daily: the range-end row (no Signal) lies on the final
        # returned bar; requestedRange.to lies after it but before the
        # next session's open, keeping only the in-range bar.
        with tempfile.TemporaryDirectory() as tmp:
            d = Path(tmp)
            _write_tape(d / "tv_trades.csv", [
                (1, "Exit short", "2026-04-30 21:30", "", "12.08"),
                (1, "Entry short", "2026-03-16 21:30", "Short", "11.82"),
            ])
            _write_metrics(d / "metrics.json", WS_METRICS_F_1D)
            self.assertEqual(_load_tv_range_end_ms(d, TZ8), RANGE_TO_MS)

    def test_metrics_without_a_range_falls_back_to_the_tapes_last_row(self) -> None:
        with tempfile.TemporaryDirectory() as tmp:
            d = Path(tmp)
            _write_tape(d / "tv_trades.csv", ASIAN_BOX_TAPE)
            _write_metrics(d / "metrics.json", {"symbol": "BINANCE:ETHUSDT.P", "interval": "15"})
            self.assertEqual(_load_tv_range_end_ms(d, TZ8), LAST_EXIT)
            # An unreadable metrics.json falls back the same way.
            (d / "metrics.json").write_text("{not json", encoding="utf-8")
            self.assertEqual(_load_tv_range_end_ms(d, TZ8), LAST_EXIT)

    def test_no_metrics_falls_back_to_the_tapes_last_row(self) -> None:
        with tempfile.TemporaryDirectory() as tmp:
            d = Path(tmp)
            # Date-only tape ending on its Open row: the fallback is the range end.
            _write_tape(d / "tv_trades.csv", [
                (1, "Exit long", "2026-04-29 10:15", "X", "2310.5"),
                (1, "Entry long", "2026-04-28 09:00", "A", "2290.0"),
                (2, "Exit long", "2026-05-01 08:00", "Open", "2261.44"),
                (2, "Entry long", "2026-04-30 20:45", "B", "2280.0"),
            ])
            self.assertEqual(_load_tv_range_end_ms(d, TZ8), TV_LAST_BAR)
            # ws tape (orb-lite, UTC-stamped): the range-end row's bar.
            _write_tape(d / "tv_trades.csv", [
                (1, "Exit short", "2026-04-30 13:30", "", "12.08"),
                (1, "Entry short", "2026-03-16 13:30", "Short", "11.82"),
            ])
            self.assertEqual(_load_tv_range_end_ms(d, {"tv_trades_csv_tz": "utc"}),
                             _utc_ms(2026, 4, 30, 13, 30))

    def test_no_tape_or_no_rows(self) -> None:
        with tempfile.TemporaryDirectory() as tmp:
            d = Path(tmp)
            _write_metrics(d / "metrics.json", BROWSER_METRICS)
            self.assertIsNone(_load_tv_range_end_ms(d, {}))
            _write_tape(d / "tv_trades.csv", [])
            # A tape of no rows still has a range.
            self.assertEqual(_load_tv_range_end_ms(d, TZ8), RANGE_TO_MS)
            (d / "metrics.json").unlink()
            self.assertIsNone(_load_tv_range_end_ms(d, TZ8))

    def test_meta_names_the_tape_and_the_metrics(self) -> None:
        with tempfile.TemporaryDirectory() as tmp:
            d = Path(tmp)
            probe = d / "probe"
            probe.mkdir()
            # The verifier's inputs.json names the tape by absolute path;
            # metrics.json is read from beside it.
            _write_tape(probe / "tv_trades.csv", ASIAN_BOX_TAPE)
            _write_metrics(probe / "metrics.json", BROWSER_METRICS)
            meta = {"tv_trades_csv": str(probe / "tv_trades.csv"), **TZ8}
            self.assertEqual(_load_tv_range_end_ms(d, meta), RANGE_TO_MS)
            # An explicit tv_metrics_json (relative to the strategy dir) wins.
            _write_metrics(d / "other-metrics.json", {**BROWSER_METRICS, "to": "2026-04-30"})
            meta["tv_metrics_json"] = "other-metrics.json"
            self.assertEqual(_load_tv_range_end_ms(d, meta), _utc_ms(2026, 4, 30))


class HarnessAbiMirrorTests(unittest.TestCase):
    """The harness's ABI guard and its pf_trade_t mirror follow the header.

    verify-engine-local.py runs every probe through run_strategy.py, so a
    guard left at the previous ABI is a RuntimeError on every slug rather
    than a wrong number on one: the f-1d pre-check of the range-end
    change (2026-09-02) failed all 64 probes with ".so reports 3, harness
    expects 2" because only the docker / tutorial / benchmark mirrors had
    been bumped. Pin the constant to PF_ABI_VERSION as the header declares
    it, and the mirror's tail to the v3 field.
    """

    HEADER = Path(__file__).resolve().parents[1] / "include" / "pineforge" / "pineforge.h"

    def test_expected_abi_is_the_headers_macro(self) -> None:
        text = self.HEADER.read_text(encoding="utf-8")
        m = re.search(r"^#define PF_ABI_VERSION (\d+)\s*$", text, re.M)
        self.assertIsNotNone(m)
        assert m is not None
        self.assertEqual(EXPECTED_PF_ABI, int(m.group(1)))
        self.assertEqual(EXPECTED_PF_ABI, 9)

    def test_trade_mirror_ends_with_open_at_end(self) -> None:
        names = [name for name, _ in TradeC._fields_]
        self.assertEqual(names[-3:], ["entry_bar_index", "exit_bar_index", "open_at_end"])


class FeedBoundTests(unittest.TestCase):
    def test_closed_last_trade_keeps_the_final_htf_period(self) -> None:
        # A complete daily bar is available for the lookahead projection.
        # The recorded range includes its end bar; the last trade row would
        # cut the feed partway through the day.
        with tempfile.TemporaryDirectory() as tmp:
            d = Path(tmp)
            stamps = _write_eth_feed(d / "feed.csv")
            _write_tape(d / "tv_trades.csv", ASIAN_BOX_TAPE)
            _write_metrics(d / "metrics.json", BROWSER_METRICS)
            end = _load_tv_range_end_ms(d, TZ8)
            self.assertEqual(end, TV_LAST_BAR)
            kwargs: dict = {}
            _apply_range_end_regime(d, TZ8, kwargs)
            bars, n, sha = _load_bars(d / "feed.csv", ohlcv_end_ms=kwargs["ohlcv_end_ms"])
            self.assertEqual(bars[n - 1].timestamp, TV_LAST_BAR)
            self.assertAlmostEqual(bars[n - 1].close, 2261.44)
            self.assertEqual(n, stamps.index(TV_LAST_BAR) + 1)
            day_0429 = [i for i in range(n)
                        if FEED_START <= bars[i].timestamp < FEED_START + DAY]
            self.assertEqual(len(day_0429), 96)
            # Contrast: the tape-row bound truncates the day at 18:00 (73 bars).
            cut, n_cut, _ = _load_bars(d / "feed.csv", ohlcv_end_ms=LAST_EXIT)
            self.assertEqual(cut[n_cut - 1].timestamp, LAST_EXIT)
            self.assertEqual(n_cut, 73)
            # The source identity is the full feed either way.
            full, n_full, sha_full = _load_bars(d / "feed.csv")
            self.assertEqual(n_full, len(stamps))
            self.assertEqual(full[n_full - 1].timestamp, FEED_END)
            self.assertEqual(sha, sha_full)

    def test_open_position_is_marked_on_the_ranges_last_bar(self) -> None:
        # The date-only tape marks the open position at the close of the
        # bar that opens at its recorded end.
        with tempfile.TemporaryDirectory() as tmp:
            d = Path(tmp)
            _write_eth_feed(d / "feed.csv")
            _write_tape(d / "tv_trades.csv", [
                (1, "Exit long", "2026-05-01 08:00", "Open", "2261.44"),
                (1, "Entry long", "2026-04-30 22:15", "A", "2300.0"),
            ])
            _write_metrics(d / "metrics.json", BROWSER_METRICS)
            kwargs: dict = {}
            _apply_range_end_regime(d, TZ8, kwargs)
            bars, n, _ = _load_bars(d / "feed.csv", ohlcv_end_ms=kwargs["ohlcv_end_ms"])
            self.assertEqual(bars[n - 1].timestamp, TV_LAST_BAR)
            self.assertAlmostEqual(bars[n - 1].close, 2261.44)

    def test_daily_feed_keeps_the_bar_before_to_and_drops_the_one_after(self) -> None:
        # NYSE:F 1D: the 04-30 13:30 UTC bar (TV's returnedRange.to, where
        # orb-lite's range-end row sits @ 12.08) is inside; a 05-01 13:30
        # session bar is not.
        with tempfile.TemporaryDirectory() as tmp:
            d = Path(tmp)
            stamps = [_utc_ms(2026, 4, 28, 13, 30), _utc_ms(2026, 4, 29, 13, 30),
                      _utc_ms(2026, 4, 30, 13, 30), _utc_ms(2026, 5, 1, 13, 30)]
            with (d / "feed.csv").open("w", encoding="utf-8") as f:
                f.write("timestamp,open,high,low,close,volume\n")
                for ts, close in zip(stamps, (12.0, 12.1, 12.08, 12.3)):
                    f.write(f"{ts},12,12.5,11.5,{close},1\n")
            _write_tape(d / "tv_trades.csv", [
                (1, "Exit short", "2026-04-30 21:30", "", "12.08"),
                (1, "Entry short", "2026-03-16 21:30", "Short", "11.82"),
            ])
            _write_metrics(d / "metrics.json", WS_METRICS_F_1D)
            end = _load_tv_range_end_ms(d, TZ8)
            self.assertEqual(end, RANGE_TO_MS)
            bars, n, _ = _load_bars(d / "feed.csv", ohlcv_end_ms=end)
            self.assertEqual(n, 3)
            self.assertEqual(bars[n - 1].timestamp, _utc_ms(2026, 4, 30, 13, 30))
            self.assertAlmostEqual(bars[n - 1].close, 12.08)

    def test_docker_pretrim_applies_both_bounds(self) -> None:
        with tempfile.TemporaryDirectory() as tmp:
            d = Path(tmp)
            stamps = _write_eth_feed(d / "feed.csv")
            start = stamps[3]
            trimmed = _trim_ohlcv_csv(d / "feed.csv", start, TV_LAST_BAR)
            self.assertIsNotNone(trimmed)
            assert trimmed is not None
            try:
                kept, n, _ = _load_bars(trimmed)
                self.assertEqual(kept[0].timestamp, start)
                self.assertEqual(kept[n - 1].timestamp, TV_LAST_BAR)
                self.assertEqual(n, stamps.index(TV_LAST_BAR) - 3 + 1)
            finally:
                trimmed.unlink()
            end_only = _trim_ohlcv_csv(d / "feed.csv", None, TV_LAST_BAR)
            assert end_only is not None
            try:
                kept, n, _ = _load_bars(end_only)
                self.assertEqual(kept[0].timestamp, FEED_START)
                self.assertEqual(kept[n - 1].timestamp, TV_LAST_BAR)
            finally:
                end_only.unlink()
            # No bound: no copy is made, the feed is used as given.
            self.assertIsNone(_trim_ohlcv_csv(d / "feed.csv", None, None))


# --- the range-end row and the tape's marker --------------------------

# The grid-bot probes' shape (date-only reference): closed lots, then the lots
# still open at the range end, each marked "Open" on its exit row at
# the final bar's close; the original fixture values remain below.
BROWSER_OPEN_TAPE = [
    (3, "Exit long", "2026-05-01 08:00", "Open", "2261.44"),
    (3, "Entry long", "2026-04-30 20:45", "B", "2189.13"),
    (2, "Exit long", "2026-05-01 08:00", "Open", "2261.44"),
    (2, "Entry long", "2026-04-30 18:00", "B", "2200.0"),
    (1, "Exit long", "2026-04-29 10:15", "X", "2310.5"),
    (1, "Entry long", "2026-04-28 09:00", "A", "2290.0"),
]

# The same position on a reference tape: the exit row has no Signal.
WS_OPEN_TAPE = [
    (3, "Exit long", "2026-05-01 08:00", "", "2261.44"),
    (3, "Entry long", "2026-04-30 20:45", "B", "2189.13"),
    (2, "Exit long", "2026-05-01 08:00", "", "2261.44"),
    (2, "Entry long", "2026-04-30 18:00", "B", "2200.0"),
    (1, "Exit long", "2026-04-29 10:15", "X", "2310.5"),
    (1, "Entry long", "2026-04-28 09:00", "A", "2290.0"),
]

WS_METRICS_ETH = {**BROWSER_METRICS, "tapeChannel": "ws-report-v1",
                  "rangeProvenance": {"schemaVersion": 1,
                                   "requestedRange": {"from": 1743465600000, "to": RANGE_TO_MS},
                                   "returnedRange": {"from": 1743465600000, "to": RANGE_TO_MS},
                                   "rangeProof": "covered"}}


def _trade(entry_ms: int, exit_ms: int, entry: float, exit_: float, qty: float,
           *, open_at_end: bool) -> dict:
    pnl = (exit_ - entry) * qty
    return {
        "is_long": True, "entry_time": entry_ms, "exit_time": exit_ms,
        "entry_price": entry, "exit_price": exit_, "qty": qty,
        "pnl": pnl, "pnl_pct": pnl / (entry * qty) * 100.0,
        "max_runup": max(pnl, 0.0), "max_drawdown": 0.0, "commission": 0.0,
        "entry_bar_index": 0, "exit_bar_index": 1, "open_at_end": open_at_end,
    }


# The engine's trades for either tape: one closed trade, two lots still open
# after the final bar and booked as range-end closes on 05-01 00:00 UTC.
ENGINE_TRADES = [
    _trade(_utc_ms(2026, 4, 28, 1, 0), _utc_ms(2026, 4, 29, 2, 15), 2290.0, 2310.5, 0.1,
           open_at_end=False),
    _trade(_utc_ms(2026, 4, 30, 10, 0), TV_LAST_BAR, 2200.0, 2261.44, 0.0912,
           open_at_end=True),
    _trade(_utc_ms(2026, 4, 30, 12, 45), TV_LAST_BAR, 2189.13, 2261.44, 0.0912,
           open_at_end=True),
]


class _FakeStrategy:
    """Stands in for Strategy: records the run kwargs, returns ``trades``
    (ENGINE_TRADES unless _run_main was handed another list)."""
    calls: list[dict] = []
    declares_bar_magnifier = False
    trades: list[dict] = ENGINE_TRADES

    def __init__(self, so_path: Path) -> None:
        self.lib = None

    def run(self, bars_csv: Path, params=None, **kwargs) -> dict:
        _FakeStrategy.calls.append({"bars_csv": bars_csv, **kwargs})
        return {
            "trades": [dict(t) for t in _FakeStrategy.trades],
            "trace": [], "trace_names": [],
            "net_profit": sum(t["pnl"] for t in _FakeStrategy.trades),
            "input_bars_processed": 0,
        }


def _run_main(strategy_dir: Path, feed: Path, out: Path,
              trades: list[dict] | None = None, *,
              strategy: type = _FakeStrategy, args: tuple[str, ...] = ()) -> str:
    """Drive run_strategy.main() end to end with the engine stubbed out
    (``strategy`` in place of Strategy); returns everything it printed."""
    _FakeStrategy.calls.clear()
    _FakeStrategy.trades = ENGINE_TRADES if trades is None else trades
    argv = ["run_strategy.py", str(strategy_dir), "--ohlcv", str(feed), "-o", str(out), *args]
    buf = io.StringIO()
    with mock.patch.object(run_strategy, "ensure_derived", lambda: None), \
            mock.patch.object(run_strategy, "find_strategy_lib",
                              lambda d, so_name="strategy.so": d / so_name), \
            mock.patch.object(run_strategy, "Strategy", strategy), \
            mock.patch.object(run_strategy, "REFERENCE_OHLCV", feed), \
            mock.patch.object(sys, "argv", argv), \
            contextlib.redirect_stdout(buf):
        rc = run_strategy.main()
    assert rc == 0, buf.getvalue()
    return buf.getvalue()


def _csv_trades(path: Path) -> list[dict]:
    with path.open(encoding="utf-8") as f:
        return list(csv.DictReader(f))


class TapeMarksOpenRowsTests(unittest.TestCase):
    def test_browser_tape_with_open_rows(self) -> None:
        with tempfile.TemporaryDirectory() as tmp:
            d = Path(tmp)
            _write_tape(d / "tv_trades.csv", BROWSER_OPEN_TAPE)
            self.assertTrue(_tv_tape_marks_open_rows(d, TZ8))
            # Case and whitespace are not the marker.
            _write_tape(d / "tv_trades.csv", [
                (1, "Exit long", "2026-05-01 08:00", " OPEN ", "2261.44"),
                (1, "Entry long", "2026-04-30 20:45", "B", "2189.13"),
            ])
            self.assertTrue(_tv_tape_marks_open_rows(d, TZ8))

    def test_ws_tape_has_no_marker(self) -> None:
        with tempfile.TemporaryDirectory() as tmp:
            d = Path(tmp)
            _write_tape(d / "tv_trades.csv", WS_OPEN_TAPE)
            self.assertFalse(_tv_tape_marks_open_rows(d, TZ8))
            # A signal that merely CONTAINS the word is a comment, not the marker.
            _write_tape(d / "tv_trades.csv", [
                (1, "Exit long", "2026-05-01 08:00", "Open box", "2261.44"),
                (1, "Entry long", "2026-04-30 20:45", "B", "2189.13"),
            ])
            self.assertFalse(_tv_tape_marks_open_rows(d, TZ8))

    def test_no_tape_or_no_rows(self) -> None:
        with tempfile.TemporaryDirectory() as tmp:
            d = Path(tmp)
            self.assertFalse(_tv_tape_marks_open_rows(d, TZ8))
            _write_tape(d / "tv_trades.csv", [])
            self.assertFalse(_tv_tape_marks_open_rows(d, TZ8))

    def test_meta_names_the_tape(self) -> None:
        with tempfile.TemporaryDirectory() as tmp:
            d = Path(tmp)
            probe = d / "probe"
            probe.mkdir()
            _write_tape(probe / "tv_trades.csv", BROWSER_OPEN_TAPE)
            self.assertTrue(_tv_tape_marks_open_rows(
                d, {"tv_trades_csv": str(probe / "tv_trades.csv"), **TZ8}))
            self.assertFalse(_tv_tape_marks_open_rows(d, TZ8))


class RangeEndMarkerColumnTests(unittest.TestCase):
    """write_engine_trades_csv: the trailing ``Engine range-end`` column
    says "open" on the exit row of a range-end close and nothing anywhere
    else; every existing column keeps its place; the grader reads it."""

    def test_the_exit_row_of_a_range_end_close_is_marked(self) -> None:
        with tempfile.TemporaryDirectory() as tmp:
            out = Path(tmp) / "engine_trades.csv"
            write_engine_trades_csv(ENGINE_TRADES, out)
            with out.open(encoding="utf-8") as f:
                header = f.readline().rstrip("\r\n").split(",")
            self.assertEqual(header, [
                "Trade #", "Type", "Date and time", "Price", "Qty",
                "Net PnL", "Net PnL %",
                "Favorable excursion USD", "Adverse excursion USD",
                "Cumulative PnL", "Engine entry incarnation",
                ENGINE_RANGE_END_COLUMN,
            ])
            self.assertEqual(ENGINE_RANGE_END_COLUMN, "Engine range-end")
            self.assertEqual(ENGINE_RANGE_END_OPEN, "open")
            rows = _csv_trades(out)
            self.assertEqual(
                [(r["Trade #"], r["Type"], r[ENGINE_RANGE_END_COLUMN]) for r in rows],
                [("3", "Exit long", "open"), ("3", "Entry long", ""),
                 ("2", "Exit long", "open"), ("2", "Entry long", ""),
                 ("1", "Exit long", ""), ("1", "Entry long", "")])
            # Every row has every column, the marker last.
            with out.open(encoding="utf-8") as f:
                lines = f.read().splitlines()
            self.assertTrue(all(len(line.split(",")) == 12 for line in lines))
            self.assertTrue(lines[1].endswith(",open"))
            # A report dict without the flag (an older report) is a close.
            legacy = [{k: v for k, v in t.items() if k != "open_at_end"} for t in ENGINE_TRADES]
            write_engine_trades_csv(legacy, out)
            self.assertEqual({r[ENGINE_RANGE_END_COLUMN] for r in _csv_trades(out)}, {""})

    def test_the_grader_reads_the_marker(self) -> None:
        import verify_corpus
        self.assertEqual(verify_corpus.ENGINE_RANGE_END_COLUMN, ENGINE_RANGE_END_COLUMN)
        with tempfile.TemporaryDirectory() as tmp:
            out = Path(tmp) / "engine_trades.csv"
            write_engine_trades_csv(ENGINE_TRADES, out)
            pairs = verify_corpus.parse_trades(out, tz=timezone.utc)
            self.assertEqual([(t.trade_num, t.open_mark) for t in pairs],
                             [(1, False), (2, True), (3, True)])


class RangeEndRegimeTests(unittest.TestCase):
    """_apply_range_end_regime: the bound is TV's range end for every tape,
    the reason names its source and how the tape spells its row."""

    def _probe(self, d: Path, tape, metrics=None) -> None:
        _write_tape(d / "tv_trades.csv", tape)
        if metrics is not None:
            _write_metrics(d / "metrics.json", metrics)

    def test_marked_tape_is_bounded_like_any_other(self) -> None:
        with tempfile.TemporaryDirectory() as tmp:
            d = Path(tmp)
            self._probe(d, BROWSER_OPEN_TAPE, BROWSER_METRICS)
            kwargs: dict = {}
            why = _apply_range_end_regime(d, TZ8, kwargs)
            self.assertEqual(kwargs, {"ohlcv_end_ms": RANGE_TO_MS})
            self.assertIn("tape marks its open rows (Signal 'Open')", why)
            self.assertIn("range-end regime", why)
            self.assertIn("2026-05-01 00:00 UTC (metrics.json to)", why)
            self.assertIn("marked in the 'Engine range-end' column", why)
            self.assertNotIn("baseline", why)
            self.assertNotIn("unbounded", why)

    def test_unmarked_ws_tape_is_bounded_at_the_requested_to(self) -> None:
        with tempfile.TemporaryDirectory() as tmp:
            d = Path(tmp)
            self._probe(d, WS_OPEN_TAPE, WS_METRICS_ETH)
            kwargs: dict = {}
            why = _apply_range_end_regime(d, TZ8, kwargs)
            self.assertEqual(kwargs, {"ohlcv_end_ms": RANGE_TO_MS})
            self.assertIn("tape unmarked (channel-v1 shape)", why)
            self.assertIn("range-end regime", why)
            self.assertIn("2026-05-01 00:00 UTC", why)
            self.assertIn("rangeProvenance.requestedRange.to", why)
            self.assertIn("rows written", why)

    def test_unmarked_browser_metrics_tape_is_bounded_at_the_to_date(self) -> None:
        # A metrics.json without a range (dates only) beside a tape with no
        # Open rows: bounded at `to` as UTC midnight.
        with tempfile.TemporaryDirectory() as tmp:
            d = Path(tmp)
            self._probe(d, ASIAN_BOX_TAPE, BROWSER_METRICS)
            kwargs: dict = {}
            why = _apply_range_end_regime(d, TZ8, kwargs)
            self.assertEqual(kwargs, {"ohlcv_end_ms": RANGE_TO_MS})
            self.assertIn("(metrics.json to)", why)

    def test_tape_without_a_range_falls_back_to_its_last_row(self) -> None:
        with tempfile.TemporaryDirectory() as tmp:
            d = Path(tmp)
            self._probe(d, ASIAN_BOX_TAPE)
            kwargs: dict = {}
            why = _apply_range_end_regime(d, TZ8, kwargs)
            self.assertEqual(kwargs, {"ohlcv_end_ms": LAST_EXIT})
            self.assertIn("the tape's last row", why)
            # A marked tape without metrics.json: its last row IS the
            # range-end row.
            self._probe(d, BROWSER_OPEN_TAPE)
            kwargs = {}
            why = _apply_range_end_regime(d, TZ8, kwargs)
            self.assertEqual(kwargs, {"ohlcv_end_ms": TV_LAST_BAR})
            self.assertIn("tape marks its open rows", why)
            self.assertIn("the tape's last row", why)

    def test_the_probes_own_bound_is_kept(self) -> None:
        with tempfile.TemporaryDirectory() as tmp:
            d = Path(tmp)
            for tape in (WS_OPEN_TAPE, BROWSER_OPEN_TAPE):
                self._probe(d, tape, WS_METRICS_ETH)
                kwargs = {"ohlcv_end_ms": LAST_EXIT}
                why = _apply_range_end_regime(d, TZ8, kwargs)
                self.assertEqual(kwargs, {"ohlcv_end_ms": LAST_EXIT})
                self.assertIn("probe's own ohlcv_end_ms", why)
                self.assertIn("2026-04-29 18:00 UTC", why)
                self.assertIn("rows written", why)

    def test_no_range_and_no_rows_leaves_the_feed_as_given(self) -> None:
        with tempfile.TemporaryDirectory() as tmp:
            d = Path(tmp)
            self._probe(d, [])
            kwargs: dict = {}
            why = _apply_range_end_regime(d, TZ8, kwargs)
            self.assertEqual(kwargs, {})
            self.assertIn("feed unbounded", why)
            self.assertIn("rows written", why)

    def test_sources_are_named(self) -> None:
        self.assertEqual(_tv_metrics_range_end(WS_METRICS_ETH),
                         (RANGE_TO_MS, "metrics.json rangeProvenance.requestedRange.to"))
        self.assertEqual(_tv_metrics_range_end(BROWSER_METRICS),
                         (RANGE_TO_MS, "metrics.json to"))
        self.assertIsNone(_tv_metrics_range_end({"strategy": "x"}))
        with tempfile.TemporaryDirectory() as tmp:
            d = Path(tmp)
            _write_tape(d / "tv_trades.csv", ASIAN_BOX_TAPE)
            self.assertEqual(_load_tv_range_end(d, TZ8),
                             (LAST_EXIT, "the tape's last row (metrics.json carries no range)"))
            _write_tape(d / "tv_trades.csv", [])
            self.assertIsNone(_load_tv_range_end(d, TZ8))
            self.assertIsNone(_load_tv_range_end_ms(d, TZ8))


class RangeEndRowSymmetryTests(unittest.TestCase):
    """main(): every tape bounds the feed at the range end and writes the
    range-end rows marked; a header-only tape (no TV window) is measured
    as given with every row written; and one log line says where the
    bound came from and how the tape spells its row."""

    def _probe(self, d: Path, tape, metrics, *,
               start: int = ENGINE_TRADES[0]["entry_time"]) -> tuple[Path, Path]:
        # Include the first simulated entry in the chart used to test the end.
        _write_eth_feed(d / "feed.csv", start)
        _write_tape(d / "tv_trades.csv", tape)
        _write_metrics(d / "metrics.json", metrics)
        (d / "inputs.json").write_text(json.dumps(TZ8), encoding="utf-8")
        return d / "feed.csv", d / "engine_trades.csv"

    def _assert_rows_written_marked(self, rows: list[dict]) -> None:
        self.assertEqual([(r["Trade #"], r["Type"]) for r in rows],
                         [("3", "Exit long"), ("3", "Entry long"),
                          ("2", "Exit long"), ("2", "Entry long"),
                          ("1", "Exit long"), ("1", "Entry long")])
        # The range-end rows are ordinary exits on TV's last bar, marked.
        self.assertEqual(rows[0]["Date and time"], "2026-05-01 00:00")
        self.assertEqual(rows[0]["Price"], "2261.440000")
        self.assertEqual(rows[2]["Date and time"], "2026-05-01 00:00")
        self.assertEqual([r[ENGINE_RANGE_END_COLUMN] for r in rows],
                         ["open", "", "open", "", "", ""])
        self.assertEqual(rows[4]["Price"], "2310.500000")
        self.assertEqual(rows[4]["Net PnL"], f"{20.5 * 0.1:.6f}")

    def test_browser_tape_writes_the_rows_marked(self) -> None:
        with tempfile.TemporaryDirectory() as tmp:
            d = Path(tmp)
            feed, out = self._probe(d, BROWSER_OPEN_TAPE, BROWSER_METRICS)
            printed = _run_main(d, feed, out)
            self._assert_rows_written_marked(_csv_trades(out))
            self.assertIn("3 trades (2 range-end),", printed)
            # Bounded at TV's range end, the source named, the tape's
            # spelling named — once.
            self.assertEqual(_FakeStrategy.calls[0]["ohlcv_end_ms"], RANGE_TO_MS)
            self.assertEqual(printed.count("range-end: tape marks its open rows"), 1)
            self.assertIn("feed bounded at TV's range end 2026-05-01 00:00 UTC "
                          "(metrics.json to)", printed)
            self.assertNotIn("baseline", printed)

    def test_ws_tape_writes_the_rows_marked(self) -> None:
        with tempfile.TemporaryDirectory() as tmp:
            d = Path(tmp)
            feed, out = self._probe(d, WS_OPEN_TAPE, WS_METRICS_ETH)
            printed = _run_main(d, feed, out)
            self._assert_rows_written_marked(_csv_trades(out))
            self.assertIn("3 trades (2 range-end),", printed)
            self.assertEqual(_FakeStrategy.calls[0]["ohlcv_end_ms"], RANGE_TO_MS)
            self.assertEqual(printed.count("range-end: tape unmarked"), 1)
            self.assertIn("feed bounded at TV's range end 2026-05-01 00:00 UTC "
                          "(metrics.json rangeProvenance.requestedRange.to)", printed)

    def test_ws_tape_range_end_rows_carry_their_entry_incarnation(self) -> None:
        # CSV-writer pin (round-4b F3 companion, NOT the F3 pin itself):
        # given a populated entry_incarnation on an open_at_end trade row,
        # the writer carries it to the "Engine entry incarnation" column on
        # that row's Entry line exactly as it does for a closed row. This
        # harness stubs the engine (_FakeStrategy), so it never calls the C
        # ABI accessor strategy_closed_trade_entry_incarnation and passes on
        # the unpatched engine; the accessor fix — range-end rows indexing
        # the report's row space instead of trade_count() — is pinned in
        # tests/test_c_abi_setters.cpp and tests/test_range_end_close.cpp
        # (pin I), and reaches the CSV only through Strategy.run against a
        # built strategy.so (scripts/check_c_abi_runtime.py).
        with tempfile.TemporaryDirectory() as tmp:
            d = Path(tmp)
            feed, out = self._probe(d, WS_OPEN_TAPE, WS_METRICS_ETH)
            trades = [dict(t) for t in ENGINE_TRADES]
            for n, t in enumerate(trades, 1):
                t["entry_incarnation"] = 100 + n
            _run_main(d, feed, out, trades=trades)
            rows = _csv_trades(out)
            by_row = {(r["Trade #"], r["Type"]): r["Engine entry incarnation"]
                      for r in rows}
            self.assertEqual(by_row[("1", "Entry long")], "101")   # the closed trade
            self.assertEqual(by_row[("2", "Entry long")], "102")   # range-end rows
            self.assertEqual(by_row[("3", "Entry long")], "103")
            for n in ("1", "2", "3"):
                self.assertEqual(by_row[(n, "Exit long")], "")

    def test_both_tapes_get_the_same_csv(self) -> None:
        with tempfile.TemporaryDirectory() as tmp:
            d = Path(tmp)
            feed, out = self._probe(d, BROWSER_OPEN_TAPE, BROWSER_METRICS)
            _run_main(d, feed, out)
            marked = out.read_bytes()
            feed, out = self._probe(d, WS_OPEN_TAPE, WS_METRICS_ETH)
            _run_main(d, feed, out)
            self.assertEqual(out.read_bytes(), marked)

    def test_unmarked_tape_with_browser_metrics_is_bounded_at_the_to_date(self) -> None:
        # A tape with no Open rows beside a dates-only metrics.json (no
        # rangeProvenance): bounded at `to` as UTC midnight, the rows written.
        with tempfile.TemporaryDirectory() as tmp:
            d = Path(tmp)
            feed, out = self._probe(d, WS_OPEN_TAPE, BROWSER_METRICS)
            printed = _run_main(d, feed, out)
            self.assertEqual(_FakeStrategy.calls[0]["ohlcv_end_ms"], RANGE_TO_MS)
            self.assertIn("(metrics.json to)", printed)
            rows = _csv_trades(out)
            # Every engine trade entered inside the window is written, the
            # two range-end rows as ordinary exits on TV's last bar.
            self.assertEqual([r["Date and time"] for r in rows if r["Type"] == "Exit long"],
                             ["2026-05-01 00:00", "2026-05-01 00:00", "2026-04-29 02:15"])

    def test_recorded_chart_start_without_entries(self) -> None:
        with tempfile.TemporaryDirectory() as tmp:
            d = Path(tmp)
            first = _utc_ms(2026, 4, 30)
            feed, out = self._probe(d, [], {"rangeProvenance": {
                "requestedRange": {"from": first - FIFTEEN_MIN},
                "returnedRange": {"from": first},
            }})
            _run_main(d, feed, out, [])
            metadata = _FakeStrategy.calls[0].get("syminfo_metadata") or {}
            # List only entries inside the report window.
            self.assertEqual(metadata.get("series_origin_ms"), first)

    def test_tape_without_rows_is_unchanged(self) -> None:
        # Header only: no TV window, so no regime, no bound — the run
        # measures the feed it was given and writes every trade, the
        # range-end rows marked like any other run's.
        with tempfile.TemporaryDirectory() as tmp:
            d = Path(tmp)
            feed, out = self._probe(d, [], BROWSER_METRICS, start=FEED_START)
            printed = _run_main(d, feed, out)
            rows = _csv_trades(out)
            # The emit window falls back to the reference feed's span (the
            # feed here starts 04-29, so the 04-28 entry is outside it, as
            # before); both range-end rows are written as ordinary exits.
            self.assertEqual([(r["Trade #"], r["Type"], r["Date and time"], r[ENGINE_RANGE_END_COLUMN])
                              for r in rows],
                             [("2", "Exit long", "2026-05-01 00:00", "open"),
                              ("2", "Entry long", "2026-04-30 12:45", ""),
                              ("1", "Exit long", "2026-05-01 00:00", "open"),
                              ("1", "Entry long", "2026-04-30 10:00", "")])
            self.assertNotIn("range-end:", printed)
            self.assertIn("2 trades (3 raw) (2 range-end),", printed)
            self.assertIsNone(_FakeStrategy.calls[0].get("ohlcv_end_ms"))

    def test_a_flat_engine_counts_no_range_end_rows(self) -> None:
        with tempfile.TemporaryDirectory() as tmp:
            d = Path(tmp)
            feed, out = self._probe(d, BROWSER_OPEN_TAPE, BROWSER_METRICS)
            with mock.patch.object(run_strategy, "_filter_trades_to_window",
                                   return_value=[ENGINE_TRADES[0]]):
                printed = _run_main(d, feed, out)
            rows = _csv_trades(out)
            self.assertEqual(len(rows), 2)
            self.assertEqual({r[ENGINE_RANGE_END_COLUMN] for r in rows}, {""})
            self.assertNotIn("range-end)", printed)
            self.assertEqual(printed.count("range-end:"), 1)


# --- the chart range TradingView served ---------------------------------

# One trade on a reference tape. Its inputs.json may record the chart
# range TradingView served: from 12:00 UTC on the feed's first day through
# TV's last bar.
SERVED_FROM = _utc_ms(2026, 4, 29, 12, 0)
SERVED_TAPE = [
    (1, "Exit long", "2026-04-30 20:00", "X", "2310.5"),
    (1, "Entry long", "2026-04-30 18:00", "A", "2290.0"),  # 04-30 10:00 UTC
]


class ServedRangeCutTests(unittest.TestCase):
    """main() writes engine trades from the chart range's start through its
    last bar (inputs.json ``tv_served_range_ms``, the record the grader
    reads), or through the bar before the requested end when that end comes
    first, so the grader can count one TradingView never had. Without the
    record, the report window selects the entries written."""

    SERVED = {"tv_served_range_ms": {"from": SERVED_FROM, "to": TV_LAST_BAR}}

    def _reference(self, d: Path, inputs: dict) -> tuple[Path, Path]:
        _write_eth_feed(d / "feed.csv")
        _write_tape(d / "tv_trades.csv", SERVED_TAPE)
        _write_metrics(d / "metrics.json", WS_METRICS_ETH)
        (d / "inputs.json").write_text(json.dumps({**TZ8, **inputs}), encoding="utf-8")
        return d / "feed.csv", d / "engine_trades.csv"

    def test_engine_trades_inside_the_served_range_are_written(self) -> None:
        entries = [
            SERVED_FROM - FIFTEEN_MIN,     # one bar before the served range
            _utc_ms(2026, 4, 29, 18, 0),  # inside it, before TV's first entry
            _utc_ms(2026, 4, 30, 10, 0),  # TV's trade
            _utc_ms(2026, 4, 30, 16, 0),  # inside it, after TV's last entry
            TV_LAST_BAR + FIFTEEN_MIN,     # one bar after it
        ]
        trades = [_trade(t, t + 4 * FIFTEEN_MIN, 2290.0, 2310.5, 0.1, open_at_end=False)
                  for t in entries]
        for inputs, written in (
            (self.SERVED, ["2026-04-30 16:00", "2026-04-30 10:00", "2026-04-29 18:00"]),
            ({}, ["2026-04-30 10:00", "2026-04-29 18:00", "2026-04-29 11:45"]),
        ):
            with self.subTest(served=bool(inputs)), tempfile.TemporaryDirectory() as tmp:
                d = Path(tmp)
                feed, out = self._reference(d, inputs)
                printed = _run_main(d, feed, out, trades)
                self.assertEqual([r["Date and time"] for r in _csv_trades(out)
                                  if r["Type"] == "Entry long"], written)
                # The returned range starts before the feed in both runs.
                self.assertEqual([c["trade_start_time_ms"] for c in _FakeStrategy.calls],
                                 [FEED_START])
                if inputs:
                    self.assertIn("  served-range: entries written from 2026-04-29 12:00 UTC "
                                  "to 2026-05-01 00:00 UTC", printed)
                else:
                    self.assertNotIn("served-range:", printed)

    def _written_entries(self, served_to: int, entries: list[int]) -> list[str]:
        trades = [_trade(t, t + FIFTEEN_MIN, 2290.0, 2310.5, 0.1, open_at_end=False)
                  for t in entries]
        with tempfile.TemporaryDirectory() as tmp:
            d = Path(tmp)
            served = {"tv_served_range_ms": {"from": SERVED_FROM, "to": served_to}}
            feed, out = self._reference(d, served)
            _run_main(d, feed, out, trades)
            return [r["Date and time"] for r in _csv_trades(out) if r["Type"] == "Entry long"]

    # Harness guard, no TradingView side: main()'s cut from the served-range record drops
    # an entry on the served end (fake strategy, invented tape).
    def test_engine_entry_at_served_end_is_not_written(self) -> None:
        with mock.patch.dict(WS_METRICS_ETH["rangeProvenance"], {"openTradeNumbers": []}):
            self.assertEqual(
                self._written_entries(TV_LAST_BAR, [TV_LAST_BAR - FIFTEEN_MIN, TV_LAST_BAR]),
                ["2026-04-30 23:45"])

    # Harness guard, no TradingView side: a served end before the requested end bounds
    # the cut and the feed (fake strategy, invented tape).
    def test_engine_entry_at_served_end_before_requested_end_is_not_written(self) -> None:
        # The served range ends an hour before TV's range end, which bounds the feed.
        served_to = TV_LAST_BAR - 4 * FIFTEEN_MIN
        entries = [served_to - FIFTEEN_MIN, served_to, served_to + FIFTEEN_MIN]
        with mock.patch.dict(WS_METRICS_ETH["rangeProvenance"], {"openTradeNumbers": []}):
            self.assertEqual(self._written_entries(served_to, entries),
                             ["2026-04-30 22:45"])
        self.assertEqual(_FakeStrategy.calls[0]["ohlcv_end_ms"], TV_LAST_BAR - 1)

    def test_engine_entry_at_requested_end_before_served_end_is_not_written(self) -> None:
        # The served range ends an hour after TV's range end: that end edge bounds the cut.
        entries = [TV_LAST_BAR - FIFTEEN_MIN, TV_LAST_BAR]
        self.assertEqual(self._written_entries(TV_LAST_BAR + 4 * FIFTEEN_MIN, entries),
                         ["2026-04-30 23:45"])
        self.assertEqual(_FakeStrategy.calls[0]["ohlcv_end_ms"], TV_LAST_BAR)

    def test_a_malformed_served_range_is_refused(self) -> None:
        with tempfile.TemporaryDirectory() as tmp:
            d = Path(tmp)
            feed, out = self._reference(
                d, {"tv_served_range_ms": {"from": TV_LAST_BAR, "to": SERVED_FROM}})
            with self.assertRaises(SystemExit) as refused:
                _run_main(d, feed, out, [])
            self.assertIn("tv_served_range_ms", str(refused.exception.code))
            self.assertEqual(_FakeStrategy.calls, [])
            self.assertFalse(out.exists())


class RequestedRangeCutTests(unittest.TestCase):
    START = _utc_ms(2010, 1, 1)
    STEP = FIFTEEN_MIN
    END = START + 4 * STEP

    def _check_recorded_start(self, served: int, first: int, listed: int,
                              gap: int = STEP) -> None:
        # Both fills belong in the CSV, including the one before the request.
        stamps = [first, first + self.STEP, listed - gap, listed, listed + self.STEP]
        with tempfile.TemporaryDirectory() as tmp:
            d = Path(tmp)
            feed = d / "feed.csv"
            feed.write_text("timestamp\n" + "".join(f"{t}\n" for t in stamps), encoding="ascii")
            _write_tape(d / "tv_trades.csv", [
                (1, "Entry long", run_strategy._fmt_time_utc(listed), "", "")])
            (d / "inputs.json").write_text(json.dumps({
                "tv_trades_csv_tz": "utc",
                "tv_served_range_ms": {"from": served, "to": stamps[-1]},
            }), encoding="ascii")
            _write_metrics(d / "metrics.json", {"rangeProvenance": {
                "returnedRange": {"from": first, "to": stamps[-1]},
                "requestedRange": {"from": self.START, "to": stamps[-1]},
            }})
            trades = [{"entry_time": t, "pnl": 0} for t in (stamps[1], listed)]
            with mock.patch.object(run_strategy, "write_engine_trades_csv") as write:
                _run_main(d, feed, d / "out.csv", trades)
            self.assertEqual([c["trade_start_time_ms"] for c in _FakeStrategy.calls], [first])
            write.assert_called_once_with(trades, d / "out.csv")

    def test_short_history_starts_months_before_the_first_listed_entry(self) -> None:
        self._check_recorded_start(_utc_ms(2009, 1, 2), _utc_ms(2009, 5, 4, 9, 30),
                                   _utc_ms(2010, 1, 4, 11, 45))

    def test_late_session_start_keeps_the_run_across_the_opening_gap(self) -> None:
        self._check_recorded_start(_utc_ms(2009, 3, 2), _utc_ms(2009, 7, 6, 21),
                                   _utc_ms(2010, 1, 4, 21), gap=18 * 60 * 60 * 1000)

    def test_full_day_before_the_list_stays_in_the_run(self) -> None:
        self._check_recorded_start(self.START - DAY, self.START - DAY,
                                   self.START + 3 * self.STEP)

    def _reference(self, d: Path, metrics: dict, *, step: int = FIFTEEN_MIN,
                   start: int = START, end: int = END) -> tuple[Path, Path]:
        feed = d / "feed.csv"
        feed.write_text("timestamp,open,high,low,close,volume\n" + "".join(
            f"{t},100,120,90,{110 if t == end else 100},1\n"
            for t in range(start, end + 2 * step, step)),
            encoding="utf-8")
        _write_tape(d / "tv_trades.csv", [
            (1, "Entry long", "2010-01-01 00:00", "", "100")])
        (d / "inputs.json").write_text(json.dumps({
            "tv_trades_csv_tz": "utc", "ohlcv_csv": feed.name,
            "tv_served_range_ms": {"from": start, "to": end},
        }), encoding="utf-8")
        if metrics:
            _write_metrics(d / "metrics.json", metrics)
        return feed, d / "engine_trades.csv"

    @staticmethod
    def _entries(out: Path) -> list[str]:
        return [r["Date and time"] for r in _csv_trades(out) if r["Type"] == "Entry long"]

    def _last_bar_trade(self, entry: int, exit_at: str | None) -> None:
        class LastBarStrategy(_FakeStrategy):
            def run(self, bars_csv, **kwargs):
                bars, count, _ = _load_bars(bars_csv, ohlcv_end_ms=kwargs["ohlcv_end_ms"])
                last = bars[count - 1]
                price = getattr(last, exit_at or "close")
                trade = _trade(entry, last.timestamp, 100, price, 1, open_at_end=exit_at is None)
                trade.update(entry_id="start", exit_id="finish" if exit_at else "",
                             exit_comment="", close_cause=1 if exit_at else 6)
                _FakeStrategy.trades = [trade]
                return super().run(bars_csv, **kwargs)

        with tempfile.TemporaryDirectory() as tmp:
            d = Path(tmp)
            feed, out = self._reference(d, {"rangeProvenance": {
                "requestedRange": {"from": self.START, "to": self.END}}})
            reasons = d / "reasons.csv"
            with mock.patch.dict(os.environ, {run_strategy.REPORT_SINK_ENV: "0"}):
                _run_main(d, feed, out, strategy=LastBarStrategy,
                          args=("--trade-reasons-csv", str(reasons)))
            exit_row, entry_row = _csv_trades(out)
            self.assertEqual(entry_row["Date and time"], run_strategy._fmt_time_utc(entry))
            self.assertEqual((exit_row["Type"], exit_row["Date and time"]),
                             ("Exit long", "2010-01-01 01:00"))
            self.assertEqual(float(exit_row["Price"]),
                             {None: 110, "open": 100, "high": 120, "close": 110}[exit_at])
            self.assertEqual(exit_row[ENGINE_RANGE_END_COLUMN], "" if exit_at else "open")
            self.assertEqual([r["exit_id"] for r in _csv_trades(reasons)],
                             ["finish" if exit_at else ""])

    # Recorded on TradingView (2026-12-15): "one open row per lot".
    def test_open_across_last_bar(self) -> None:
        self._last_bar_trade(self.START, None)

    # Recorded on TradingView (2026-12-15): "a normal closed row".
    def test_exit_on_last_bar(self) -> None:
        for price in ("open", "high", "close"):
            with self.subTest(price=price):
                self._last_bar_trade(self.START, price)

    # Recorded on TradingView (2026-12-15): "entry exactly at `to`, still open".
    def test_open_from_last_bar(self) -> None:
        self._last_bar_trade(self.END, None)

    # Recorded on TradingView (2026-12-15): "entry and exit both at `to`".
    def test_entry_and_exit_on_last_bar(self) -> None:
        self._last_bar_trade(self.END, "high")

    # Grading applies the requested start after the full list is written.
    def test_daily_trading_before_the_requested_list_stays_in_one_run(self) -> None:
        early = _utc_ms(2008, 1, 1)
        end = self.START + 3 * DAY
        metrics = {"wsProvenance": {"requestedRange": {"from": self.START, "to": end + DAY}}}
        entries = [early, self.START - DAY, self.START, self.START + DAY, self.START + 2 * DAY]
        trades = [_trade(t, t + DAY, 100, 110, 1, open_at_end=False) for t in entries]
        with tempfile.TemporaryDirectory() as tmp:
            d = Path(tmp)
            feed, out = self._reference(d, metrics, step=DAY, start=early, end=end)
            trace = d / "trace.json"
            printed = _run_main(d, feed, out, trades,
                                args=("--allow-trading-before-window", "--trace-json", str(trace)))
            self.assertEqual(self._entries(out), [
                "2010-01-03 00:00", "2010-01-02 00:00", "2010-01-01 00:00",
                "2009-12-31 00:00", "2008-01-01 00:00"])
            self.assertEqual(len(_FakeStrategy.calls), 1)
            self.assertIsNone(_FakeStrategy.calls[0]["trade_start_time_ms"])
            self.assertIn("5 trades, net_profit=50.00", printed)
            self.assertEqual(printed.count("  requested-range:"), 1)
            self.assertIn("grader omits entries before 2010-01-01 00:00 UTC", printed)
            facts = json.loads(trace.read_text(encoding="utf-8"))
            self.assertEqual((facts["report_start_ms"], facts["cut_ms"]), (early, self.START))
            self.assertEqual([(r["Trade #"], r["Cumulative PnL"]) for r in _csv_trades(out)
                              if r["Type"] == "Entry long"],
                             [("5", "50.000000"), ("4", "40.000000"), ("3", "30.000000"),
                              ("2", "20.000000"), ("1", "10.000000")])

    # The trading gate can open before the first reference entry.
    def test_intraday_list_keeps_the_served_gate(self) -> None:
        early = self.START - 2 * self.STEP
        metrics = {"range": {"requested": {"from": self.START, "to": self.END + self.STEP}}}
        trades = [
            dict(_trade(t, self.END, 100, 110, 1, open_at_end=True),
                 entry_id=str(n), exit_id="", exit_comment="", close_cause="")
            for n, t in enumerate((early, early + self.STEP, self.START, self.END))
        ]
        with tempfile.TemporaryDirectory() as tmp:
            d = Path(tmp)
            feed, out = self._reference(d, metrics, start=early)
            reasons = d / "reasons.csv"
            with mock.patch.dict(os.environ, {run_strategy.REPORT_SINK_ENV: "0"}):
                printed = _run_main(d, feed, out, trades,
                                    args=("--trade-reasons-csv", str(reasons)))
            self.assertEqual([c["trade_start_time_ms"]
                              for c in _FakeStrategy.calls], [early])
            self.assertEqual(self._entries(out), ["2010-01-01 01:00", "2010-01-01 00:00",
                                                  "2009-12-31 23:45", "2009-12-31 23:30"])
            self.assertEqual([r["Trade #"] for r in _csv_trades(out)],
                             ["4", "4", "3", "3", "2", "2", "1", "1"])
            self.assertEqual([(r["Trade #"], r["entry_id"]) for r in _csv_trades(reasons)],
                             [("1", "0"), ("2", "1"), ("3", "2"), ("4", "3")])
            self.assertIn("4 trades (4 range-end)", printed)

    # Input precedence: an earlier asked start cannot extend the served list.
    def test_request_before_first_bar_keeps_the_served_list(self) -> None:
        entries = [self.START - self.STEP, self.START, self.END]
        trades = [_trade(t, t, 100, 100, 1, open_at_end=False) for t in entries]
        with tempfile.TemporaryDirectory() as tmp:
            d = Path(tmp)
            feed, out = self._reference(d, {})
            trace = d / "trace.json"
            printed = _run_main(d, feed, out, trades, args=("--trace-json", str(trace)))
            self.assertNotIn("requested-range:", printed)
            self.assertIsNone(json.loads(trace.read_text(encoding="utf-8"))["cut_ms"])
            expected = d / "expected.csv"
            run_strategy.write_engine_trades_csv(trades[1:3], expected)
            self.assertEqual(out.read_bytes(), expected.read_bytes())
            for asked_end in (self.END, self.END + self.STEP):
                with self.subTest(asked_end=asked_end):
                    metrics = {"rangeProvenance": {"requestedRange": {
                        "from": self.START - self.STEP, "to": asked_end}}}
                    feed, out = self._reference(d, metrics)
                    printed = _run_main(d, feed, out, trades)
                    self.assertEqual(self._entries(out), [run_strategy._fmt_time_utc(t)
                                     for t in reversed(entries[1:])])
                    self.assertIn("  requested-range:", printed)
                    self.assertIn(f"cut_ms={self.START - self.STEP}", printed)

    def test_unmarked_requested_end_keeps_equal_exits(self) -> None:
        end = self.END
        metrics = {"rangeProvenance": {"requestedRange": {"from": self.START, "to": end}}}
        early = self.START - self.STEP
        trades = [_trade(t, self.END, 100, 110, 1, open_at_end=False)
                  for t in (early, self.START, end)]
        with tempfile.TemporaryDirectory() as tmp:
            d = Path(tmp)
            feed, out = self._reference(d, metrics, start=early)
            _run_main(d, feed, out, trades)
            self.assertEqual(self._entries(out), ["2010-01-01 01:00", "2010-01-01 00:00",
                                                  "2009-12-31 23:45"])
            call = _FakeStrategy.calls[0]
            self.assertEqual(call["ohlcv_end_ms"], end)
            self.assertEqual(call["request_feed_before_ms"], self.END + self.STEP)

    # Streamed and retained trades both include the early fills.
    def test_sink_and_plain_rows_keep_both_bounds(self) -> None:
        class SinkStrategy(_FakeStrategy):
            def run(self, *args, **kwargs):
                report = super().run(*args, **kwargs)
                rows = report["trades"]
                sink = SimpleNamespace(counts={"T": len(rows)}, records=lambda tag: iter(rows))
                report["trades"] = run_strategy._SinkRows(sink, "T", dict)
                return report

        early = self.START - self.STEP
        metrics = {"from": "2010-01-01", "to": "2010-01-02"}
        trades = [_trade(t, t, 100, 105, 1, open_at_end=False)
                  for t in (early, early, self.START, self.END, self.START + DAY)]
        with tempfile.TemporaryDirectory() as tmp:
            d = Path(tmp)
            feed, out = self._reference(d, metrics, start=early)
            _run_main(d, feed, out, trades)
            sink_out = d / "sink.csv"
            _run_main(d, feed, sink_out, trades, strategy=SinkStrategy)
            self.assertEqual(sink_out.read_bytes(), out.read_bytes())
            self.assertEqual(self._entries(sink_out), ["2010-01-01 01:00", "2010-01-01 00:00",
                                                       "2009-12-31 23:45", "2009-12-31 23:45"])
            self.assertEqual([(r["Trade #"], r["Cumulative PnL"]) for r in _csv_trades(sink_out)
                              if r["Type"] == "Entry long"],
                             [("4", "20.000000"), ("3", "15.000000"),
                              ("2", "10.000000"), ("1", "5.000000")])

    # Input validation must precede coverage and output creation.
    def test_invalid_served_bounds_refuse_before_staging(self) -> None:
        for span in (None, {"from": True, "to": self.END}, {"from": self.START},
                     {"from": self.END, "to": self.START},
                     {"from": self.START, "to": 1.5}):
            with self.subTest(span=span), tempfile.TemporaryDirectory() as tmp:
                d = Path(tmp)
                feed, _ = self._reference(d, {})
                (d / "inputs.json").write_text(json.dumps({
                    "tv_served_range_ms": span, "tv_history_tick_reference": {}}))
                out = d / "results" / "engine_trades.csv"
                with self.assertRaisesRegex(SystemExit, "tv_served_range_ms"):
                    _run_main(d, feed, out, [])
                self.assertEqual(_FakeStrategy.calls, [])
                self.assertFalse(out.parent.exists())

# --- the request feeds of a run that records the served range -----------

MINUTE = 60 * 1000
FIVE_SECONDS = 5 * 1000
# The feed loader reads with NumPy when it imports and with the csv module
# otherwise: "default" leaves the import as the host has it, "csv" blocks it.
READERS = ("default", "csv")


def _write_request_feed(path: Path, stamps: list[int]) -> None:
    with path.open("w", encoding="utf-8") as f:
        f.write("timestamp,open,high,low,close,volume\n")
        for ts in stamps:
            f.write(f"{ts},2300,2310,2290,2305,1\n")


class _FeedRecordingLibrary:
    """A strategy library for the real Strategy.run: accepts every feed and
    records the timestamps each request.security feed setter (``requests``)
    and the chart run (``chart``) receive; ``report`` is the run's report."""

    def __init__(self) -> None:
        self.requests: dict[str, list[int]] = {}
        self.chart: list[int] = []
        self.report: dict = {}

    @staticmethod
    def _stamps(bars, count: int) -> list[int]:
        return [int(bars[i].timestamp) for i in range(count)]

    def strategy_create(self, _params):
        return 7

    def strategy_set_aux_security_feed(self, _state, bars, count, _input_tf):
        self.requests["aux"] = self._stamps(bars, count)
        return 0

    def strategy_set_aux_security_finer_feed(self, _state, bars, count, _input_tf):
        self.requests["finer"] = self._stamps(bars, count)
        return 0

    def strategy_set_native_security_feed(self, _state, timeframe, bars, count):
        self.requests[f"native {timeframe.decode()}"] = self._stamps(bars, count)
        return 0

    def run_backtest_full(self, _state, bars, count, *_rest):
        self.chart = self._stamps(bars, count)

    def report_free(self, _report):
        pass

    def strategy_free(self, _state):
        pass


class _FeedRecordingStrategy(run_strategy.Strategy):
    """Strategy with its own run() on a _FeedRecordingLibrary, for a script
    that declares no Pine input; ``libraries`` collects one per instance."""
    libraries: list[_FeedRecordingLibrary] = []

    def __init__(self, so_path: Path) -> None:
        self.lib = _FeedRecordingLibrary()
        _FeedRecordingStrategy.libraries.append(self.lib)

    def corpus_inputs(self, params, state=None) -> dict[str, str]:
        return {}

    def run(self, *args, **kwargs) -> dict:
        self.lib.report = super().run(*args, **kwargs)
        return self.lib.report


class ServedRangeRequestFeedTests(unittest.TestCase):
    """Drive main() through Strategy.run to the feed setters under both readers.

    Request history before ``from`` also reaches the engine."""

    SERVED = {"tv_served_range_ms": {"from": SERVED_FROM, "to": TV_LAST_BAR}}
    AUX = {"aux_security_ohlcv_csv": "aux.csv", "aux_security_input_tf": "1"}
    FINER = {"aux_security_finer_ohlcv_csv": "finer.csv",
             "aux_security_finer_input_tf": "5S"}
    NATIVE = {"native_security_feeds": {"D": "daily.csv"}}

    def _run(self, feeds: dict[str, list[int]], inputs: dict,
             reader: str, *, chart_interval: int = FIFTEEN_MIN) -> _FeedRecordingLibrary:
        _FeedRecordingStrategy.libraries.clear()
        with tempfile.TemporaryDirectory() as tmp, contextlib.ExitStack() as stack:
            d = Path(tmp)
            to = inputs.get("tv_served_range_ms", {}).get("to", TV_LAST_BAR)
            _write_request_feed(d / "feed.csv", [to - chart_interval, to, to + chart_interval])
            entry = datetime.fromtimestamp((to - chart_interval) / 1000, tz=timezone.utc)
            _write_tape(d / "tv_trades.csv", [
                (1, "Entry long", entry.strftime("%Y-%m-%d %H:%M"), "", "2300")])
            _write_metrics(d / "metrics.json", {"rangeProvenance": {"requestedRange": {"to": to}}})
            for name, stamps in feeds.items():
                _write_request_feed(d / name, stamps)
            (d / "inputs.json").write_text(json.dumps({"tv_trades_csv_tz": "utc", **inputs}),
                                           encoding="utf-8")
            if reader == "csv":
                stack.enter_context(mock.patch.dict(sys.modules, {"numpy": None}))
            _run_main(d, d / "feed.csv", d / "engine_trades.csv",
                      strategy=_FeedRecordingStrategy)
        self.assertEqual(len(_FeedRecordingStrategy.libraries), 1)
        return _FeedRecordingStrategy.libraries[0]

    def test_hourly_requests_on_last_daily_chart_bar(self) -> None:
        to, hour = 3 * DAY, 60 * MINUTE
        stamps = [to - 2 * hour, to - hour, to, to + hour, to + DAY]
        inputs = {**self.AUX, "aux_security_input_tf": "60", "script_tf": "1D",
                  "tv_served_range_ms": {"from": to - DAY, "to": to}}
        for reader in READERS:
            with self.subTest(reader=reader):
                library = self._run({"aux.csv": stamps}, inputs, reader, chart_interval=DAY)
                self.assertEqual(library.chart, [to - DAY, to])
                self.assertEqual(library.requests, {"aux": stamps[:4]})

    def test_finer_feed_starts_on_last_15m_chart_bar(self) -> None:
        to = 3 * DAY
        last_bar = to - FIFTEEN_MIN
        aux = [last_bar - 2 * MINUTE, last_bar - MINUTE]
        finer = [last_bar, last_bar + FIVE_SECONDS, to - FIVE_SECONDS]
        inputs = {**self.AUX, **self.FINER,
                  "tv_served_range_ms": {"from": to - FIFTEEN_MIN, "to": to}}
        for reader in READERS:
            with self.subTest(reader=reader):
                library = self._run({"aux.csv": aux, "finer.csv": finer}, inputs, reader)
                self.assertEqual(library.requests, {"aux": aux, "finer": finer})

    def test_request_feeds_end_at_to(self) -> None:
        to = TV_LAST_BAR
        served = {"aux": [SERVED_FROM, to - MINUTE],
                  "finer": [SERVED_FROM, to - FIVE_SECONDS],
                  "native D": [to - DAY]}
        later = {"aux": [to, to + MINUTE, to + 14 * MINUTE, to + FIFTEEN_MIN, to + 3 * DAY],
                 "finer": [to, to + FIVE_SECONDS, to + FIFTEEN_MIN],
                 "native D": [to, to + DAY, to + 3 * DAY]}
        files = {"aux": "aux.csv", "finer": "finer.csv", "native D": "daily.csv"}
        feeds = {files[kind]: served[kind] + later[kind] for kind in files}
        inputs = {**self.SERVED, **self.AUX, **self.FINER, **self.NATIVE}
        with tempfile.TemporaryDirectory() as tmp:
            metrics = Path(tmp) / "metrics.json"
            _write_metrics(metrics, {"rangeProvenance": {
                "requestedRange": {"to": to}, "openTradeNumbers": [],
            }})
            inputs["tv_metrics_json"] = str(metrics)
            for reader in READERS:
                with self.subTest(reader=reader):
                    self.assertEqual(self._run(feeds, inputs, reader).requests, served)

    def test_request_rows_before_the_served_start_still_reach_the_engine(self) -> None:
        to = TV_LAST_BAR
        history = [SERVED_FROM - DAY, SERVED_FROM - MINUTE]
        in_range = [SERVED_FROM, to - MINUTE]
        feeds = {"aux.csv": history + in_range + [to, to + FIFTEEN_MIN]}
        for reader in READERS:
            with self.subTest(reader=reader):
                library = self._run(feeds, {**self.SERVED, **self.AUX}, reader)
                self.assertEqual(library.requests, {"aux": history + in_range + [to]})

    def test_a_request_feed_ending_before_the_served_end_reaches_the_engine_whole(self) -> None:
        # The auxiliary feed's last row is one minute before `to`; the daily
        # feed beside it crosses `to`.
        to = TV_LAST_BAR
        aux = [SERVED_FROM, SERVED_FROM + MINUTE, to - MINUTE]
        feeds = {"aux.csv": aux, "daily.csv": [to - DAY, to, to + DAY]}
        for reader in READERS:
            with self.subTest(reader=reader):
                library = self._run(feeds, {**self.SERVED, **self.AUX, **self.NATIVE}, reader)
                self.assertEqual(library.requests, {"aux": aux, "native D": [to - DAY, to]})

    def test_without_the_record_request_feeds_reach_the_engine_whole(self) -> None:
        to = TV_LAST_BAR
        stamps = [SERVED_FROM, to - MINUTE, to, to + FIFTEEN_MIN]
        identities = ("aux_security_source_file_sha256", "aux_security_source_feed_sha256")
        for reader in READERS:
            with self.subTest(reader=reader):
                whole = self._run({"aux.csv": stamps}, dict(self.AUX), reader)
                self.assertEqual(whole.requests, {"aux": stamps})
                served = self._run({"aux.csv": stamps}, {**self.SERVED, **self.AUX}, reader)
                self.assertEqual(served.requests, {"aux": stamps[:3]})
                # The served range changes the request cutoff. The chart
                # still ends at `to`, and both runs record the same feed identities.
                self.assertEqual(served.chart, whole.chart)
                self.assertEqual(served.chart[-1], to)
                self.assertEqual([served.report[key] for key in identities],
                                 [whole.report[key] for key in identities])

    def test_finer_feed_starting_after_the_served_range_has_no_rows(self) -> None:
        to = TV_LAST_BAR
        aux = [to - MINUTE, to + MINUTE, to + FIFTEEN_MIN]
        finer = [to + DAY, to + DAY + FIVE_SECONDS]
        feeds = {"aux.csv": aux, "finer.csv": finer}
        inputs = {**self.AUX, **self.FINER}
        for reader in READERS:
            with self.subTest(reader=reader):
                with mock.patch("builtins.print", wraps=print) as printed:
                    library = self._run(feeds, {**inputs, **self.SERVED}, reader)
                self.assertEqual(library.requests, {"aux": aux[:2], "finer": []})
                printed.assert_any_call(
                    "  served-range: second auxiliary request feed has no rows "
                    "before the served range's end")
                whole = self._run(feeds, inputs, reader)
                for key in ("aux_security_finer_source_file_sha256",
                            "aux_security_finer_source_feed_sha256"):
                    self.assertEqual(library.report[key], whole.report[key])

    def test_request_feed_with_only_a_header_still_raises(self) -> None:
        for feeds, inputs, message in (
            ({"aux.csv": []}, self.AUX,
             "auxiliary request.security OHLCV export contains no bars"),
            ({"aux.csv": [SERVED_FROM + MINUTE], "finer.csv": []}, {**self.AUX, **self.FINER},
             "second auxiliary request.security OHLCV export contains no bars"),
            ({"daily.csv": []}, self.NATIVE,
             "native request.security OHLCV export for D contains no bars"),
        ):
            for reader in READERS:
                for served in ({}, self.SERVED):
                    with self.subTest(message=message, reader=reader, served=bool(served)):
                        with self.assertRaises(ValueError) as error:
                            self._run(feeds, {**inputs, **served}, reader)
                        self.assertEqual(str(error.exception), message)

    def test_without_a_served_range_late_feeds_reach_the_engine_whole(self) -> None:
        later = TV_LAST_BAR + DAY
        aux = [later, later + MINUTE]
        finer = [later, later + FIVE_SECONDS]
        daily = [later, later + DAY]
        feeds = {"aux.csv": aux, "finer.csv": finer, "daily.csv": daily}
        inputs = {**self.AUX, **self.FINER, **self.NATIVE}
        for reader in READERS:
            with self.subTest(reader=reader):
                library = self._run(feeds, inputs, reader)
                self.assertEqual(library.requests, {"aux": aux, "finer": finer, "native D": daily})


class ReportedRunTests(unittest.TestCase):
    def _run(self, stamps, fill, orders, *, returned=None, served=None):
        end = stamps[-1]

        class Account(_FakeStrategy):
            def run(self, chart, **kwargs):
                _FakeStrategy.trades = orders(kwargs["trade_start_time_ms"])
                return super().run(chart, **kwargs)

        with tempfile.TemporaryDirectory() as tmp:
            d = Path(tmp)
            chart, out, trace = d / "feed.csv", d / "out.csv", d / "trace.json"
            with chart.open("w", encoding="ascii") as stream:
                stream.write("timestamp,open,high,low,close,volume\n")
                stream.writelines(f"{t},10,15,10,15,1\n" for t in stamps)
            _write_tape(d / "tv_trades.csv", [
                (1, "Exit long", run_strategy._fmt_time_utc(end), "", "15"),
                (1, "Entry long", run_strategy._fmt_time_utc(fill), "", "10"),
            ])
            params = {"tv_trades_csv_tz": "utc"}
            if served is not None:
                params["tv_served_range_ms"] = {"from": served, "to": end}
            (d / "inputs.json").write_text(json.dumps(params), encoding="ascii")
            if returned is not None:
                _write_metrics(d / "metrics.json", {"range": {
                    "returned": {"from": returned, "to": end}}})
            _run_main(d, chart, out, strategy=Account, args=("--trace-json", str(trace)))
            return ([c["trade_start_time_ms"] for c in _FakeStrategy.calls],
                    json.loads(trace.read_text(encoding="utf-8")),
                    [r for r in _csv_trades(out) if r["Type"] == "Entry long"])

    def test_gapless_history_reports_only_the_run_from_the_signal(self):
        fill = FEED_START
        start = fill - 2 * 365 * DAY
        stamps = range(start, fill + 2 * FIFTEEN_MIN, FIFTEEN_MIN)
        signal = fill - FIFTEEN_MIN

        def orders(gate):
            return [_trade(t, t + FIFTEEN_MIN, 10, 15, 1, open_at_end=False)
                    for t in (start, signal, fill) if t >= gate]

        gates, trace, rows = self._run(stamps, fill, orders)
        self.assertEqual(gates, [start, signal])
        self.assertEqual(trace["emit_window"]["start_ms"], signal)
        self.assertEqual(trace["report_start_ms"], signal)
        self.assertEqual([r["Date and time"] for r in rows],
                         [run_strategy._fmt_time_utc(t) for t in (fill, signal)])

    def test_weekend_retry_can_place_the_order_before_the_report_opens(self):
        friday = ServedRangeGateTests.FRIDAY_CLOSE
        monday = ServedRangeGateTests.MONDAY_OPEN
        stamps = ServedRangeGateTests.STAMPS

        def orders(gate):
            return [_trade(t, monday + FIFTEEN_MIN, 10, 15, 1, open_at_end=False)
                    for t in (friday, monday) if t >= gate]

        gates, trace, rows = self._run(stamps, monday, orders)
        self.assertEqual(gates, [stamps[0], friday])
        self.assertEqual(trace["emit_window"]["start_ms"], friday)
        self.assertEqual(trace["report_start_ms"], monday - FIFTEEN_MIN)
        self.assertEqual([r["Date and time"] for r in rows], [run_strategy._fmt_time_utc(monday)])

    def test_an_old_open_position_cannot_block_the_reported_entry(self):
        fill = FEED_START
        old = fill - 2 * 365 * DAY
        stamps = [old, old + FIFTEEN_MIN, fill - FIFTEEN_MIN, fill, fill + FIFTEEN_MIN]

        def orders(gate):
            if gate <= old:
                return [_trade(old, stamps[-1], 10, 15, 1, open_at_end=True)]
            return [_trade(fill, stamps[-1], 10, 15, 1, open_at_end=False)]

        _, _, rows = self._run(stamps, fill, orders)
        self.assertEqual([r["Date and time"] for r in rows], [run_strategy._fmt_time_utc(fill)])

    def test_reported_size_uses_initial_equity_after_an_early_close(self):
        stamps = [FEED_START + n * FIFTEEN_MIN for n in range(8)]
        fill = stamps[-2]

        def orders(gate):
            equity = 100
            rows = []
            if gate <= stamps[1]:
                rows.append(_trade(stamps[1], stamps[2], 10, 15, 10, open_at_end=False))
                equity += rows[0]["pnl"]
            rows.append(_trade(fill, stamps[-1], 10, 15, equity / 10, open_at_end=False))
            return rows

        _, _, rows = self._run(stamps, fill, orders)
        self.assertEqual(float(rows[0]["Qty"]) * float(rows[0]["Price"]), 100)

    def test_fill_at_the_report_start_keeps_the_first_run(self):
        stamps = [FEED_START + n * FIFTEEN_MIN for n in range(8)]
        fill = stamps[-2]
        boundary = fill - FIFTEEN_MIN
        gates, trace, rows = self._run(stamps, fill, lambda gate: [
            _trade(boundary, fill, 10, 15, 1, open_at_end=False)])
        self.assertEqual(gates, [stamps[0]])
        self.assertEqual(trace["report_start_ms"], boundary)
        self.assertEqual([r["Date and time"] for r in rows], [run_strategy._fmt_time_utc(boundary)])

    def test_recorded_start_keeps_an_early_fill_without_retry(self):
        stamps = [FEED_START + n * FIFTEEN_MIN for n in range(8)]
        fill = stamps[-2]
        for source in ("returned", "served"):
            with self.subTest(source=source):
                gates, trace, rows = self._run(stamps, fill, lambda gate: [
                    _trade(stamps[2], stamps[3], 10, 15, 1, open_at_end=False)],
                    **{source: stamps[1] + 1})
                self.assertEqual(gates, [stamps[2]])
                self.assertEqual(trace["report_start_ms"], stamps[2])
                self.assertEqual([r["Date and time"] for r in rows],
                                 [run_strategy._fmt_time_utc(stamps[2])])


class ServedRangeGateTests(unittest.TestCase):
    FRIDAY_OPEN = _utc_ms(2025, 2, 7, 14, 30)
    MONDAY_OPEN = _utc_ms(2025, 2, 10, 14, 30)
    FRIDAY_CLOSE = FRIDAY_OPEN + 25 * FIFTEEN_MIN
    RANGE_START = FRIDAY_CLOSE - FIFTEEN_MIN
    FIRST_ENTRY = MONDAY_OPEN + 10 * FIFTEEN_MIN
    SIGNAL_START = FIRST_ENTRY - FIFTEEN_MIN
    EXIT = FIRST_ENTRY + 2 * FIFTEEN_MIN
    STAMPS = [
        _utc_ms(2025, 2, day, 14, 30) + i * FIFTEEN_MIN
        for day in (7, 10) for i in range(26)
    ]
    SERVED = {"tv_served_range_ms": {"from": RANGE_START, "to": EXIT}}

    def _window_from(
        self, range_start: int, *, first_computed_ms: int | None = None,
    ) -> run_strategy.TvEntryWindow:
        return run_strategy._tv_entry_emit_window(
            self.STAMPS, self.FIRST_ENTRY, first_computed_ms,
            tv_served_range_ms=(range_start, self.EXIT))

    def _reference(
        self, d: Path, inputs: dict, *, first_computed_ms: int | None = None,
    ) -> tuple[Path, Path]:
        feed = d / "feed.csv"
        feed.write_text("timestamp,open,high,low,close,volume\n"
                        + "".join(f"{ts},10,10,10,10,1\n" for ts in self.STAMPS),
                        encoding="utf-8")
        rows = [
            (1, kind, datetime.fromtimestamp(ts / 1000, tz=timezone.utc).strftime(
                "%Y-%m-%d %H:%M"), "", "10")
            for kind, ts in (("Exit long", self.EXIT), ("Entry long", self.FIRST_ENTRY))
        ]
        _write_tape(d / "tv_trades.csv", rows)
        (d / "inputs.json").write_text(json.dumps({
            "ohlcv_csv": feed.name, "tv_trades_csv_tz": "utc", **inputs,
        }), encoding="utf-8")
        if first_computed_ms is not None:
            _write_metrics(d / "metrics.json", {"rangeProvenance": {
                "returnedRange": {"from": first_computed_ms, "to": self.EXIT},
            }})
        return feed, d / "engine_trades.csv"

    # The served start admits the order before the weekend gap.
    def test_served_range_admits_the_friday_order_bar(self) -> None:
        with tempfile.TemporaryDirectory() as tmp:
            feed, _ = self._reference(Path(tmp), {})
            default = run_strategy._tv_run_window(
                feed, self.STAMPS, (self.FIRST_ENTRY, self.FIRST_ENTRY), None, None, None, {})
        self.assertEqual(default.emit.start_ms, self.FRIDAY_OPEN)
        self.assertEqual(default.signal_start_ms, self.SIGNAL_START)
        self.assertGreater(default.signal_start_ms, self.FRIDAY_CLOSE)
        served = self._window_from(self.RANGE_START)
        self.assertEqual(served.start_ms, self.RANGE_START)
        self.assertLessEqual(served.start_ms, self.FRIDAY_CLOSE)

    def test_served_start_at_the_fill_excludes_the_preceding_bar(self) -> None:
        self.assertEqual(self._window_from(self.FIRST_ENTRY).start_ms, self.FIRST_ENTRY)

    # Harness guard, no TradingView side: a served start between sessions maps to the next
    # loaded bar.
    def test_served_start_between_sessions_uses_the_next_bar(self) -> None:
        weekend = _utc_ms(2025, 2, 8, 12, 0)
        self.assertEqual(self._window_from(weekend).start_ms, self.MONDAY_OPEN)

    # Harness guard, no TradingView side: a served start before the feed maps to its first bar.
    def test_served_start_before_the_feed_uses_its_first_bar(self) -> None:
        self.assertEqual(self._window_from(self.FRIDAY_OPEN - FIFTEEN_MIN).start_ms,
                         self.FRIDAY_OPEN)

    # Harness guard, no TradingView side: both records together.
    def test_returned_start_takes_precedence_over_served_start(self) -> None:
        for first_computed, served, start in (
            (self.FRIDAY_OPEN, self.FRIDAY_OPEN, self.FRIDAY_OPEN),
            (self.FRIDAY_OPEN, self.RANGE_START, self.FRIDAY_OPEN),
            (self.MONDAY_OPEN, self.RANGE_START, self.MONDAY_OPEN),
        ):
            with self.subTest(first_computed=first_computed, served=served):
                self.assertEqual(
                    self._window_from(served, first_computed_ms=first_computed).start_ms, start)

    # Harness guard, no TradingView side: the argument main() passes and its log line.
    def test_main_opens_and_logs_the_served_range_start(self) -> None:
        with tempfile.TemporaryDirectory() as tmp:
            d = Path(tmp)
            feed, out = self._reference(d, self.SERVED)
            printed = _run_main(d, feed, out, [])
        self.assertEqual(_FakeStrategy.calls[0]["trade_start_time_ms"], self.RANGE_START,
                         "trade_start_time_ms should open at the served range start")
        start = run_strategy._fmt_utc_ms(self.RANGE_START)
        self.assertEqual(_FakeStrategy.calls[0]["ohlcv_start_ms"], self.RANGE_START)
        self.assertIn(f"  emit-window: start {start}", printed)
        self.assertIn(f"  served-range: entries written from {start}", printed)

    # Harness guard, no TradingView side: the log notice.
    def test_notice_names_the_first_available_bar(self) -> None:
        for first_computed, start in (
            (None, self.FRIDAY_OPEN),
            (self.RANGE_START, self.RANGE_START),
            (self.FRIDAY_OPEN, self.FRIDAY_OPEN),
        ):
            with self.subTest(first_computed=first_computed), \
                    tempfile.TemporaryDirectory() as tmp:
                d = Path(tmp)
                feed, out = self._reference(d, {}, first_computed_ms=first_computed)
                printed = _run_main(d, feed, out, [])
                self.assertEqual(_FakeStrategy.calls[0]["trade_start_time_ms"], start)
                self.assertEqual(
                    [line for line in printed.splitlines() if "emit-window:" in line],
                    [f"  emit-window: start {run_strategy._fmt_utc_ms(start)}"])

    # Harness guard, no TradingView side: one run when the served range opened the gate.
    def test_served_gate_writes_the_early_entry_in_one_run(self) -> None:
        early = _trade(self.FRIDAY_CLOSE, self.FIRST_ENTRY, 10.0, 10.0, 1.0,
                       open_at_end=False)
        with tempfile.TemporaryDirectory() as tmp:
            d = Path(tmp)
            feed, out = self._reference(d, self.SERVED)
            _run_main(d, feed, out, [early])
            entries = [r["Date and time"] for r in _csv_trades(out)
                       if r["Type"] == "Entry long"]
        self.assertEqual([call["trade_start_time_ms"] for call in _FakeStrategy.calls],
                         [self.RANGE_START], "expected one run from the served range start")
        entry_stamp = datetime.fromtimestamp(self.FRIDAY_CLOSE / 1000, tz=timezone.utc)
        self.assertEqual(entries, [entry_stamp.strftime("%Y-%m-%d %H:%M")])

    def test_early_entry_keeps_the_returned_start(self) -> None:
        early = _trade(self.FRIDAY_CLOSE, self.FIRST_ENTRY, 10.0, 10.0, 1.0,
                       open_at_end=False)
        with tempfile.TemporaryDirectory() as tmp:
            d = Path(tmp)
            feed, out = self._reference(d, self.SERVED, first_computed_ms=self.FRIDAY_OPEN)
            _run_main(d, feed, out, [early])
        self.assertEqual([call["trade_start_time_ms"] for call in _FakeStrategy.calls],
                         [self.FRIDAY_OPEN])

    # Harness guard, no TradingView side: the jailed command line.
    def test_jailed_command_uses_the_same_gate_start(self) -> None:
        import run_parity_jailed

        for inputs, start in ((self.SERVED, self.RANGE_START), ({}, self.FRIDAY_OPEN)):
            with self.subTest(served=bool(inputs)), tempfile.TemporaryDirectory() as tmp:
                d = Path(tmp)
                self._reference(d, inputs)
                (d / "generated.cpp").touch()
                (d / "strategy.so").touch()
                work = d / "run"
                work.mkdir()
                case = run_parity_jailed._case_metadata(d)
                try:
                    request = run_parity_jailed._prepare(
                        case, work, SimpleNamespace(run_json=d / "run_json.py"))
                    gate = request.argv[request.argv.index("--trade-start-ms") + 1]
                    self.assertEqual(gate, str(start),
                                     "jailed --trade-start-ms should use the shared start")
                    self.assertEqual(request.stamps[0], start)
                    self.assertEqual(request.tv_run.signal_start_ms, None if inputs else self.SIGNAL_START)
                    report_start = start if inputs else self.FIRST_ENTRY - FIFTEEN_MIN
                    self.assertEqual(request.report_window, (report_start, self.FIRST_ENTRY))
                finally:
                    work.chmod(0o755)

    def test_jailed_command_uses_the_direct_price_grid(self) -> None:
        import run_parity_jailed

        grid = {"pricescale": 100, "minmove": 25}
        for fields in (grid, {"syminfo_metadata": grid}):
            with self.subTest(fields=fields), tempfile.TemporaryDirectory() as tmp:
                d = Path(tmp)
                feed, _ = self._reference(d, {"runtime_overrides": {"mintick": 0.25, **fields}})
                (d / "generated.cpp").touch()
                (d / "strategy.so").touch()
                work = d / "run"
                work.mkdir()
                case = run_parity_jailed._case_metadata(d)
                try:
                    request = run_parity_jailed._prepare(
                        case, work, SimpleNamespace(run_json=d / "run_json.py"))
                    path = Path(request.argv[request.argv.index("--syminfo") + 1])
                    symbol = json.loads(path.read_text(encoding="utf-8"))
                finally:
                    work.chmod(0o755)
                _, direct = run_strategy.inputs_run_kwargs(case.params, d, feed)
                self.assertEqual(direct["syminfo_mintick"], 0.25)
                self.assertEqual(symbol["mintick"], direct["syminfo_mintick"])
                for key, value in grid.items():
                    self.assertEqual(direct["syminfo_metadata"][key], value)
                    self.assertEqual(symbol["syminfo_metadata"][key], value)

    # Harness guard, no TradingView side: refusal of a malformed record.
    def test_main_refuses_a_malformed_served_range_before_building_the_window(self) -> None:
        with tempfile.TemporaryDirectory() as tmp:
            d = Path(tmp)
            feed, out = self._reference(
                d, {"tv_served_range_ms": {"from": self.EXIT, "to": self.RANGE_START}})
            with mock.patch.object(
                    run_strategy, "_tv_entry_emit_window",
                    side_effect=AssertionError(
                        "malformed tv_served_range_ms reached window construction")):
                with self.assertRaisesRegex(SystemExit, "refused tv_served_range_ms"):
                    _run_main(d, feed, out, [])
            self.assertEqual(_FakeStrategy.calls, [])


class ServedRangeEndTests(unittest.TestCase):
    RANGE_START = FEED_START + FIFTEEN_MIN
    FIRST_ENTRY = FEED_START + 4 * FIFTEEN_MIN
    LAST_ROW = FEED_START + 8 * FIFTEEN_MIN
    SERVED_END = FEED_START + 3 * DAY + 3 * FIFTEEN_MIN
    SERVED_SOURCE = "inputs.json tv_served_range_ms.to (metrics.json carries no range)"

    def _reference(
        self, directory: Path, *, served: bool = True, metrics_end: int | None = None,
    ) -> dict:
        _write_eth_feed(directory / "feed.csv")
        rows = [
            (1, kind, datetime.fromtimestamp(ts / 1000, tz=timezone.utc).strftime(
                "%Y-%m-%d %H:%M"), "", "10")
            for kind, ts in (("Exit long", self.LAST_ROW), ("Entry long", self.FIRST_ENTRY))
        ]
        _write_tape(directory / "tv_trades.csv", rows)
        metrics = {}
        if metrics_end is not None:
            metrics = {"rangeProvenance": {
                "requestedRange": {"from": self.RANGE_START, "to": metrics_end},
            }}
        _write_metrics(directory / "metrics.json", metrics)
        meta: dict = {"ohlcv_csv": "feed.csv", "tv_trades_csv_tz": "utc"}
        if served:
            meta["tv_served_range_ms"] = {"from": self.RANGE_START, "to": self.SERVED_END}
        (directory / "inputs.json").write_text(json.dumps(meta), encoding="utf-8")
        return meta

    # The served end takes precedence over the last trade time.
    def test_range_end_reader_prefers_served_end_to_last_trade_row(self) -> None:
        with tempfile.TemporaryDirectory() as tmp:
            d = Path(tmp)
            meta = self._reference(d)
            without_range = {k: v for k, v in meta.items() if k != "tv_served_range_ms"}
            fallback = _load_tv_range_end(d, without_range)
            assert fallback is not None
            self.assertEqual(fallback[0], self.LAST_ROW)
            self.assertEqual(_load_tv_range_end(d, meta), (self.SERVED_END, self.SERVED_SOURCE),
                             "served range end should replace the last trade row bound")

    # Harness guard, no TradingView side: the argument main() passes and its log line.
    def test_main_passes_through_and_logs_the_served_end(self) -> None:
        for served, end in ((True, self.SERVED_END), (False, self.LAST_ROW)):
            with self.subTest(served=served), tempfile.TemporaryDirectory() as tmp:
                d = Path(tmp)
                self._reference(d, served=served)
                printed = _run_main(d, d / "feed.csv", d / "engine_trades.csv", [])
                message = ("expected the served end instead of the last trade row" if served
                           else "expected the last trade row without a served range")
                self.assertEqual(_FakeStrategy.calls[0]["ohlcv_end_ms"], end,
                                 message)
                if served:
                    line = next(line for line in printed.splitlines()
                                if line.startswith("  range-end: "))
                    self.assertIn(f"{run_strategy._fmt_utc_ms(self.SERVED_END)} "
                                  f"({self.SERVED_SOURCE})", line)

    # Harness guard, no TradingView side: precedence (explicit bound, then metrics end, then
    # served end).
    def test_explicit_then_metrics_then_served_end_precedence(self) -> None:
        explicit_end = self.LAST_ROW + FIFTEEN_MIN
        metrics_end = self.SERVED_END + FIFTEEN_MIN
        for override, recorded, end, source in (
            (explicit_end, metrics_end, explicit_end, "explicit"),
            (None, metrics_end, metrics_end, "metrics.json"),
            (None, None, self.SERVED_END, "served range"),
        ):
            with self.subTest(source=source), tempfile.TemporaryDirectory() as tmp:
                d = Path(tmp)
                meta = self._reference(d, metrics_end=recorded)
                kwargs = {} if override is None else {"ohlcv_end_ms": override}
                _apply_range_end_regime(d, meta, kwargs)
                self.assertEqual(kwargs["ohlcv_end_ms"], end,
                                 f"expected the {source} end bound ahead of the last trade row")

    # Harness guard, no TradingView side: fallback on a malformed record.
    def test_invalid_served_range_falls_back_to_last_trade_row(self) -> None:
        with tempfile.TemporaryDirectory() as tmp:
            d = Path(tmp)
            meta = self._reference(d)
            invalid = {**meta, "tv_served_range_ms": {
                "from": self.SERVED_END + FIFTEEN_MIN, "to": self.SERVED_END,
            }}
            found = _load_tv_range_end(d, invalid)
            assert found is not None
            self.assertEqual(found[0], self.LAST_ROW,
                             "invalid served range should keep the last trade row bound")
            self.assertEqual(_load_tv_range_end_ms(d, meta), self.SERVED_END,
                             "correcting the served range should replace the last trade row bound")

    # Harness guard, no TradingView side: the feed the jailed command line carries.
    def test_jailed_feed_ends_on_the_bar_before_the_served_end(self) -> None:
        import run_parity_jailed

        for served, end in ((True, self.SERVED_END - FIFTEEN_MIN), (False, self.LAST_ROW)):
            with self.subTest(served=served), tempfile.TemporaryDirectory() as tmp:
                d = Path(tmp)
                self._reference(d, served=served)
                if served:
                    _write_metrics(d / "metrics.json", {
                        "rangeProvenance": {"openTradeNumbers": []},
                    })
                (d / "generated.cpp").touch()
                (d / "strategy.so").touch()
                work = d / "run"
                work.mkdir()
                case = run_parity_jailed._case_metadata(d)
                try:
                    request = run_parity_jailed._prepare(
                        case, work, SimpleNamespace(run_json=d / "run_json.py"))
                    chart_arg = request.argv[request.argv.index("--ohlcv") + 1]
                    self.assertEqual(Path(chart_arg), request.chart)
                    message = ("jailed feed should end on the bar before the served end, "
                               "past the last trade row"
                               if served else "jailed feed should end at the last trade row")
                    self.assertEqual(request.stamps[-1], end, message)
                finally:
                    work.chmod(0o755)


class ExclusiveRangeEndTests(unittest.TestCase):
    """No chart bar that opens at or after the exclusive end reaches the
    engine, so nothing fills or is written there and the last fill is at the
    close of the bar before ``to``; request rows stop at ``to``; a position
    still open at the end has a row only when the tape's own range metadata
    (``rangeMode``, ``openTradeNumbers``) says the tape marks one."""

    # Form copied from ServedRangeRequestFeedTests._run (default reader).
    def _feeds(self, feeds: dict[str, list[int]], inputs: dict,
               chart_interval: int) -> _FeedRecordingLibrary:
        return ServedRangeRequestFeedTests._run(
            self, feeds, inputs, "default", chart_interval=chart_interval)

    def test_no_chart_bar_opens_at_or_after_to(self) -> None:
        # A daily chart: the engine's last bar is the one before `to`, so an
        # order that would fill on the bar opening at `to` has no bar to fill on.
        to = 3 * DAY
        inputs = {"script_tf": "1D", "tv_served_range_ms": {"from": to - DAY, "to": to}}
        with tempfile.TemporaryDirectory() as tmp:
            metrics = Path(tmp) / "metrics.json"
            _write_metrics(metrics, {"rangeProvenance": {
                "requestedRange": {"to": to}, "openTradeNumbers": [],
            }})
            inputs["tv_metrics_json"] = str(metrics)
            library = self._feeds({}, inputs, DAY)
        self.assertEqual(library.chart, [to - DAY])

    def test_request_rows_stop_at_to(self) -> None:
        to = TV_LAST_BAR
        stamps = [to - 2 * MINUTE, to - MINUTE, to, to + MINUTE, to + 14 * MINUTE]
        inputs = {**ServedRangeRequestFeedTests.SERVED, **ServedRangeRequestFeedTests.AUX}
        with tempfile.TemporaryDirectory() as tmp:
            metrics = Path(tmp) / "metrics.json"
            _write_metrics(metrics, {"rangeProvenance": {
                "requestedRange": {"to": to}, "openTradeNumbers": [],
            }})
            inputs["tv_metrics_json"] = str(metrics)
            library = self._feeds({"aux.csv": stamps}, inputs, FIFTEEN_MIN)
        self.assertEqual(library.requests, {"aux": [to - 2 * MINUTE, to - MINUTE]})
        self.assertEqual(library.chart, [to - FIFTEEN_MIN])

    # Form copied from ServedRangeCutTests._written_entries.
    def _written(self, range_record: dict, trades: list[dict]) -> list[dict]:
        with tempfile.TemporaryDirectory() as tmp:
            d = Path(tmp)
            _write_eth_feed(d / "feed.csv")
            _write_tape(d / "tv_trades.csv", WS_OPEN_TAPE)
            metrics = {**WS_METRICS_ETH,
                       "rangeProvenance": {**WS_METRICS_ETH["rangeProvenance"], **range_record}}
            _write_metrics(d / "metrics.json", metrics)
            (d / "inputs.json").write_text(json.dumps(
                {**TZ8, "tv_served_range_ms": {"from": SERVED_FROM, "to": TV_LAST_BAR}}),
                encoding="utf-8")
            _run_main(d, d / "feed.csv", d / "engine_trades.csv", trades)
            return _csv_trades(d / "engine_trades.csv")

    def test_computation_chart_window_tape_has_no_range_end_row(self) -> None:
        rows = self._written({"rangeMode": "computation-chart-window",
                              "openTradeNumbers": None}, ENGINE_TRADES)
        self.assertEqual([r for r in rows if r[ENGINE_RANGE_END_COLUMN]], [])

    def test_trimmed_tape_keeps_the_range_end_mark(self) -> None:
        rows = self._written({"rangeMode": "trimmed-chart-window",
                              "openTradeNumbers": [2, 3]}, ENGINE_TRADES)
        self.assertEqual([r["Type"] for r in rows if r[ENGINE_RANGE_END_COLUMN]],
                         ["Exit long", "Exit long"])

    def test_control_a_fill_well_inside_the_range_is_written(self) -> None:
        inside = _utc_ms(2026, 4, 30, 10, 0)
        trades = [_trade(inside, inside + FIFTEEN_MIN, 2290.0, 2310.5, 0.1, open_at_end=False)]
        for mode in ("computation-chart-window", "trimmed-chart-window"):
            with self.subTest(mode=mode):
                rows = self._written({"rangeMode": mode, "openTradeNumbers": None}, trades)
                self.assertEqual([(r["Type"], r["Date and time"]) for r in rows],
                                 [("Exit long", "2026-04-30 10:15"),
                                  ("Entry long", "2026-04-30 10:00")])

    def test_control_a_range_whose_last_bar_has_no_order(self) -> None:
        # No trade near the end: the written list is the same either way.
        early = _utc_ms(2026, 4, 29, 18, 0)
        trades = [_trade(early, early + FIFTEEN_MIN, 2290.0, 2310.5, 0.1, open_at_end=False)]
        rows = self._written({}, trades)
        self.assertEqual([r["Date and time"] for r in rows],
                         ["2026-04-29 18:15", "2026-04-29 18:00"])


class RangeEndConventionTests(unittest.TestCase):
    END = 2 * DAY
    PREVIOUS_STAMP = "1970-01-02 23:45"
    END_STAMP = "1970-01-03 00:00"

    def _run_range(self, metrics: dict) -> tuple[int, int, list[str]]:
        to = self.END
        previous = to - FIFTEEN_MIN
        following = to + FIFTEEN_MIN
        with tempfile.TemporaryDirectory() as tmp:
            d = Path(tmp)
            feed, out = d / "feed.csv", d / "engine_trades.csv"
            _write_request_feed(feed, [previous, to, following])
            _write_request_feed(d / "aux.csv", [previous, to, to + MINUTE, following])
            _write_tape(d / "tv_trades.csv", [
                (1, "Exit long", self.END_STAMP, "Open", "11"),
                (1, "Entry long", self.PREVIOUS_STAMP, "", "10"),
            ])
            _write_metrics(d / "metrics.json", metrics)
            (d / "inputs.json").write_text(json.dumps({
                "tv_trades_csv_tz": "utc",
                "tv_served_range_ms": {"from": previous, "to": to},
                **ServedRangeRequestFeedTests.AUX,
            }), encoding="utf-8")
            trades = [_trade(t, t, 10.0, 11.0, 1.0, open_at_end=False)
                      for t in (previous, to, following)]
            _run_main(d, feed, out, trades)
            call = _FakeStrategy.calls[0]
            entries = [r["Date and time"] for r in _csv_trades(out) if r["Type"] == "Entry long"]
            return call["ohlcv_end_ms"], call["request_feed_before_ms"], entries

    # Harness guard, no TradingView side: the old inclusive reading of a tape whose range
    # record has no openTradeNumbers, on synthetic 1970 bars.
    def test_range_end_inclusive_without_open_trade_numbers(self) -> None:
        span = {"from": self.END - FIFTEEN_MIN, "to": self.END}
        metrics = {"rangeProvenance": {
            "rangeMode": "trimmed-chart-window",
            "requestedRange": span,
            "returnedRange": span,
        }}
        self.assertEqual(self._run_range(metrics),
                         (self.END, self.END + FIFTEEN_MIN, [self.END_STAMP, self.PREVIOUS_STAMP]))

    # Harness guard, no TradingView side: a served range alone keeps the old inclusive
    # reading, on synthetic 1970 bars.
    def test_range_end_inclusive_with_only_a_served_range(self) -> None:
        self.assertEqual(self._run_range({}),
                         (self.END, self.END + FIFTEEN_MIN, [self.END_STAMP, self.PREVIOUS_STAMP]))

    def test_range_end_exclusive_with_open_trade_numbers(self) -> None:
        span = {"from": self.END - FIFTEEN_MIN, "to": self.END}
        for open_trade_numbers in ([1], [], None):
            with self.subTest(open_trade_numbers=open_trade_numbers):
                metrics = {"rangeProvenance": {
                    "rangeMode": "trimmed-chart-window",
                    "requestedRange": span,
                    "returnedRange": span,
                    "openTradeNumbers": open_trade_numbers,
                }}
                self.assertEqual(self._run_range(metrics),
                                 (self.END - 1, self.END, [self.PREVIOUS_STAMP]))


if __name__ == "__main__":
    unittest.main()
