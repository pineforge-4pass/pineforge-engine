"""Check which logical trades contribute to the corpus grade."""

import csv
import json
import tempfile
import unittest
from contextlib import redirect_stdout
from dataclasses import replace
from datetime import datetime, timezone
from io import StringIO
from pathlib import Path

from test_verify_corpus_count_rule import _checked_path
from test_verify_corpus_same_bar import START, trade
from verify_corpus import _print_verification, analyze_strategy


def write_trades(path, rows, *, tv):
    def stamp(seconds):
        return datetime.fromtimestamp(seconds, timezone.utc).strftime("%Y-%m-%d %H:%M")

    with path.open("x", encoding="utf-8", newline="") as stream:
        writer = csv.writer(stream)
        writer.writerow(("Trade #", "Type", "Date and time", "Price", "Qty", "Net PnL",
                         "Signal" if tv else "Engine range-end"))
        for n, row in enumerate(rows, 1):
            writer.writerow((n, "Entry " + row.direction, stamp(row.entry_time), row.entry_price,
                             row.qty, row.pnl, row.entry_signal if tv else ""))
            mark = ("Open" if tv else "open") if row.open_mark else ""
            writer.writerow((n, "Exit " + row.direction, stamp(row.exit_time), row.exit_price,
                             row.qty, row.pnl, mark))


def analyze(tv, engine, *, trim=0, bars=(), served_range_ms=None, metrics=None,
            **metadata):
    with tempfile.TemporaryDirectory(dir=_checked_path(Path.cwd())) as tmp:
        files = {name: _checked_path(Path(tmp) / name) for name in (
            "inputs.json", "strategy.pine", "tv_trades.csv", "engine_trades.csv",
            "ohlcv.csv", "data.csv", "candles.csv", "metrics.json",
        )}
        print("Grader fixture paths:", *files.values(), sep="\n", flush=True)
        meta = {"tv_trades_csv_tz": "utc", "trim_bars": trim, **metadata}
        if served_range_ms is not None:
            meta["tv_served_range_ms"] = served_range_ms
        if metrics is not None:
            files["metrics.json"].write_text(json.dumps(metrics), encoding="utf-8")
        files["inputs.json"].write_text(json.dumps(meta), encoding="utf-8")
        if bars:
            with files["ohlcv.csv"].open("x", encoding="utf-8") as stream:
                stream.write("timestamp,open\n")
                for minute in bars:
                    stream.write(f"{START + 60 * minute},100\n")
        write_trades(files["tv_trades.csv"], tv, tv=True)
        write_trades(files["engine_trades.csv"], engine, tv=False)
        return analyze_strategy(Path(tmp))


