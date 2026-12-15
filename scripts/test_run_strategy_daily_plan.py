#!/usr/bin/env python3
"""Exercise daily magnifier planning using generated CSV files."""

from __future__ import annotations

import contextlib
import hashlib
import tempfile
import unittest
from pathlib import Path

import run_strategy
from run_strategy import MAGNIFIER_FEED_ENV, BarC, _declared_magnifier_plan, _with_tail_bar

MIN = 60 * 1000
DAY = 24 * 60 * MIN


def _sha(path: Path) -> str:
    return hashlib.sha256(path.read_bytes()).hexdigest()


# The chart labels each synthetic day an hour before its first minute.
FIRST_DAY = 10 * DAY + 6 * 60 * MIN


def _write_bars(path: Path, rows: list[tuple]) -> None:
    with path.open("w", encoding="utf-8") as f:
        f.write("timestamp,open,high,low,close,volume\n")
        for row in rows:
            f.write(",".join(str(x) for x in row) + "\n")


def _daily_rows(days: int, cut_last_after: int | None = None) -> tuple[list, list]:
    """``days`` daily bars and the 1m bars that rebuild them; the last day's
    minutes stop after ``cut_last_after`` of them when given."""
    daily, minutes = [], []
    for d in range(days):
        stamp = FIRST_DAY + d * DAY
        first = stamp + 60 * MIN
        count = 23 * 60
        if cut_last_after is not None and d == days - 1:
            count = cut_last_after
        rows = []
        for m in range(23 * 60):
            price = 100.0 + d + (m % 7) * 0.5
            rows.append((first + m * MIN, price, price + 1.0, price - 1.0, price + 0.25, 2.0))
        o, h, l, c = rows[0][1], max(r[2] for r in rows), min(r[3] for r in rows), rows[-1][4]
        daily.append((stamp, o, h, l, c, 2.0 * len(rows)))
        minutes.extend(rows[:count])
    return daily, minutes


class Captures:
    """Supply the caller's distinct recorded starts for the two CSVs."""
    def __init__(self, first):
        self.first = first
        self.by_sha = {_sha(path): stamp for path, stamp in first.items()}
        self.recorded = None

    @contextlib.contextmanager
    def open_csv(self, path):
        with path.open(newline="", encoding="utf-8") as stream:
            yield stream, self.first.get(path)

    def digest(self, path):
        return _sha(path)


