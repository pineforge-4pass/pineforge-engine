#!/usr/bin/env python3
"""A tape's range record reads the same whichever way it is spelled.

metrics.json records two windows beside a tape: the one that was asked for
and the bars TradingView reported. The newer fixtures spell the record
``"range": {"requested": {...}, "returned": {...}, "covered": true|false}``;
the older fixtures carry the older record.

run_strategy.py takes two bars from the record: the range END
(``requested.to``, _tv_metrics_range_end), which bounds the feed, and
TradingView's first computed bar (``returned.from``, _tv_first_bar), which
the run gives the engine as the series origin. A reader that passes a
``range`` record over leaves the end to the ``to`` date and the first bar
unread, so a replay can open on another bar than TradingView's first.
symbol_calendar.py writes the returned window in the calendar document.

Every metrics.json below is invented and carries only what the runner
reads: the ``to`` date, the requested end and the returned start. The
``to`` date is a different day on purpose, so a reader that falls back to
it is seen. The runner does not judge coverage: a record reads the same
whatever its ``covered`` says.
"""

from __future__ import annotations

import json
import tempfile
import unittest
from datetime import datetime, timezone
from pathlib import Path

import symbol_calendar
from run_strategy import _tv_first_bar, _tv_metrics_range_end

DAY = 24 * 60 * 60 * 1000


def _utc_ms(y: int, m: int, d: int, hh: int = 0, mm: int = 0) -> int:
    return int(datetime(y, m, d, hh, mm, tzinfo=timezone.utc).timestamp() * 1000)


# The requested end and the first bar reported back, as on a session-bound
# chart: that bar opens after midnight.
RANGE_TO = _utc_ms(2031, 9, 1)
FIRST_BAR = _utc_ms(2031, 3, 3, 14, 30)
# What a reader falls back to without the record: not the requested end.
TO_DATE = "2031-09-15"
TO_DATE_END = (_utc_ms(2031, 9, 15), "metrics.json to")

RANGE_END = (RANGE_TO, "metrics.json range.requested.to")
RANGE_FIRST_BAR = (FIRST_BAR, "metrics.json range.returned.from")

# The older record as the runner reads it: its member, then its two sides.
OLDER = ("rangeProvenance", "requestedRange", "returnedRange")
OLDER_END = (RANGE_TO, f"metrics.json {OLDER[0]}.{OLDER[1]}.to")
OLDER_FIRST_BAR = (FIRST_BAR, f"metrics.json {OLDER[0]}.{OLDER[2]}.from")


def _older_shape() -> dict:
    member, requested, returned = OLDER
    return {
        "to": TO_DATE,
        member: {requested: {"to": RANGE_TO}, returned: {"from": FIRST_BAR}},
    }


def _new_shape(**more: object) -> dict:
    return {
        "to": TO_DATE,
        "range": {"requested": {"to": RANGE_TO}, "returned": {"from": FIRST_BAR},
                  **more},
    }


def _first_bar(metrics: dict) -> tuple[int, str] | None:
    """_tv_first_bar of a tape directory whose metrics.json is ``metrics``."""
    with tempfile.TemporaryDirectory() as tmp:
        d = Path(tmp)
        (d / "metrics.json").write_text(json.dumps(metrics), encoding="utf-8")
        return _tv_first_bar(d, {})


class RangeRecordTests(unittest.TestCase):
    """A ``range`` record gives the bars its older twin gives."""

    def test_range_end_is_the_requested_to(self) -> None:
        old = _tv_metrics_range_end(_older_shape())
        new = _tv_metrics_range_end(_new_shape())
        self.assertEqual(old, OLDER_END)
        self.assertEqual(new, RANGE_END)
        self.assertNotEqual(new, TO_DATE_END)

    def test_first_bar_is_the_returned_from(self) -> None:
        old = _first_bar(_older_shape())
        new = _first_bar(_new_shape())
        self.assertEqual(old, OLDER_FIRST_BAR)
        self.assertEqual(new, RANGE_FIRST_BAR)

    def test_covered_false_reads_the_same(self) -> None:
        # The runner takes the two bars and judges nothing: a record that
        # says its window was not covered gives the bars a covered one gives.
        for covered in (False, True):
            with self.subTest(covered=covered):
                metrics = _new_shape(covered=covered)
                self.assertEqual(_tv_metrics_range_end(metrics), RANGE_END)
                self.assertEqual(_first_bar(metrics), RANGE_FIRST_BAR)


