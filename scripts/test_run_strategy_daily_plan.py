#!/usr/bin/env python3
"""Exercise daily magnifier planning using generated CSV files."""

from __future__ import annotations

import hashlib
import tempfile
import unittest
from pathlib import Path

from run_strategy import (MAGNIFIER_FEED_ENV, BarC, Strategy, _declared_magnifier_plan,
                          _with_tail_bar)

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

    def test_the_charts_own_bars_reach_the_engine_in_one_call(self) -> None:
        calls = []

        class Library:
            def strategy_set_chart_bars(self, _state, bars, count):
                calls.append([tuple(getattr(bars[i], name) for name, _ in BarC._fields_)
                              for i in range(count)])
                return 0

        strategy = Strategy.__new__(Strategy)
        strategy.lib = Library()
        strategy._install_magnifier_chart(7, self.plan().run_kwargs["magnifier_chart"])
        self.assertEqual(calls, [[(*prices, stamp) for stamp, *prices in self.daily]])

    def test_a_request_feed_comes_with_the_charts_own_bars(self) -> None:
        hours = [row for row in self.minutes if (row[0] - FIRST_DAY) % (60 * MIN) == 0]
        for timeframe, chart in (("60", hours), ("1D", self.daily)):
            with self.subTest(timeframe=timeframe):
                _write_bars(self.chart, chart)
                plan = _declared_magnifier_plan(
                    {"script_tf": timeframe}, self.chart,
                    {**self.kwargs, "input_tf": timeframe, "script_tf": timeframe,
                     "aux_security_ohlcv_csv": self.finer, "aux_security_input_tf": "1"},
                    {MAGNIFIER_FEED_ENV: str(self.finer)})
                # The orders are filled on the minutes, as without that feed.
                self.assertEqual(plan.status, "declared")
                self.assertEqual(plan.ohlcv_path, self.finer.resolve())
                self.assertEqual(plan.run_kwargs["aux_security_ohlcv_csv"], self.finer)
                # The engine cuts that feed by these bars, and reads the
                # requests of the chart's timeframe from them.
                self.assertEqual(plan.run_kwargs["magnifier_chart"], {
                    "path": str(self.chart.resolve()), "source_file_sha256": _sha(self.chart),
                    "first_ms": chart[0][0], "last_ms": chart[-1][0]})
                self.assertFalse(plan.run_kwargs.get("native_security_feeds"))

    def test_a_chart_of_longer_bars_runs_on_the_1m_feed(self) -> None:
        # Such bars differ in length. Where the run's bound cuts the file, its next
        # bar tells the end; behind the file's last bar the shortest length does.
        opens = [FIRST_DAY, FIRST_DAY + 3 * DAY, FIRST_DAY + 40 * DAY]
        _write_bars(self.chart, [(stamp, *self.daily[0][1:]) for stamp in opens])
        for timeframe, days in (("2D", 2), ("1W", 7), ("2W", 14), ("M", 28), ("3M", 84)):
            for bars, end in ((2, opens[2]), (3, opens[2] + days * DAY)):
                with self.subTest(timeframe=timeframe, bars=bars):
                    plan = _declared_magnifier_plan(
                        {"script_tf": timeframe}, self.chart,
                        {**self.kwargs, "input_tf": timeframe, "script_tf": timeframe,
                         "ohlcv_end_ms": opens[bars - 1]},
                        {MAGNIFIER_FEED_ENV: str(self.finer)})
                    self.assertEqual((plan.status, plan.ohlcv_path),
                                     ("declared", self.finer.resolve()))
                    kw = plan.run_kwargs
                    self.assertEqual((kw["input_tf"], kw["script_tf"], kw["bar_magnifier"]),
                                     ("1", timeframe, True))
                    self.assertEqual((kw["ohlcv_start_ms"], kw["ohlcv_end_ms"]),
                                     (opens[0], end - 1))
                    self.assertIn(f"; 2 of {bars} {timeframe} bars have finer prices", plan.detail)
                    # Its own bars date the chart and serve the requests of its timeframe.
                    held = kw["magnifier_chart"]
                    self.assertEqual((held["first_ms"], held["last_ms"]),
                                     (opens[0], opens[bars - 1]))
                    self.assertEqual(list(kw["native_security_feeds"]), [timeframe])

    def test_a_daily_feed_the_run_installs_is_kept(self) -> None:
        other = {"D": {"path": self.finer, "source_file_sha256": "f" * 64}}
        plan = self.plan({**self.kwargs, "native_security_feeds": other})
        self.assertEqual(plan.status, "declared")
        self.assertEqual(plan.run_kwargs["native_security_feeds"], other)
        self.assertNotIn("daily feed (sha256", plan.detail)

    def test_daily_price_and_volume_differences_keep_the_magnifier(self) -> None:
        for index, field, delta in ((1, 1, 0.5), (1, 2, 1), (1, 3, -1),
                                    (2, 4, -0.25), (0, 5, 1)):
            with self.subTest(field=field):
                daily = [list(r) for r in self.daily]
                daily[index][field] += delta
                _write_bars(self.chart, daily)
                plan = self.plan()
                # Differences in price or volume no longer decline the run.
                self.assertEqual(plan.status, "declared")
                # Covered days still follow the finer feed.
                self.assertEqual(plan.ohlcv_path, self.finer.resolve())
                # The script reads the changed daily values from the chart.
                self.assertEqual(plan.run_kwargs["magnifier_chart"]["source_file_sha256"],
                                 _sha(self.chart))
                # All four days have prices, even when one daily value differs.
                self.assertIn("4 of 4 daily bars have finer prices", plan.detail)

    def test_a_cut_last_bar_keeps_the_chart_close_without_an_extra_minute(self) -> None:
        # The finer feed stops three hours into the last session.
        daily, minutes = _daily_rows(4, cut_last_after=180)
        _write_bars(self.chart, daily)
        _write_bars(self.finer, minutes)
        plan = self.plan()
        self.assertEqual(plan.status, "declared")
        # A made-up minute would let the daily extremes fill orders.
        self.assertNotIn("ohlcv_tail_bar", plan.run_kwargs)
        # The three hours of prices cover the last day too.
        self.assertIn("4 of 4 daily bars have finer prices", plan.detail)
        # The chart supplies the last close even after the minutes stop.
        self.assertEqual(plan.run_kwargs["magnifier_chart"]["last_ms"], daily[-1][0])

    def test_a_cut_last_bar_can_open_before_a_different_hourly_open(self) -> None:
        # Move only the first minute of the last day.
        daily, minutes = _daily_rows(4, cut_last_after=180)
        first = next(i for i, m in enumerate(minutes) if m[0] >= daily[-1][0])
        value = list(minutes[first])
        value[1] += 0.125
        minutes[first] = tuple(value)
        _write_bars(self.chart, daily)
        _write_bars(self.finer, minutes)
        plan = self.plan()
        # A different first minute gives the day a separate opening halt.
        self.assertEqual(plan.status, "declared")
        # The chart still supplies the day's own opening price.
        self.assertEqual(plan.run_kwargs["magnifier_chart"]["path"], str(self.chart.resolve()))
        # The first hour starts at the changed minute price.
        self.assertEqual(plan.ohlcv_path, self.finer.resolve())

    def test_only_the_missing_day_uses_the_daily_path(self) -> None:
        for missing in range(len(self.daily)):
            with self.subTest(missing=missing):
                rows = [m for m in self.minutes if (m[0] - FIRST_DAY) // DAY != missing]
                _write_bars(self.finer, rows)
                plan = self.plan()
                # A day without minutes no longer turns off the whole run.
                self.assertEqual(plan.status, "declared")
                # The other three days still follow their hourly bars.
                self.assertIn("3 of 4 daily bars have finer prices", plan.detail)
                chart = plan.run_kwargs["magnifier_chart"]
                # The chart keeps both ends of the run even if either lacks prices.
                self.assertEqual((chart["first_ms"], chart["last_ms"]),
                                 (self.daily[0][0], self.daily[-1][0]))
                # The engine still needs the prices of the covered days.
                self.assertEqual(plan.ohlcv_path, self.finer.resolve())

    def test_a_single_cut_day_uses_its_available_hours(self) -> None:
        daily, minutes = _daily_rows(1, cut_last_after=180)
        _write_bars(self.chart, daily)
        _write_bars(self.finer, minutes)
        plan = self.plan()
        # A partial day can run without a previous day's closing time.
        self.assertEqual(plan.status, "declared")
        # The available hours count as coverage for the only day.
        self.assertIn("1 of 1 daily bars have finer prices", plan.detail)
        # The daily close comes from the chart without adding a minute.
        self.assertNotIn("ohlcv_tail_bar", plan.run_kwargs)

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
