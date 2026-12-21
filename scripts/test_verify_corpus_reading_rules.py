"""Tests for the corpus grader's source and export readers."""

import csv
import json
import unittest
from datetime import datetime, timezone
from io import StringIO
from pathlib import PurePosixPath
from posixpath import normpath
from zoneinfo import ZoneInfo, ZoneInfoNotFoundError

from verify_corpus import (
    TradePair, _ohlcv_span_ms, align_by_time, analyze_strategy, detect_parity_profile,
    distinct_entry_fill_keys, parse_dt, parse_trades, percentile, tv_tzinfo,
)


class MemoryPath:
    """Serve only in-memory probe files through the grader's path interface."""

    def __init__(self, path, files):
        self.path = path
        self.files = files

    def __truediv__(self, name):
        return MemoryPath(self.path / name, self.files)

    def resolve(self):
        return MemoryPath(PurePosixPath(normpath(self.path)), self.files)

    @property
    def name(self):
        return self.path.name

    @property
    def parent(self):
        return self.path.parent

    def is_file(self):
        return self.path in self.files

    exists = is_file

    def open(self, *, encoding):
        if not self.is_file():
            raise FileNotFoundError(str(self.path))
        return StringIO(self.files[self.path])


def probe(files):
    root = PurePosixPath("/probe")
    return MemoryPath(root, {root / name: contents for name, contents in files.items()})


def trade_tape(*trades, currency=""):
    suffix = f" {currency}" if currency else ""
    tape = StringIO()
    writer = csv.writer(tape)
    writer.writerow(("Trade #", "Type", "Date and time", "Price" + suffix, "Qty",
                     "Net PnL" + suffix, "Signal", "Engine entry incarnation"))
    for n, (entry, exit_time, qty, signal, identity) in enumerate(trades, 1):
        writer.writerow((n, "Entry long", entry, 100, qty, 0, signal, identity))
        writer.writerow((n, "Exit long", exit_time, 101, qty, qty, "close", ""))
    return tape.getvalue()


def feed(*timestamps):
    return "timestamp,open,high,low,close,volume\n" + "".join(
        f"{timestamp},100,101,100,101,1\n" for timestamp in timestamps
    )


def history_bar(chart_minutes, input_clock, lower_clock, slots, points, *, minute=0):
    start = 1_735_689_600_000 + minute * 60_000  # 2025-01-01 00:00 UTC + minute
    end = start + chart_minutes * 60_000
    return dict(chart_open_ms=start, chart_end_ms=end, session="24x7", timezone="UTC",
                required_input_clock=input_clock, actual_input_clock=input_clock,
                lower_clock=lower_clock, path_kind="retained lower" if slots else "chart OHLC only",
                required_slots=slots, actual_slots=slots, required_points=points,
                actual_points=points, bodies=points, available_from_ms=start, available_to_ms=end)


def calendar_bar(clock, start, end, **fields):
    """One calendar chart bar on its own input bar: start and end are (year, month, day) at 00:00 UTC."""
    start_ms, end_ms = (int(datetime(*date, tzinfo=timezone.utc).timestamp()) * 1000 for date in (start, end))
    return dict(history_bar(1, clock, "none", 0, 4), chart_open_ms=start_ms, chart_end_ms=end_ms,
                available_from_ms=start_ms, available_to_ms=end_ms, **fields)


def grade_history(bars, *, reference=None, coverage=True):
    meta = {"tv_trades_csv_tz": "utc", "parity_profile": "strict"}
    if reference is not None:
        meta["tv_history_tick_reference"] = reference
    tape = trade_tape(("2025-01-01 00:00", "2025-01-01 00:01", 1, "L", ""))
    files = {
        "strategy.pine": 'strategy("History", calc_on_every_history_tick = true)',
        "inputs.json": json.dumps(meta),
        "engine_history_tick_coverage.json": json.dumps({"reference": reference, "bars": bars}),
        "tv_trades.csv": tape, "engine_trades.csv": tape,
    }
    if not coverage:
        files.pop("engine_history_tick_coverage.json")
    return analyze_strategy(probe(files))