class DailyPlanTests(unittest.TestCase):
    def setUp(self) -> None:
        self.tmp = tempfile.TemporaryDirectory()
        d = Path(self.tmp.name)
        self.chart = d / "chart.csv"
        self.finer = d / "finer.csv"
        self.daily, self.minutes = _daily_rows(4)
        _write_bars(self.chart, self.daily)
        _write_bars(self.finer, self.minutes)
        self.kwargs = {"input_tf": "1D", "script_tf": "1D", "bar_magnifier": False,
                       "ohlcv_start_ms": None, "ohlcv_end_ms": None}

    def tearDown(self) -> None:
        self.tmp.cleanup()

    def plan(self, kwargs=None):
        return _declared_magnifier_plan({"script_tf": "1D"}, self.chart, kwargs or self.kwargs,
                                        {MAGNIFIER_FEED_ENV: str(self.finer)})

    def test_a_rebuilt_daily_chart_runs_on_the_1m_feed(self) -> None:
        plan = self.plan()
        self.assertEqual(plan.status, "declared")
        self.assertEqual(plan.ohlcv_path, self.finer.resolve())
        kw = plan.run_kwargs
        self.assertEqual((kw["input_tf"], kw["script_tf"], kw["bar_magnifier"]), ("1", "1D", True))
        # The chart's own span: from its first stamp to its last bar's end.
        self.assertEqual(kw["ohlcv_start_ms"], FIRST_DAY)
        self.assertEqual(kw["ohlcv_end_ms"], FIRST_DAY + 4 * DAY - 1)
        # The chart's daily bars are the run's daily feed: their stamps date the days.
        feeds = kw["native_security_feeds"]
        self.assertEqual(list(feeds), ["1D"])
        self.assertEqual(feeds["1D"]["path"], self.chart.resolve())
        self.assertEqual(feeds["1D"]["source_file_sha256"], _sha(self.chart))
        self.assertNotIn("ohlcv_tail_bar", kw)
        self.assertIn(f"the chart's daily bars are its daily feed (sha256 {_sha(self.chart)})",
                      plan.detail)
        self.assertNotIn("native_security_feeds", self.kwargs)

    def test_a_daily_feed_the_run_installs_is_kept(self) -> None:
        other = {"D": {"path": self.finer, "source_file_sha256": "f" * 64}}
        plan = self.plan({**self.kwargs, "native_security_feeds": other})
        self.assertEqual(plan.status, "declared")
        self.assertEqual(plan.run_kwargs["native_security_feeds"], other)
        self.assertNotIn("daily feed (sha256", plan.detail)

    def test_chart_stamps_before_the_capture_do_not_need_minutes(self) -> None:
        start = self.daily[1][0]
        _write_bars(self.finer, [m for m in self.minutes if m[0] >= start])
        starts = Captures({self.chart: start})
        plan = self.plan({**self.kwargs, "_feed_starts": starts})
        self.assertEqual(plan.status, "declared")
        self.assertIs(plan.run_kwargs["_feed_starts"], starts)
        self.assertEqual(plan.run_kwargs["ohlcv_end_ms"], self.daily[-1][0] + DAY - 1)
        installed = plan.run_kwargs["native_security_feeds"]["1D"]
        self.assertEqual(installed["source_file_sha256"], _sha(self.chart))

    def test_executable_minutes_cannot_precede_the_chart(self) -> None:
        # The file starts before the chart. The loader will actually
        # deliver that minute, so it cannot be skipped during planning.
        starts = Captures({self.chart: self.daily[1][0]})
        kwargs = {**self.kwargs, "_feed_starts": starts}
        plan = self.plan(kwargs)
        self.assertEqual(plan.status, "declared-not-run")
        first = run_strategy._fmt_utc_ms(self.minutes[0][0])
        self.assertIn(f"no daily bar for the minute at {first}", plan.detail)
        self.assertIs(plan.run_kwargs, kwargs)

    def test_minutes_before_the_capture_cannot_supply_the_first_day(self) -> None:
        starts = Captures({self.finer: self.minutes[23 * 60][0]})
        kwargs = {**self.kwargs, "_feed_starts": starts}
        plan = self.plan(kwargs)
        self.assertEqual(plan.status, "declared-not-run")
        self.assertIn(f"no finer bar in the daily bar of {run_strategy._fmt_utc_ms(FIRST_DAY)}",
                      plan.detail)
        self.assertIs(plan.run_kwargs, kwargs)

    def test_both_captures_keep_the_scheduled_end(self) -> None:
        end = self.daily[2][0]
        starts = Captures({self.chart: self.daily[1][0], self.finer: self.minutes[23 * 60][0]})
        plan = self.plan({**self.kwargs, "_feed_starts": starts, "ohlcv_end_ms": end})
        self.assertEqual(plan.status, "declared")
        self.assertIsNone(plan.run_kwargs["ohlcv_start_ms"])
        self.assertEqual(plan.run_kwargs["ohlcv_end_ms"], end + DAY - 1)
        self.assertIn("probe_requests", plan.run_kwargs)
        chart = plan.run_kwargs["probe_requests"]["recorded"]
        self.assertEqual(list(chart[0]["open_ms"]), [self.daily[1][0], end])
        self.assertEqual(chart[0]["sha256"], _sha(self.chart))
        self.assertIn(_sha(self.finer), plan.detail)

    def test_chart_prices_are_independent_of_request_rows(self) -> None:
        # A recorded settlement can differ from the final minute. A
        # separately requested series is neither the chart nor its path.
        request = self.chart.with_name("request.csv")
        _write_bars(request, [(self.daily[0][0], 200, 204, 198, 203, 10)])
        installed = {"D": {"path": request, "source_file_sha256": _sha(request)}}
        plan = self.plan({**self.kwargs, "native_security_feeds": installed})
        self.assertEqual(plan.run_kwargs["native_security_feeds"], installed)
        self.assertIn("probe_requests", plan.run_kwargs)
        series = plan.run_kwargs["probe_requests"]["recorded"]
        self.assertEqual(len(series), 5)
        for column, field in enumerate(("open", "high", "low", "close", "volume"), 1):
            values = next(s for s in series if s["key"] == "chart." + field)
            self.assertEqual(values["sha256"], _sha(self.chart))
            self.assertEqual(list(values["open_ms"]), [d[0] for d in self.daily])
            self.assertEqual(list(values["values"]), [d[column] for d in self.daily])

    def test_a_daily_prefix_cannot_select_the_walk_for_earlier_bars(self) -> None:
        # The same prices and volume must give the same plan with or
        # without a recorded closing timestamp.
        days = [FIRST_DAY + d * DAY for d in range(3)]
        with self.chart.open("w", encoding="utf-8") as stream:
            stream.write("timestamp,open,high,low,close,volume,time_close\n")
            for stamp in days:
                stream.write(f"{stamp},100,107,97,101,120,{stamp + 120 * MIN}\n")
        rows = [(stamp + i * MIN, 100, 107, 100, 107, 1) if i < 60
                else (stamp + i * MIN, 107, 107, 97, 101, 1)
                for stamp in days for i in range(120)]
        _write_bars(self.finer, rows)
        plan = self.plan()
        self.assertEqual(plan.status, "declared")
        self.assertEqual(plan.ohlcv_path, self.finer.resolve())
        self.assertIn("probe_requests", plan.run_kwargs)
        self.assertEqual(list(plan.run_kwargs["probe_requests"]["recorded"][0]["open_ms"]), days)
        # Keep the full but mismatched input alongside both cuts. The
        # extra time column must not waive the same reconstruction check.
        rows[239] = (rows[239][0], 107, 107, 97, 102, 2)
        for partial in (rows, rows[:121] + rows[240:], rows[:180] + rows[181:]):
            with self.subTest(minutes=len(partial)):
                _write_bars(self.finer, partial)
                plan = self.plan()
                self.assertEqual(plan.status, "declared-not-run")
                self.assertIs(plan.run_kwargs, self.kwargs)
                self.assertEqual(plan.ohlcv_path, self.chart)
                self.assertIn(run_strategy._fmt_utc_ms(days[1]), plan.detail)
        _write_bars(self.chart, [(stamp, 100, 107, 97, 101, 120) for stamp in days])
        _write_bars(self.finer, rows)
        self.assertEqual(self.plan().status, "declared-not-run")

    def test_a_daily_bar_without_a_recorded_end_keeps_the_rebuild_check(self) -> None:
        for index, field, delta in ((1, 1, 0.5), (1, 2, 1), (1, 3, -1),
                                    (2, 4, -0.25), (0, 5, 1)):
            with self.subTest(field=field):
                daily = [list(r) for r in self.daily]
                daily[index][field] += delta
                _write_bars(self.chart, daily)
                plan = self.plan()
                self.assertEqual(plan.status, "declared-not-run")
                self.assertIs(plan.run_kwargs, self.kwargs)
                self.assertEqual(plan.ohlcv_path, self.chart)
                name = ("timestamp", "open", "high", "low", "close", "volume")[field]
                self.assertIn(f"has {name} ", plan.detail)

    def test_a_cut_last_bar_uses_only_real_minutes(self) -> None:
        daily, minutes = _daily_rows(4, cut_last_after=180)
        _write_bars(self.chart, daily)
        _write_bars(self.finer, minutes)
        plan = self.plan()
        self.assertEqual(plan.status, "declared")
        # The last served minute precedes the chart close. Repeating the
        # day's extremes would give a working order another chance to fill.
        self.assertNotIn("ohlcv_tail_bar", plan.run_kwargs)
        self.assertEqual(plan.run_kwargs["native_security_feeds"]["1D"]["path"], self.chart)

    def test_a_cut_last_bar_keeps_the_open_check(self) -> None:
        # Move only the first minute of the last day.
        daily, minutes = _daily_rows(4, cut_last_after=180)
        first = next(i for i, m in enumerate(minutes) if m[0] >= daily[-1][0])
        value = list(minutes[first])
        value[1] += 0.125
        minutes[first] = tuple(value)
        _write_bars(self.chart, daily)
        _write_bars(self.finer, minutes)
        plan = self.plan()
        self.assertEqual(plan.status, "declared-not-run")
        self.assertIn("opens at", plan.detail)
        self.assertIs(plan.run_kwargs, self.kwargs)

    def test_missing_days_are_reported_from_the_chart_capture(self) -> None:
        # Day zero predates the captured chart. It must not hide the
        # actual first, interior or last missing day in the diagnostic.
        for missing in (1, 2, 3):
            with self.subTest(missing=missing):
                rows = [m for m in self.minutes if (m[0] - FIRST_DAY) // DAY not in (0, missing)]
                # Include the next day's open so the first missing day
                # decides the message even when the hole is at the end.
                rows.append((FIRST_DAY + 4 * DAY, 105, 105, 105, 105, 1))
                _write_bars(self.finer, rows)
                starts = Captures({self.chart: self.daily[1][0]})
                kwargs = {**self.kwargs, "_feed_starts": starts}
                plan = self.plan(kwargs)
                self.assertEqual(plan.status, "declared-not-run")
                self.assertTrue(plan.detail.startswith(
                    "the finer feed does not rebuild the chart's own daily bars ("), plan.detail)
                stamp = run_strategy._fmt_utc_ms(FIRST_DAY + missing * DAY)
                self.assertIn(f"no finer bar in the daily bar of {stamp}", plan.detail)
                self.assertIs(plan.run_kwargs, kwargs)
                self.assertEqual(plan.ohlcv_path, self.chart)

    def test_only_the_captured_cut_day_counts(self) -> None:
        daily, minutes = _daily_rows(2, cut_last_after=180)
        _write_bars(self.chart, daily)
        _write_bars(self.finer, minutes)
        starts = Captures({self.chart: daily[1][0], self.finer: minutes[-180][0]})
        kwargs = {**self.kwargs, "_feed_starts": starts}
        plan = self.plan(kwargs)
        self.assertEqual(plan.status, "declared-not-run")
        self.assertIn("the finer feed stops inside the chart's one daily bar", plan.detail)
        self.assertIs(plan.run_kwargs, kwargs)

    def test_an_empty_feed_rebuilds_nothing(self) -> None:
        self.finer.write_text("", encoding="utf-8")
        plan = self.plan()
        self.assertEqual(plan.status, "declared-not-run")
        self.assertIn("the finer feed is empty", plan.detail)

    def test_daily_plan_refuses_non_integer_timestamps(self) -> None:
        with self.finer.open("w", encoding="utf-8") as f:
            f.write("timestamp,open,high,low,close,volume\n")
            for row in self.minutes:
                f.write(",".join([f"{float(row[0]):.1f}"] + [str(x) for x in row[1:]]) + "\n")
        # Timestamps must be decimal integers even for whole milliseconds.
        with self.assertRaisesRegex(ValueError, r"line 2: expected a decimal integer timestamp"):
            self.plan()

    def test_a_daily_chart_spelled_in_minutes_is_1d(self) -> None:
        # No script_tf: the chart's bars say 1440 minutes, the calendar's 1D.
        plan = _declared_magnifier_plan({}, self.chart, self.kwargs,
                                        {MAGNIFIER_FEED_ENV: str(self.finer)})
        self.assertEqual(plan.status, "declared")
        self.assertEqual(plan.run_kwargs["script_tf"], "1D")
        self.assertEqual(list(plan.run_kwargs["native_security_feeds"]), ["1D"])

    def test_the_tail_bar_follows_the_loaded_bars(self) -> None:
        bars = (BarC * 2)(BarC(1.0, 2.0, 0.5, 1.5, 3.0, 1000), BarC(1.5, 2.5, 1.0, 2.0, 3.0, 2000))
        out, n = _with_tail_bar(bars, 2, (3000, 2.0, 4.0, 0.25, 3.5, 7.0))
        self.assertEqual(n, 3)
        self.assertEqual([out[i].timestamp for i in range(3)], [1000, 2000, 3000])
        self.assertEqual((out[2].open, out[2].high, out[2].low, out[2].close, out[2].volume),
                         (2.0, 4.0, 0.25, 3.5, 7.0))
        # Not after the last bar: the bars as they were.
        same, n = _with_tail_bar(bars, 2, (2000, 2.0, 4.0, 0.25, 3.5, 7.0))
        self.assertIs(same, bars)
        self.assertEqual(n, 2)


if __name__ == "__main__":
    unittest.main()