class OldSpellingTests(unittest.TestCase):
    """The older record reads as before, and it comes first."""

    def test_old_spellings_are_unchanged(self) -> None:
        metrics = _older_shape()
        self.assertEqual(_tv_metrics_range_end(metrics), OLDER_END)
        self.assertEqual(_first_bar(metrics), OLDER_FIRST_BAR)

    def test_an_old_record_beside_a_range_record_is_the_one_read(self) -> None:
        # ``range`` comes after the older record: beside it, it is not read,
        # even when the older record is empty.
        other = {"requested": {"to": RANGE_TO + DAY},
                 "returned": {"from": FIRST_BAR + DAY}}
        with self.subTest(older="full"):
            metrics = {**_older_shape(), "range": other}
            self.assertEqual(_tv_metrics_range_end(metrics), OLDER_END)
            self.assertEqual(_first_bar(metrics), OLDER_FIRST_BAR)
        with self.subTest(older="empty"):
            metrics = {"to": TO_DATE, OLDER[0]: {}, "range": other}
            self.assertEqual(_tv_metrics_range_end(metrics), TO_DATE_END)
            self.assertIsNone(_first_bar(metrics))


class NoRangeRecordTests(unittest.TestCase):
    """Neither record: the ``to`` date bounds the feed, no first bar is read."""

    def test_without_a_record_the_fallback_is_unchanged(self) -> None:
        cases = {
            "dates only": {},
            "range is a string": {"range": "2031-03-03/2031-09-01"},
            "range is a list": {"range": [{"to": RANGE_TO}, {"from": FIRST_BAR}]},
            "range is empty": {"range": {}},
            "range holds the two bars flat": {
                "range": {"from": FIRST_BAR, "to": RANGE_TO}},
            "the sides are not windows": {
                "range": {"requested": RANGE_TO, "returned": [FIRST_BAR]}},
            "the bars are not integers": {
                "range": {"requested": {"to": str(RANGE_TO)},
                          "returned": {"from": str(FIRST_BAR)}}},
            "the sides sit beside the record": {
                "requested": {"to": RANGE_TO}, "returned": {"from": FIRST_BAR}},
        }
        for name, extra in cases.items():
            with self.subTest(case=name):
                metrics = {"to": TO_DATE, **extra}
                self.assertEqual(_tv_metrics_range_end(metrics), TO_DATE_END)
                self.assertIsNone(_first_bar(metrics))


class CalendarSourceTests(unittest.TestCase):
    """symbol_calendar.py: the document's ``source`` names the returned
    window of either record."""

    # The document names that window as the older record names that side.
    WINDOW = OLDER[2]

    def _source(self, metrics: dict) -> dict:
        with tempfile.TemporaryDirectory() as tmp:
            tape = Path(tmp)
            (tape / "metrics.json").write_text(json.dumps(metrics), encoding="utf-8")
            (tape / "strategy.pine").write_text("// invented\n", encoding="utf-8")
            (tape / "tv_trades.csv").write_text("Signal\n", encoding="utf-8")
            return symbol_calendar.calendar_document(tape)["source"]

    def test_range_record_gives_the_old_records_returned_window(self) -> None:
        old = self._source(_older_shape())
        new = self._source(_new_shape())
        self.assertEqual(old[self.WINDOW], {"from": FIRST_BAR})
        self.assertEqual(new[self.WINDOW], {"from": FIRST_BAR})
        # The ``range`` record names no channel, and the document says so.
        self.assertIsNone(new["channel"])


if __name__ == "__main__":
    unittest.main()