# Independent entries on one bar at one price: TradingView tells them apart by
# Signal, the engine by incarnation. Every lot earns 1 per unit.
EQUAL_LOTS = ([(5.0, 5.0), (2.0, 2.0)], 0, 0, [0.0, 0.0], [0.0, 0.0], 0.0, 0.0, True, "excellent")


def same_bar_tape(quantities, *, tv, currency=""):
    return trade_tape(*(("2025-01-01 00:00", "2025-01-01 00:15", qty,
                         f"L{qty}" if tv else "", "" if tv else str(n))
                        for n, qty in enumerate(quantities, 1)), currency=currency)


def grade_same_bar_lots(tv_qty, engine_qty, *, currency=""):
    return analyze_strategy(probe({
        "inputs.json": '{"tv_trades_csv_tz":"utc"}',
        "tv_trades.csv": same_bar_tape(tv_qty, tv=True, currency=currency),
        "engine_trades.csv": same_bar_tape(engine_qty, tv=False),
    }))


def lot_grade(result):
    return ([(t.qty, e.qty) for t, e in result.matched], result.count_abs_delta,
            result.distinct_entry_mismatches, result.qty_deltas, result.pnl_deltas,
            percentile(result.qty_deltas, 0.90), result.pnl_p90, result.pnl_ok, result.label)


