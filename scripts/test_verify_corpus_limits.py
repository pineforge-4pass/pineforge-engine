"""Synthetic boundary checks for the corpus grader."""

import unittest
from dataclasses import replace

from test_verify_corpus_money import grade, lot
from test_verify_corpus_reading_rules import feed, probe, trade_tape
from verify_corpus import (
    _common_window_ms,
    analyze_strategy,
    has_cross_entry_fifo_allocation,
    schedule_exit_metrics,
    trim_to_common_match_window,
)


class CorpusLimitTests(unittest.TestCase):
    def test_window_bound_includes_the_last_match_hour(self):
        pair = (lot(60), lot(60))
        # The window includes the full hour after the last match. Only the filter clips it.
        self.assertEqual(_common_window_ms([pair], (90_000, 120_000)),
                         (60_000, 3_660_000, "first_match"))

    def test_both_tapes_clip_at_the_recorded_millisecond(self):
        tv = [lot(t) for t in (29, 30, 60, 120, 121)]
        eng = [replace(t, direction="short") for t in tv]
        eng[2] = lot(60)
        pairs = [(tv[2], eng[2])]
        for end, stop in ((119_999, 3), (120_000, 4)):
            with self.subTest(end=end):
                self.assertEqual(trim_to_common_match_window(tv, eng, pairs, (30_000, end)),
                                 (tv[1:stop], eng[1:stop]))

    def test_fifo_ownership_and_scoring_share_exit_precision(self):
        first = lot(0, exit_time=120)
        last = lot(0, exit_time=180, exit_price=102)
        for quote, shared, deltas in ((102.0000004, True, [0.0]),
                                      (102.0000006, False, [1.0, 1.0])):
            with self.subTest(quote=quote):
                other = lot(60, exit_time=180, exit_price=quote)
                self.assertEqual(has_cross_entry_fifo_allocation([first, last, other]), shared)
                self.assertEqual(schedule_exit_metrics([last], [other])[0], deltas)

    def test_schedule_quantity_floor_applies_to_matches_and_balances(self):
        for qty, match, miss in ((1e-9, [], []), (2e-9, [0.0], [1.0])):
            with self.subTest(qty=qty):
                rows = [lot(0, qty=qty)]
                self.assertEqual(schedule_exit_metrics(rows, rows)[0], match)
                self.assertEqual(schedule_exit_metrics(rows, [])[0], miss)
                self.assertEqual(schedule_exit_metrics([], rows)[0], miss)
                self.assertEqual(schedule_exit_metrics([lot(0, qty=0)], rows)[0], miss)

    def test_both_sizes_must_clear_the_floor_to_normalize_profit(self):
        for tv_qty, eng_qty, eligible in ((1.02e-9, 1e-9, False),
                                          (1e-9, 1.02e-9, False),
                                          (2.04e-9, 2e-9, True)):
            with self.subTest(tv_qty=tv_qty, eng_qty=eng_qty):
                tv_pnl, eng_pnl = (102, 100) if tv_qty > eng_qty else (100, 102)
                result = grade([lot(0, qty=tv_qty, pnl=tv_pnl)],
                               [lot(0, qty=eng_qty, pnl=eng_pnl)])
                # Without a step only equal sizes are right.
                self.assertFalse(result.qty_ok)
                self.assertEqual(result.pnl_deltas, [0.0 if eligible else 2 / tv_pnl])

    def test_filtered_deals_still_allow_an_equal_fifo_profit_score(self):
        # Both consolidated profits are below a cent, but their sum is not.
        tv = [lot(0, exit_time=120, pnl=.003), lot(0, exit_time=180, pnl=.003),
              lot(60, exit_time=180, pnl=.006)]
        for profit, expected in ((.006, [0.0]), (.016, [])):
            with self.subTest(profit=profit):
                result = grade(tv, [*tv[:2], replace(tv[2], pnl=profit)])
                self.assertEqual(result.pnl_deltas, expected)
                self.assertEqual(result.pnl_p90, 0.0)
                self.assertEqual(result.report_row()["metric_missing"]["pnl"], not expected)

    def test_tied_exit_percentile_keeps_schedule_misses_in_the_tail(self):
        tv = [lot(0, exit_time=120), lot(0, exit_time=180), lot(60, exit_time=180)]
        tv.extend(lot(i * 60) for i in range(2, 22))
        eng = [*tv[:2], replace(tv[2], exit_time=240), *tv[3:]]
        result = grade(tv, eng)
        # One displaced exit leaves a missing balance and an extra exit.
        self.assertEqual((result.exit_p90, result.exit_p100), (0.0, 1.0))
        self.assertEqual(result.exit_deltas.count(1.0), 2)

    def test_fifo_profit_can_improve_without_replacing_deal_exits(self):
        tv = [lot(0, exit_time=120), lot(0, exit_time=180), lot(60, exit_time=180)]
        eng = [replace(tv[0], pnl=2), tv[1], replace(tv[2], exit_time=240, pnl=0)]
        result = grade(tv, eng)
        self.assertEqual(result.exit_deltas, [0.0, 0.0])
        self.assertEqual(result.pnl_deltas, [0.0])

    @staticmethod
    def excursion_grade(tv, engine):
        def tape(values):
            rows = ["Trade #,Type,Date and time,Price,Qty,Net PnL,MFE,MAE"]
            for i, (mfe, mae) in enumerate(values):
                for leg in ("Entry", "Exit"):
                    rows.append(f"{i + 1},{leg} long,2025-01-01 00:{i:02},100,1,0,{mfe},{mae}")
            return "\n".join(rows)

        return analyze_strategy(probe({
            "inputs.json": '{"tv_trades_csv_tz":"utc"}',
            "tv_trades.csv": tape(tv), "engine_trades.csv": tape(engine),
        }))

    def test_favorable_excursions_interpolate_only_above_the_floor(self):
        result = self.excursion_grade([(1e-9, 0), (2e-9, 0), (4, 0)],
                                      [(1, 0), (2e-9, 0), (2, 0)])
        self.assertEqual(result.gating_matched_count, 3)
        self.assertEqual((result.mfe_p90, result.mae_p90), (0.45, 0.0))

    def test_adverse_excursions_filter_by_magnitude_before_interpolation(self):
        result = self.excursion_grade([(0, 1e-9), (0, 2e-9), (0, 4)],
                                      [(1, 1), (1, 2e-9), (1, 0)])
        self.assertEqual(result.gating_matched_count, 3)
        self.assertEqual((result.mfe_p90, result.mae_p90), (0.0, 0.9))

    def test_empty_reference_after_trim_keeps_the_empty_pool_grade(self):
        tape = trade_tape(("2025-01-01 00:00", "2025-01-01 00:01", 1, "", ""))
        result = analyze_strategy(probe({
            "inputs.json": '{"tv_trades_csv_tz":"utc","trim_bars":1}',
            "ohlcv.csv": feed(1735689600, 1735689660, 1735689720, 1735689780),
            "tv_trades.csv": tape, "engine_trades.csv": tape,
        }))
        self.assertEqual((result.matched_count, result.coverage_tv_count), (1, 0))
        self.assertEqual((result.coverage, result.label), (1.0, "excellent"))

    def test_strong_uses_coverage_after_the_quantity_penalty(self):
        for count, tier in ((19, "moderate"), (20, "strong")):
            with self.subTest(count=count):
                tv = [lot(i * 60) for i in range(count)]
                result = grade(tv, [replace(tv[0], qty=2), *tv[1:]])
                self.assertEqual((result.coverage, len(result.qty_mismatches)), (1.0, 1))
                self.assertEqual(result.label, tier)

    def test_moderate_counts_a_size_miss_against_the_full_reference(self):
        # Fifteen of sixteen pairs have equal sizes. The earlier entries
        # outside the match window count toward the coverage floor only.
        for count, tier in ((20, "moderate"), (21, "weak")):
            with self.subTest(count=count):
                tv = [lot(i * 60) for i in range(count)]
                result = grade(tv, [replace(tv[-16], qty=2), *tv[-15:]])
                self.assertEqual((result.gating_matched_count, len(result.qty_mismatches)), (16, 1))
                self.assertEqual((result.coverage, result.label), (16 / count, tier))


if __name__ == "__main__":
    unittest.main()