class TradePoolTests(unittest.TestCase):
    def test_closed_sibling_remains_in_coverage(self):
        closed = replace(trade(0), qty=0.5, entry_signal="A")
        mark = replace(trade(0, mark=True), qty=0.5, exit_price=102, entry_signal="A")
        for name, fragments, deals, missed in (
            ("wholly open", [mark, mark], 1, 0),
            ("closed sibling", [closed, replace(mark, entry_signal="B")], 2, 1),
            ("partly closed", [closed, mark], 1, 1),
        ):
            with self.subTest(name=name):
                tv = [*fragments, *(trade(15 * i) for i in range(1, 7))]
                r = analyze(tv, [trade(15 * i) for i in range(1, 7)])
                self.assertEqual((r.tv_raw_count, r.eng_raw_count), (6 + deals, 6))
                self.assertEqual((r.matched_count, r.open_mark_pairs, r.count_abs_delta), (6, 0, 0))
                self.assertEqual((r.coverage_tv_count, r.unmatched_total, r.coverage),
                                 (6 + missed, missed, 6 / (6 + missed)))

    def test_no_alignment_reports_the_gated_pools(self):
        bars = range(0, 90, 15)
        tv = [trade(m) for m in bars]
        shorts = [trade(m, direction="short") for m in bars]
        for name, rows, engine, eng_inside, closed in (
            ("opposite directions", tv, shorts, 4, 4),
            ("one engine row inside", tv, [shorts[0], shorts[2], shorts[5]], 1, 4),
            ("only TV, one still open", [*tv[:2], trade(30, mark=True), *tv[3:]], [], 0, 3),
        ):
            with self.subTest(name=name):
                r = analyze(rows, engine, trim=1, bars=bars)  # Keep minutes 15 through 60.
                self.assertTrue(r.tv_exists and r.eng_exists and r.no_aligned_trades)
                self.assertEqual((r.tv_raw_count, r.eng_raw_count), (6, len(engine)))
                self.assertEqual((r.tv_count, r.eng_count, r.matched_count), (6, len(engine), 0))
                self.assertEqual((r.label, r.grading_policy), ("minimal", None))
                self.assertEqual((r.tv_gate_count, r.eng_gate_count), (4, eng_inside))
                self.assertEqual((r.count_abs_delta, r.gross_unmatched_count, r.net_count_abs_delta),
                                 (4 + eng_inside, 4 + eng_inside, 4 - eng_inside))
                self.assertEqual((r.count_delta, r.count_ok), ((4 + eng_inside) / 4, False))
                self.assertEqual((r.coverage_tv_count, r.unmatched_total, r.coverage),
                                 (closed, closed, 0.0))
                self.assertEqual((r.gating_matched_count, r.unmatched_in_window), (0, 4))
                self.assertEqual((r.trim_bars, r.warmup_bars), (1, 0))
                self.assertEqual(r.bounds, ((START + 15 * 60) * 1000, (START + 60 * 60) * 1000))

    def test_exterior_pairs_do_not_count_toward_interior_coverage(self):
        bars = range(0, 90, 15)
        tv = [trade(m) for m in bars]
        for interior_side, pairs, tier in (("long", 2, "excellent"), ("short", 0, "weak")):
            with self.subTest(interior_side=interior_side):
                engine = [trade(m, direction=interior_side if m in (30, 45) else "long")
                          for m in bars]
                r = analyze(tv, engine, trim=2, bars=bars)
                self.assertEqual((r.tv_gate_count, r.eng_gate_count, r.coverage_tv_count), (2, 2, 2))
                self.assertEqual(r.matched_count, 4 + pairs)
                self.assertEqual(r.count_abs_delta, 2 * (2 - pairs))
                self.assertEqual(r.gating_matched_count, pairs)
                self.assertEqual((r.coverage, r.unmatched_total, r.unmatched_in_window),
                                 (pairs / 2, 2 - pairs, 2 - pairs))
                self.assertEqual(r.label, tier)

    def test_mark_only_interior_excludes_exterior_close_metrics(self):
        bars = range(0, 105, 15)  # Trimming two bars keeps minutes 30 through 60.
        for name, mark in (("inside close", False), ("inside mark", True), ("exterior FIFO", True)):
            with self.subTest(name=name):
                tv = [trade(0), trade(15), trade(75), trade(90), trade(90, price=110)]
                engine = [replace(t, exit_price=t.exit_price + 4, pnl=5) for t in tv]
                if name == "exterior FIFO":
                    # The minute-zero entry splits its close; the second half
                    # closes with the minute-15 entry. Both tapes agree on it.
                    first = replace(tv[0], qty=0.5, pnl=0.5)
                    tv[:1] = [first, replace(first, exit_time=tv[1].exit_time)]
                    engine = [replace(t, entry_price=t.entry_price + 0.01) for t in tv]
                r = analyze([*tv, trade(45, mark=mark)], [*engine, trade(45, mark=mark)],
                            trim=2, bars=bars)
                self.assertEqual((r.matched_count, r.open_mark_pairs, r.gating_matched_count),
                                 (6, int(mark), 1))
                self.assertEqual((r.count_abs_delta, r.coverage_tv_count, r.coverage), (0, 1, 1.0))
                exterior = [(t.entry_price, e.entry_price, t.pnl, e.pnl) for t, e in r.matched
                            if t.entry_time == START + 75 * 60]
                self.assertEqual(exterior, [(100, 100.01, 1, 1)] if name == "exterior FIFO"
                                 else [(100, 100, 1, 5)])
                row = r.report_row()
                self.assertEqual(row["metric_observations"],
                                 {"entry": 1, "exit": int(not mark), "pnl": int(not mark)})
                self.assertEqual(row["entry_p100"], 0.0)
                self.assertEqual((row["exit_p100"], row["pnl_p100"]),
                                 (None, None) if mark else (0.0, 0.0))
                self.assertEqual(r.label, "excellent")