class ReadingRulesTests(unittest.TestCase):
    def test_history_input_coverage_precedes_trade_files(self):
        reference = {"chart_open_ms": 0, "chart_end_ms": 60000, "session": "24x7",
                     "timezone": "UTC", "required_input_clock": "10s",
                     "required_slots": 6, "required_points": 24}
        for actual_clock, slots, points, kind, reason in (
                ("1m", 0, 4, "chart OHLC only", "missing lower-timeframe feed"),
                ("10s", 5, 20, "partial lower", "incomplete lower-timeframe feed")):
            with self.subTest(clock=actual_clock):
                actual = dict(reference, actual_input_clock=actual_clock, actual_slots=slots,
                              actual_points=points, path_kind=kind, bodies=None, reason=reason,
                              missing_from_ms=0, missing_to_ms=10000 if slots else 60000)
                result = analyze_strategy(probe({
                    "inputs.json": json.dumps({"tv_history_tick_reference": [reference]}),
                    "engine_history_tick_coverage.json": json.dumps({"reference": [reference], "bars": [actual]}),
                }))
                self.assertEqual(result.label, "missing")
                self.assertEqual(result.comparison_status, {"history_ticks": "NOT COMPARED"})
                for field in (reason, "required_input_clock=10s", f"actual_input_clock={actual_clock}",
                              f"lower_slots={slots}/6", "required_points=24", f"actual_points={points}",
                              kind, "bodies=not run", "missing_interval="):
                    self.assertIn(field, result.notes)

    def test_history_unmeasured_print_count(self):
        for slots, count in ((7, 28), (8, 32)):
            with self.subTest(points=count):
                ref = {"chart_open_ms": 0, "chart_end_ms": 900000, "session": "24x7",
                       "timezone": "UTC", "required_input_clock": "1m",
                       "required_slots": slots, "required_points": count}
                run = dict(ref, required_points=count + 1, actual_points=count + 1,
                           actual_slots=slots, actual_input_clock="1m", path_kind="retained lower",
                           available_from_ms=0, available_to_ms=900000, bodies=count + 1)
                result = analyze_strategy(probe({
                    "inputs.json": json.dumps({"tv_history_tick_reference": [ref]}),
                    "engine_history_tick_coverage.json": json.dumps({"reference": [ref], "bars": [run]}),
                }))
                self.assertEqual(result.label, "missing")
                self.assertEqual(result.comparison_status, {"history_ticks": "NOT COMPARED"})
                self.assertIn(f"required_points={count}", result.notes)
                self.assertIn(f"actual_points={count + 1}", result.notes)

    def test_history_without_reference_grades_trades_on_measured_grids(self):
        for grid, bars in (
            ("plain", [history_bar(1, "1m", "none", 0, 4)]),
            # Derived from rule 1 and rule 24 (machine play); no TradingView reading
            ("one minute", [dict(history_bar(1, "10s", "10s", 6, 24), actual_input_clock="5s")]),
            # Kept at the earlier value: no TradingView reading yet.
            # These two fixtures do not include the boundary prices.
            ("quarter hours", [history_bar(15, "1m", "2m", 7, 29),
                               history_bar(15, "1m", "2m", 8, 33, minute=15)]),
        ):
            with self.subTest(grid=grid):
                result = grade_history(bars)
                self.assertEqual((result.label, result.matched_count), ("excellent", 1))

    def test_history_without_reference_grades_calendar_charts(self):
        # Derived from rule 1 and rule 24 (machine play); no TradingView reading
        # Each supplied chart bar has four prices. The trade grade comes from the two tapes.
        for chart, bars in (
            ("daily", [calendar_bar("1D", (2025, 1, day), (2025, 1, day + 1)) for day in (1, 2, 3)]),
            ("weekly", [calendar_bar("1W", (2024, 12, 30), (2025, 1, 6))]),
            ("monthly", [calendar_bar("1M", (2025, 1, 1), (2025, 2, 1))]),
        ):
            with self.subTest(chart=chart):
                result = grade_history(bars)
                self.assertEqual((result.label, result.matched_count), ("excellent", 1))

    def test_history_calendar_clock_mismatch_is_not_compared(self):
        for required, actual in (("1D", "1W"), ("1D", "1m"), ("1m", "1M")):
            with self.subTest(required=required, actual=actual):
                bar = calendar_bar(required, (2025, 1, 1), (2025, 1, 2), actual_input_clock=actual)
                result = grade_history([bar])
                self.assertEqual((result.label, result.matched_count), ("excellent", 1))
                self.assertEqual(result.comparison_status, {"history_ticks": "NOT COMPARED"})
                self.assertIn("input coverage differs", result.notes)

    def test_history_without_reference_or_coverage_grades_by_base_rules(self):
        result = grade_history(None, coverage=False)
        # Kept at the earlier value: no TradingView reading yet.
        self.assertEqual((result.label, result.matched_count), ("excellent", 1))

    def test_history_reference_without_coverage_is_not_compared(self):
        result = grade_history(None, reference=[history_bar(1, "1m", "none", 0, 4)], coverage=False)
        self.assertEqual((result.label, result.matched_count), ("excellent", 1))
        self.assertEqual(result.comparison_status, {"history_ticks": "NOT COMPARED"})
        self.assertIn("missing history coverage or reference", result.notes)

    def test_history_without_reference_rejects_unmeasured_grids(self):
        for grid in ((2, "10s", "10s", 6, 24), (1, "10s", "5s", 6, 24),
                     (15, "2m", "2m", 7, 29), (15, "1m", "2m", 7, 28)):
            with self.subTest(grid=grid):
                result = grade_history([history_bar(*grid)])
                self.assertEqual((result.label, result.matched_count), ("excellent", 1))
                self.assertEqual(result.comparison_status, {"history_ticks": "NOT COMPARED"})
                self.assertIn("unmeasured input shape", result.notes)

    def test_history_without_reference_requires_every_body(self):
        result = grade_history([dict(history_bar(1, "1m", "none", 0, 4), bodies=3)])
        self.assertEqual((result.label, result.matched_count), ("excellent", 1))
        self.assertEqual(result.comparison_status, {"history_ticks": "NOT COMPARED"})
        for detail in ("execution count", "required_points=4", "actual_points=4", "bodies=3"):
            self.assertIn(detail, result.notes)

    def test_history_without_reference_reports_missing_lower_feed(self):
        first = history_bar(1, "10s", "10s", 6, 24)
        second = history_bar(1, "10s", "10s", 6, 24, minute=1)
        second.update(actual_input_clock="1m", actual_slots=0, actual_points=4,
                      bodies=None, path_kind="chart OHLC only", reason="missing lower-timeframe feed",
                      missing_from_ms=second["chart_open_ms"], missing_to_ms=second["chart_end_ms"])
        result = grade_history([first, second])
        self.assertEqual((result.label, result.matched_count), ("excellent", 1))
        self.assertEqual(result.comparison_status, {"history_ticks": "NOT COMPARED"})
        for detail in (f"bar={second['chart_open_ms']} NOT COMPARED: missing lower-timeframe feed",
                       "required_input_clock=10s", "actual_input_clock=1m", "lower_slots=0/6",
                       "required_points=24", "actual_points=4", "bodies=not run",
                       f"missing_interval=[{second['chart_open_ms']},{second['chart_end_ms']})"):
            self.assertIn(detail, result.notes)

    def test_history_reference_without_quotes_grades_trades(self):
        bar = history_bar(1, "1m", "none", 0, 4)
        bar["observations"] = [[1, 100], [2, 99], [3, 102], [4, 101]]
        reference = [{"chart_open_ms": bar["chart_open_ms"], "chart_end_ms": bar["chart_end_ms"],
                      "session": "24x7", "timezone": "UTC", "required_input_clock": "1m",
                      "required_slots": 0, "required_points": 4}]
        result = grade_history([bar], reference=reference)
        # Kept at the earlier value: no TradingView reading yet.
        self.assertEqual((result.label, result.matched_count), ("excellent", 1))

    def test_history_missing_observations_keeps_trade_match(self):
        bar = history_bar(1, "1m", "none", 0, 4)
        reference = dict(bar, quotes=[1, 2, 3, 4])
        result = grade_history([bar], reference=[reference])
        self.assertEqual((result.label, result.matched_count, result.coverage),
                         ("excellent", 1, 1.0))
        self.assertEqual(result.comparison_status, {"history_ticks": "NOT COMPARED"})
        row = result.report_row()
        self.assertEqual(row["comparisonStatus"], result.comparison_status)
        self.assertIn(f"history_ticks NOT COMPARED: bar={bar['chart_open_ms']} NOT COMPARED: "
                      "ordered quotes; required=4; actual=unavailable", row["notes"])

    def test_history_measured_quote_mismatch_stops_trade_grading(self):
        bar = history_bar(1, "1m", "none", 0, 4)
        reference = dict(bar, quotes=[1, 2, 3, 4])
        bar["observations"] = [[1, 1], [2, 2], [3, 3], [4, 5]]
        result = grade_history([bar], reference=[reference])
        self.assertEqual((result.label, result.matched_count), ("FAIL", 0))
        self.assertIn("execution=4 FAIL: required_quote=4; actual_quote=5", result.notes)
        self.assertNotIn("comparisonStatus", result.report_row())

    def test_profile_scan_ignores_string_literals_and_comparisons(self):
        cases = (
            ('strategy.exit("ordinary", limit=101)', "strict"),
            ("// trail_points=1\n/* trail_offset=2 */", "strict"),
            ('// a comment\nstrategy.exit("trail", trail_price = 101)', "production"),
            ('strategy("trail_points=1")', "strict"),
            ("if trail_points == 1\n    strategy.close('L')", "strict"),
            ("int TRAIL_POINTS = 1", "strict"),
            (r'strategy("an escaped \" quote: trail_offset=1")', "strict"),
            ("""strategy('trail_price=1')""", "strict"),
            ('strategy("""a " quote: trail_points=1 " inside""")', "strict"),
            ('strategy.exit("https://x", trail_points=1)', "production"),
            ('strategy.exit("/*", trail_offset=1) // */', "production"),
            ('switch exit_mode\n    trail_points => strategy.close("L")', "strict"),
            ("f(trail_offset) => trail_offset", "strict"),
            ('strategy.exit("trail", trail_points = 10)', "production"),
            ("trail_price := x", "production"),
            ("trail_points >= 2", "strict"),
        )
        for source, expected in cases:
            with self.subTest(source=source):
                self.assertEqual(detect_parity_profile(source), expected)

    def test_slashless_chart_zone_resolves_to_utc(self):
        for name in ("Japan", "Asia/Kolkata", "America/New_York"):
            try:
                ZoneInfo(name)
            except ZoneInfoNotFoundError:
                self.fail(f"NOT COMPARED: time zone data unavailable for {name}")
        midnight = datetime(2025, 1, 1, tzinfo=timezone.utc)
        cases = (
            ({}, "2025-01-01 08:00", midnight),
            ({"tv_trades_csv_tz": "  "}, "2025-01-01 08:00", midnight),
            ({"tv_trades_csv_tz": " utc "}, "2025-01-01 00:00", midnight),
            ({"tv_trades_csv_tz": "Asia/Kolkata"}, "2025-01-01 05:30", midnight),
            ({"tv_trades_csv_tz": "America/New_York"}, "2025-01-01 09:00",
             midnight.replace(hour=14)),
            ({"tv_trades_csv_tz": "America/New_York"}, "2025-07-01 09:00",
             midnight.replace(month=7, hour=13)),
            ({"tv_trades_csv_tz": "Japan"}, "2025-01-01 09:00", midnight),
        )
        for metadata, wall_time, utc in cases:
            with self.subTest(metadata=metadata, wall_time=wall_time):
                self.assertEqual(parse_dt(wall_time, tv_tzinfo(metadata)), int(utc.timestamp()))

        with self.subTest(case="same-bar pair"):
            result = analyze_strategy(probe({
                "inputs.json": '{"tv_trades_csv_tz":"Japan"}',
                "tv_trades.csv": trade_tape(
                    ("2025-01-01 09:00", "2025-01-01 09:15", 1, "L", "")),
                "engine_trades.csv": trade_tape(
                    ("2025-01-01 00:00", "2025-01-01 00:15", 1, "", "41")),
            }))
            self.assertEqual((result.tv_raw_count, result.eng_raw_count), (1, 1))
            self.assertEqual(result.matched_count, 1)
            utc_entry = int(midnight.timestamp())
            self.assertEqual([(t.entry_time, e.entry_time) for t, e in result.matched],
                             [(utc_entry, utc_entry)])

        with self.subTest(case="unknown name"):
            with self.assertRaisesRegex(ValueError, "tv_trades_csv_tz.*Asia/Taipeii"):
                tv_tzinfo({"tv_trades_csv_tz": "Asia/Taipeii"})

    def test_distinct_signals_preserve_trailing_space(self):
        entry, exit_time = "2025-01-01 00:00", "2025-01-01 00:15"
        entry_key = (int(datetime(2025, 1, 1, tzinfo=timezone.utc).timestamp()),
                     100, "long")
        engine = trade_tape((entry, exit_time, 1, "", "41"))
        for signal, keys, counts in (
            ("L", set(), (1, 1, 0, 0)),
            ("L ", {entry_key}, (2, 1, 1, 1)),
        ):
            with self.subTest(second_signal=signal):
                root = probe({
                    "inputs.json": '{"tv_trades_csv_tz":"utc"}',
                    "tv_trades.csv": trade_tape(
                        (entry, exit_time, 0.5, "L", ""),
                        (entry, exit_time, 0.5, signal, "")),
                    "engine_trades.csv": engine,
                })
                tv = parse_trades(root / "tv_trades.csv", tz=timezone.utc)
                self.assertEqual(len(tv), 2)
                result = analyze_strategy(root)
                self.assertEqual(result.matched_count, 1)
                self.assertEqual((result.tv_gate_count, result.eng_gate_count,
                                  result.count_abs_delta, result.distinct_entry_mismatches),
                                 counts)
                self.assertEqual(distinct_entry_fill_keys(tv), keys)

    def test_same_bar_lots_listed_alike_pair_equal_quantities(self):
        self.assertEqual(lot_grade(grade_same_bar_lots((5, 2), (5, 2))), EQUAL_LOTS)

    def test_same_bar_lots_listed_crosswise_pair_by_quantity(self):
        crossed = lot_grade(grade_same_bar_lots((5, 2), (2, 5)))
        self.assertEqual(crossed, EQUAL_LOTS)
        self.assertEqual(crossed, lot_grade(grade_same_bar_lots((5, 2), (5, 2))))

    def test_same_bar_lots_at_two_prices_pair_by_price_first(self):
        def lot(price, qty):
            return TradePair("long", 0, price, 900, price + 1, qty, qty)

        tv = [lot(100, 5), lot(100.1, 2)]
        engine = [lot(100.1, 5), lot(100, 2)]
        self.assertEqual(align_by_time(tv, engine), [(tv[0], engine[1]), (tv[1], engine[0])])

    def test_price_currency_label_is_not_read(self):
        parsed, graded = {}, {}
        for currency in ("NONE", "USD"):
            root = probe({"tv_trades.csv": same_bar_tape((5, 2), tv=True, currency=currency)})
            parsed[currency] = parse_trades(root / "tv_trades.csv", tz=timezone.utc)
            graded[currency] = lot_grade(grade_same_bar_lots((5, 2), (2, 5), currency=currency))
        self.assertEqual([(t.qty, t.entry_price, t.exit_price, t.pnl) for t in parsed["NONE"]],
                         [(5.0, 100.0, 101.0, 5.0), (2.0, 100.0, 101.0, 2.0)])
        self.assertEqual(parsed["NONE"], parsed["USD"])
        self.assertEqual(graded["NONE"], graded["USD"])

    def test_historical_epoch_milliseconds_are_not_scaled_as_seconds(self):
        interval = 15 * 60
        for year, units_per_second in (
            (2025, 1), (2025, 1000), (2000, 1), (1960, 1),
            (2000, 1000), (1960, 1000),
        ):
            with self.subTest(year=year, units_per_second=units_per_second):
                start = int(datetime(year, 1, 1, tzinfo=timezone.utc).timestamp())
                end = start + interval
                root = probe({"ohlcv.csv": feed(start * units_per_second,
                                               end * units_per_second)})
                self.assertEqual(_ohlcv_span_ms(root),
                                 (start * 1000, end * 1000, interval * 1000))

    def test_trim_uses_the_declared_chart_feed(self):
        day = int(datetime(2025, 1, 1, tzinfo=timezone.utc).timestamp()) * 1000
        hour = 60 * 60 * 1000
        next_day = day + 24 * hour
        files = {
            "tv_trades.csv": trade_tape(
                ("2025-01-01 01:00", "2025-01-01 02:00", 1, "L", "")),
            "engine_trades.csv": trade_tape(
                ("2025-01-01 01:00", "2025-01-01 02:00", 1, "", "41")),
            "ohlcv.csv": feed(*(next_day + n * hour for n in range(4))),
            "feeds/prices.csv": feed(*(day + n * hour for n in range(4))),
            "/feeds/prices.csv": feed(*(day + n * hour for n in range(5))),
        }
        cases = (
            ({}, (next_day + hour, next_day + 2 * hour), (0, 0)),
            ({"ohlcv_csv": "feeds/prices.csv"}, (day + hour, day + 2 * hour), (1, 1)),
            ({"ohlcv_csv": "/feeds/prices.csv"}, (day + hour, day + 3 * hour), (1, 1)),
        )
        for metadata, bounds, gated in cases:
            with self.subTest(metadata=metadata):
                files["inputs.json"] = json.dumps(
                    {"tv_trades_csv_tz": "utc", "trim_bars": 1, **metadata})
                result = analyze_strategy(probe(files))
                self.assertEqual((result.tv_raw_count, result.eng_raw_count,
                                  result.matched_count), (1, 1, 1))
                self.assertEqual(result.bounds, bounds)
                self.assertEqual((result.tv_gate_count, result.eng_gate_count), gated)

    def test_declared_bar_interval_takes_precedence(self):
        day = int(datetime(2025, 1, 1, tzinfo=timezone.utc).timestamp()) * 1000
        minute = 60 * 1000
        files = {
            "tv_trades.csv": trade_tape(
                ("2025-01-01 00:15", "2025-01-01 00:30", 1, "early", ""),
                ("2025-01-01 01:00", "2025-01-01 01:15", 1, "middle", "")),
            "engine_trades.csv": trade_tape(
                ("2025-01-01 00:15", "2025-01-01 00:30", 1, "", "41"),
                ("2025-01-01 01:00", "2025-01-01 01:15", 1, "", "42")),
            "ohlcv.csv": feed(*(day + n * minute for n in (0, 30, 60, 120, 180))),
        }
        for metadata, pad, gated in (
            ({}, 30, 1),
            ({"bar_ms": 15 * minute}, 15, 2),
        ):
            with self.subTest(metadata=metadata):
                files["inputs.json"] = json.dumps(
                    {"tv_trades_csv_tz": "utc", "trim_bars": 1, **metadata})
                result = analyze_strategy(probe(files))
                self.assertEqual((result.tv_raw_count, result.eng_raw_count,
                                  result.matched_count), (2, 2, 2))
                self.assertEqual(result.bounds, (day + pad * minute,
                                                 day + (180 - pad) * minute))
                self.assertEqual((result.tv_gate_count, result.eng_gate_count,
                                  result.gating_matched_count), (gated, gated, gated))


if __name__ == "__main__":
    unittest.main()
