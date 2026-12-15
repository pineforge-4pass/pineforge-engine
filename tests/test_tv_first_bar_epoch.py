#!/usr/bin/env python3
"""TradingView's first computed bar before 1970 is a time.

run_strategy.py reads TradingView's first computed chart bar from a tape's
metrics.json (``returnedRange.from``, UTC milliseconds, _tv_first_bar) and
gives it to the emit window (_tv_entry_emit_window) and to the run as its
series origin. A chart whose history starts before 1970 records that bar
as a negative value. It is a time like any bar after 1970, and so is 0,
the epoch itself; the window opens on such a bar the same way.

Every metrics.json and feed below is invented: this suite needs no private
fixture.
"""

from __future__ import annotations

import json
import sys
import tempfile
import unittest
from datetime import datetime, timezone
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(ROOT / "scripts"))
import run_strategy
from run_strategy import (
    TvEntryWindow,
    _tv_entry_emit_window,
)

DAY = 24 * 60 * 60 * 1000


def _utc_ms(y: int, m: int, d: int, hh: int = 0, mm: int = 0) -> int:
    return int(datetime(y, m, d, hh, mm, tzinfo=timezone.utc).timestamp() * 1000)


def _ws_metrics(first_bar: int) -> dict:
    """A ws-report-v1 metrics.json whose returned range starts on
    ``first_bar``, under the older provenance member name."""
    return {
        "symbol": "X", "interval": "1D", "tapeChannel": "ws-report-v1",
        "wsProvenance": {
            "schemaVersion": 1,
            "requestedRange": {"from": first_bar, "to": first_bar + 30 * DAY},
            "returnedRange": {"from": first_bar, "to": first_bar + 29 * DAY},
            "rangeProof": "covered",
        },
    }


class TvFirstBarEpochTests(unittest.TestCase):
    def test_a_first_bar_at_or_before_the_epoch_is_a_time(self) -> None:
        # A chart whose history starts in 1968 records the first session
        # open as a negative UTC epoch millisecond value. A
        # negative integer is a time, not an absent one, and so is 0, the epoch itself.
        # The record sits under the older member name, so the source names that member.
        session_open = _utc_ms(1968, 5, 6, 14, 30)
        self.assertLess(session_open, 0)
        with tempfile.TemporaryDirectory() as tmp:
            d = Path(tmp)
            for name, first_bar in (("1968 session open", session_open), ("the epoch", 0)):
                with self.subTest(first_bar=name):
                    (d / "metrics.json").write_text(
                        json.dumps(_ws_metrics(first_bar)), encoding="utf-8")
                    self.assertEqual(run_strategy._tv_first_bar(d, {}), (
                        first_bar, "metrics.json wsProvenance.returnedRange.from"))

    def test_the_window_opens_on_a_first_bar_before_1970(self) -> None:
        # Include a preceding bar to distinguish the recording from the feed.
        first_bar = _utc_ms(1968, 5, 6, 14, 30)
        feed = [first_bar + n * DAY for n in range(-1, 10)]
        last_entry = first_bar + 6 * DAY
        w = _tv_entry_emit_window(feed, last_entry, first_bar)
        self.assertLess(w.start_ms, 0)
        self.assertEqual(w, TvEntryWindow(start_ms=first_bar, end_ms=last_entry))
        self.assertEqual(_tv_entry_emit_window(feed, last_entry).start_ms, feed[0])
        self.assertEqual(_tv_entry_emit_window([-DAY, 0, DAY], DAY, 0).start_ms, 0)
        loaded = feed[1:]
        span = (loaded[4], loaded[6])
        with tempfile.TemporaryDirectory() as tmp:
            chart = Path(tmp) / "feed.csv"
            chart.write_text("timestamp\n" + "".join(f"{t}\n" for t in loaded), encoding="ascii")
            recorded = run_strategy._tv_run_window(
                chart, loaded, span, (first_bar, "fixture"), None, None, {})
            unrecorded = run_strategy._tv_run_window(chart, loaded, span, None, None, None, {})
        self.assertEqual(recorded.emit, TvEntryWindow(loaded[0], loaded[6]))
        self.assertEqual(recorded.report, (loaded[0], loaded[6]))
        self.assertIsNone(recorded.signal_start_ms)
        self.assertEqual(unrecorded.signal_start_ms, loaded[3])
        self.assertEqual(unrecorded.report, (loaded[3], loaded[6]))


if __name__ == "__main__":
    unittest.main()