def served_range_ms(first_minute, last_minute):
    return {"from": (START + first_minute * 60) * 1000, "to": (START + last_minute * 60) * 1000}


class ServedRangePoolTests(unittest.TestCase):
    last_match = 12 * 24 * 60  # Minutes from the first matched entry.

    def setUp(self):
        self.tv = [trade(0), trade(self.last_match)]

    def test_grade_accounts_for_early_entries_on_each_tape(self):
        at_start = trade(10 * 60)
        early = replace(trade(9 * 60), exit_time=at_start.exit_time)
        engine = [early, at_start]
        for reference, omitted in (([at_start], ["engine"]), (engine, ["reference", "engine"])):
            with self.subTest(omitted=omitted):
                result = analyze(reference, engine, served_range_ms=served_range_ms(9 * 60, 11 * 60),
                                 metrics={"range": {"requested": served_range_ms(10 * 60, 11 * 60)}})
                self.assertEqual((result.tv_raw_count, result.eng_raw_count, result.count_abs_delta),
                                 (1, 1, 0))
                self.assertEqual([(tv.entry_time, eng.entry_time) for tv, eng in result.matched],
                                 [(at_start.entry_time, at_start.entry_time)])
                self.assertEqual(result.notes.count("entry before the list start"), len(omitted))
                for side in omitted:
                    self.assertIn(f"{side}: entry before the list start, entry=2025-01-01 09:00 UTC",
                                  result.notes)

    # Keep a fill at the asked start, even if earlier lots exit with it.
    def test_both_lists_use_the_requested_start_before_the_served_start(self):
        visible = trade(0)
        earlier = replace(trade(-1), exit_time=visible.exit_time)
        served = served_range_ms(-1440, 1440)
        asked = served_range_ms(0, 1440)
        engine = [trade(-1440), earlier, visible]
        for metrics in ({"wsProvenance": {"requestedRange": asked}},
                        {"rangeProvenance": {"requestedRange": asked}},
                        {"range": {"requested": asked}},
                        {"from": "2025-01-01", "to": "2025-01-02"}):
            with self.subTest(metrics=metrics):
                result = analyze([earlier, visible], engine, served_range_ms=served, metrics=metrics)
                self.assertEqual((result.tv_raw_count, result.eng_raw_count,
                                  result.matched_count, result.count_abs_delta), (1, 1, 1, 0))
                self.assertEqual(result.matched[0][0].entry_time, visible.entry_time)
        whole = analyze([visible], engine, served_range_ms=served)
        self.assertEqual((whole.eng_count, whole.count_abs_delta), (3, 2))

        for recorded, requested, kept in ((asked, served, 3), (None, asked, 1), (asked, None, 1)):
            with self.subTest(served=recorded, asked=requested):
                metrics = {"range": {"requested": requested}} if requested else None
                result = analyze(engine, engine, served_range_ms=recorded, metrics=metrics)
                self.assertEqual((result.tv_raw_count, result.eng_raw_count,
                                  result.matched_count), (kept, kept, kept))

    def test_only_the_producer_can_cut_exits_and_each_removal_is_reported(self):
        early, at_end, later = trade(15, 60), trade(45, 70), trade(60, 80)
        mark = trade(30, 90, mark=True)
        rows = [early, at_end, later, mark]
        for end, declared, kept, marks in ((60, None, 4, 1), (120, None, 4, 1),
                                           (60, 120, 3, 0), (121, 60, 1, 0)):
            with self.subTest(end=end, declared=declared):
                extra = {} if declared is None else {"tv_trades_cut_end_ms": (START + declared * 60) * 1000}
                result = analyze(rows, rows, served_range_ms=served_range_ms(0, 120),
                                 metrics={"wsProvenance": {"requestedRange": served_range_ms(15, end)}},
                                 **extra)
                self.assertEqual((result.tv_raw_count, result.eng_raw_count, result.matched_count,
                                  result.open_mark_pairs, result.count_abs_delta), (kept, kept, kept, marks, 0))
                self.assertEqual(result.report_row()["cut_by_list_end_count"], 2 * (len(rows) - kept))
                output = StringIO()
                with redirect_stdout(output):
                    _print_verification(result)
                if declared is None:
                    self.assertNotIn("cut by the list's own end", output.getvalue())
                else:
                    self.assertIn(f"cut by the list's own end, {2 * (len(rows) - kept)}", output.getvalue())
                for t in rows[kept:]:
                    entry = datetime.fromtimestamp(t.entry_time, timezone.utc)
                    exit_ = datetime.fromtimestamp(t.exit_time, timezone.utc)
                    for side in ("reference", "engine"):
                        self.assertIn(f"{side}: exit at or after the declared end, "
                                      f"entry={entry:%Y-%m-%d %H:%M} UTC exit={exit_:%Y-%m-%d %H:%M} UTC",
                                      output.getvalue())

    def test_cut_end_requires_an_integer(self):
        for invalid in (True, False, None, 1.5, "1000"):
            with self.subTest(value=invalid), self.assertRaisesRegex(
                    ValueError, "NOT COMPARED: tv_trades_cut_end_ms"):
                analyze([], [], tv_trades_cut_end_ms=invalid)

    def test_cut_end_without_ranges_reports_excluded_rows_without_matches(self):
        last = trade(45, 70)
        result = analyze([], [last], tv_trades_cut_end_ms=last.exit_time * 1000)
        self.assertEqual((result.eng_count, result.cut_by_list_end_count), (0, 1))
        output = StringIO()
        with redirect_stdout(output):
            _print_verification(result)
        self.assertIn("cut by the list's own end, 1", output.getvalue())

    def assert_extra_counts(self, extra_minute, *, first_served):
        span = served_range_ms(first_served, self.last_match + 60)
        before = analyze(self.tv, self.tv, served_range_ms=span)
        after = analyze(self.tv, [*self.tv, trade(extra_minute)], served_range_ms=span)
        for r, engine_size in ((before, 2), (after, 3)):
            self.assertEqual((r.tv_raw_count, r.eng_raw_count, r.gating_matched_count),
                             (2, engine_size, 2), "NOT COMPARED: expected both tapes and two pairs")
        self.assertEqual((before.count_abs_delta, after.count_abs_delta), (0, 1))
        self.assertEqual((before.eng_gate_count - before.gating_matched_count,
                          after.eng_gate_count - after.gating_matched_count), (0, 1))
        self.assertEqual((before.count_ok, after.count_ok), (True, False))

    def test_before_first_tv_trade(self):
        # The extra opens five days into the served range, six days before the first pair.
        self.assert_extra_counts(-6 * 24 * 60, first_served=-11 * 24 * 60)

    def test_just_inside_W(self):
        # The first served bar itself is eligible, half an hour before the first pair.
        self.assert_extra_counts(-30, first_served=-30)

    def test_served_tail_stops_before_recorded_end(self):
        last = self.last_match
        span = served_range_ms(-30, last + 90)
        # An entry inside W counts; entries outside either end stay clipped.
        engine = [*self.tv, trade(last + 60), trade(-31), trade(last + 91)]
        r = analyze(self.tv, engine, served_range_ms=span)
        self.assertEqual((r.eng_count, r.eng_gate_count, r.count_abs_delta),
                         (3, 3, 1))

    def test_served_end_bar_engine_entry_is_an_extra(self):
        to_minute = 24 * 60
        bars = range(0, to_minute + 15, 15)
        span = served_range_ms(0, to_minute)
        r = analyze(
            [trade(0), trade(12 * 60)],
            [trade(0), trade(12 * 60), trade(to_minute)],
            bars=bars,
            served_range_ms=span,
        )
        # expectation corrected: (2, 2, 2, 0, True) -> (2, 3, 3, 1, False), because the
        # served range includes its last bar: an engine entry there is an extra.
        self.assertEqual((r.tv_count, r.eng_count, r.eng_gate_count,
                          r.count_abs_delta, r.count_ok),
                         (2, 3, 3, 1, False))

    def test_served_end_bar_tradingview_entry_is_missing(self):
        to_minute = 24 * 60
        bars = range(0, to_minute + 15, 15)
        span = served_range_ms(0, to_minute)
        r = analyze(
            [trade(0), trade(12 * 60), trade(to_minute)],
            [trade(0), trade(12 * 60)],
            bars=bars,
            served_range_ms=span,
        )
        # expectation corrected: (2, 2, 2, 0, True) -> (3, 3, 2, 1, False), because the
        # served range includes its last bar: a TradingView entry there is a missing trade.
        self.assertEqual((r.tv_count, r.tv_gate_count, r.eng_count,
                          r.count_abs_delta, r.count_ok),
                         (3, 3, 2, 1, False))

    def test_pair_on_served_end_bar_is_matched_and_covered(self):
        to_minute = 24 * 60
        both = [trade(0), trade(12 * 60), trade(to_minute)]
        bars = range(0, to_minute + 15, 15)
        r = analyze(both, both, bars=bars, served_range_ms=served_range_ms(0, to_minute))
        unrecorded = analyze(both, both, bars=bars)
        self.assertEqual((r.matched_count, r.gating_matched_count, r.tv_count, r.eng_count),
                         (3, 3, 3, 3))
        self.assertEqual((r.count_ok, r.coverage_ok), (True, True))
        self.assertEqual((r.coverage, r.coverage_tv_count),
                         (unrecorded.coverage, unrecorded.coverage_tv_count))

    def test_entry_before_served_end_stays_an_extra(self):
        to_minute = 24 * 60
        bars = range(0, to_minute + 15, 15)
        span = served_range_ms(0, to_minute)
        r = analyze(
            [trade(0), trade(12 * 60)],
            [trade(0), trade(12 * 60), trade(to_minute - 15)],
            bars=bars,
            served_range_ms=span,
        )
        self.assertEqual((r.eng_count, r.eng_gate_count, r.count_abs_delta,
                          r.count_ok),
                         (3, 3, 1, False))

    def assert_missing_counts(self, tv_minute, *, served):
        span = served_range_ms(*served)
        before = analyze(self.tv, self.tv, served_range_ms=span)
        after = analyze([*self.tv, trade(tv_minute)], self.tv, served_range_ms=span)
        for r, tv_size in ((before, 2), (after, 3)):
            self.assertEqual((r.tv_raw_count, r.eng_raw_count, r.gating_matched_count),
                             (tv_size, 2, 2), "NOT COMPARED: expected both tapes and two pairs")
        self.assertEqual((before.count_abs_delta, after.count_abs_delta), (0, 1))
        self.assertEqual((before.tv_gate_count - before.gating_matched_count,
                          after.tv_gate_count - after.gating_matched_count), (0, 1))
        self.assertEqual((before.count_ok, after.count_ok), (True, False))

    def test_tv_entry_before_the_first_pair_is_missing(self):
        # TradingView's trade opens five days into the served range, six days
        # before the first pair; the engine has no trade there.
        self.assert_missing_counts(-6 * 24 * 60, served=(-11 * 24 * 60, self.last_match + 60))

    def test_tv_entry_after_the_last_pair_hour_is_missing(self):
        # Two hours after the last pair, inside a served range that runs a day past it.
        self.assert_missing_counts(self.last_match + 120, served=(-30, self.last_match + 24 * 60))

    def test_tv_entry_after_the_last_pair_hour_lowers_coverage(self):
        span = served_range_ms(-30, self.last_match + 24 * 60)
        r = analyze([*self.tv, trade(self.last_match + 120)], self.tv, served_range_ms=span)
        self.assertEqual((r.tv_count, r.matched_count, r.count_abs_delta), (3, 2, 1))
        self.assertEqual((r.coverage_tv_count, r.unmatched_total, r.coverage, r.coverage_ok),
                         (3, 1, 2 / 3, False))

    def test_served_range_preserves_entry_exit_pairs(self):
        # The two leading entries are fifteen minutes apart: no match, even with W.
        tv = [trade(-45), *self.tv]
        partners = [replace(self.tv[0], exit_time=self.tv[0].exit_time + 60), self.tv[1]]
        engine = [trade(-30), *partners]
        expected = [(t.entry_time, t.exit_time, e.entry_time, e.exit_time)
                    for t, e in zip(self.tv, partners)]
        for span in (None, served_range_ms(-45, self.last_match + 60)):
            with self.subTest(span=span):
                r = analyze(tv, engine, served_range_ms=span)
                self.assertEqual([(t.entry_time, t.exit_time, e.entry_time, e.exit_time)
                                  for t, e in r.matched], expected)
                # expectation corrected: 2 -> 3 with the served range, because the
                # comparison now starts at the served range's start (#1075): TV's
                # unmatched leading entry inside it is a missing trade.
                self.assertEqual(r.tv_gate_count, 2 if span is None else 3)

    def test_no_served_range_keeps_clipped_counts(self):
        r = analyze(self.tv, [*self.tv, trade(-30)])
        self.assertEqual((r.eng_raw_count, r.eng_count, r.eng_gate_count,
                          r.tv_gate_count, r.gating_matched_count), (3, 2, 2, 2, 2))
        self.assertEqual((r.count_abs_delta, r.count_delta, r.unmatched_in_window,
                          r.count_ok, r.label), (0, 0.0, 0, True, "excellent"))

    def test_no_served_range_names_trimmed_engine_count(self):
        r = analyze(self.tv, [*self.tv, trade(-30)])
        self.assertEqual(r.report_row().get("eng_common_window_trimmed_count"), 1)
        self.assertEqual(r.eng_common_window_trimmed_count, 1)

    def test_no_served_range_names_the_first_match_start(self):
        r = analyze(self.tv, [*self.tv, trade(-30)])
        self.assertEqual(r.report_row().get("common_window_start"), "first_match")
        self.assertEqual(r.common_window_start, "first_match")
        # The fallback window itself: the earlier engine entry stays clipped.
        self.assertEqual((r.eng_raw_count, r.eng_count), (3, 2))

    def test_served_range_names_the_start_it_used(self):
        for first_served, pairs in ((-30, 2), (30, 1)):
            with self.subTest(first_served=first_served):
                span = served_range_ms(first_served, self.last_match + 60)
                r = analyze(self.tv, self.tv, served_range_ms=span)
                self.assertEqual(r.report_row().get("common_window_start"), "served_range")
                self.assertEqual(r.common_window_start, "served_range")
                self.assertEqual(r.matched_count, pairs)

    def test_served_extra_still_obeys_interior_trim(self):
        tv = [trade(45), trade(60)]
        r = analyze(tv, [trade(0), trade(15), *tv], trim=1, bars=range(0, 91, 15),
                    served_range_ms=served_range_ms(0, 90))
        # Both entries are served, but the declared bar trim keeps only minutes 15..75.
        self.assertEqual((r.eng_count, r.eng_gate_count, r.count_abs_delta), (4, 3, 1))
        self.assertEqual(r.eng_common_window_trimmed_count, 0)

    def test_invalid_served_range_is_not_graded(self):
        for span in ({"from": 2, "to": 1}, {"from": True, "to": 1}, {"from": 1}):
            with self.subTest(span=span), self.assertRaisesRegex(ValueError, "NOT COMPARED"):
                analyze(self.tv, self.tv, served_range_ms=span)


if __name__ == "__main__":
    unittest.main()
