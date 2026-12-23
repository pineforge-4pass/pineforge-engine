#!/usr/bin/env python3
"""TradingView's first computed bar before 1970 is a time.

run_strategy.py reads TradingView's first computed chart bar from a tape's
metrics.json (``returnedRange.from``, UTC milliseconds, _tv_first_bar), starts
the run on it (_tv_run_start) and gives it to the run as its series origin. A
chart whose history starts before 1970 records that bar as a negative value.
It is a time like any bar after 1970, and so is 0, the epoch itself; the run
starts on such a bar the same way.

The invented metrics.json records supply the 1968 session open and zero.
No value here is measured.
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

    def test_the_run_starts_on_a_bar_at_or_before_the_epoch(self) -> None:
        # The loaded feed starts two bars before the recorded one.
        for bar in (_utc_ms(1968, 5, 6, 14, 30), 0):
            feed = [bar + n * DAY for n in range(-2, 3)]
            for record, range_start in (((bar, "metrics.json"), None), (None, bar)):
                with self.subTest(bar=bar, record=record):
                    self.assertEqual(
                        run_strategy._tv_run_start(feed, record, range_start), bar)


if __name__ == "__main__":
    unittest.main()
