#!/usr/bin/env python3
"""A lot still open at the range's end is marked twice, and the two marks
pair: a date-only TradingView tape writes its exit row with Signal "Open";
the engine, fed to TradingView's range end, books the same lot as its
range-end close (open_at_end) and marks the exit row in the trailing
``Engine range-end`` column of engine_trades.csv. The pair is a matched
trade — it counts, it covers, its entry is gated — and its exit and P&L are
gated nowhere: the rows leave both sides before consolidation, alignment,
the trim window, the schedule aggregate and every percentile, and the P&L
agreement is reported at TradingView's precision (cents) instead.

Why the P&L must stay out of the aggregates: TV's Net PnL is rounded to
cents and the engine's is exact (0.1 bought at 100 and marked at 160, with
a commission of 0.1% per leg: 6 - 0.026 = 5.974 -> 5.97).
For grid-bot probes with open lots, pnlP90 is scored by the fragmented-FIFO
schedule path as ONE aggregate |sum(tv) - sum(eng)| / |sum(tv)|, and the
rounding of many marks, summed into it, would move the metric by itself.

Why the exit must stay out: a reference Open row can carry a quote and not
a bar's print, such as 48.80 where the final bar closes at 49. The engine's
row has that close, and the difference is no parity information.

All prices, days and trades here are made up.

Unpaired marks are ordinary rows. A TV Open row the engine closed for real
on an earlier bar keeps its exit/pnl deltas (TV held to the end, the
engine did not); one the engine never opened leaves the coverage
denominator as before. An engine range-end row for a lot the tape closed
is matched by entry and gated like any close. A reference tape marks
nothing and prices the row at the last bar's close — the engine's row —
so it pairs as an ordinary closed trade and the grader is inert.
"""

from __future__ import annotations

import json
import tempfile
import unittest
from pathlib import Path

from verify_corpus import (
    ENGINE_RANGE_END_COLUMN,
    STRICT_EXIT_DELTA,
    TV_PNL_ROUNDING_EPSILON_USD,
    analyze_strategy,
    relative_max,
)

TV_HEADER = "Trade #,Type,Date and time,Signal,Price,Qty,Net PnL\n"
ENG_HEADER = ("Trade #,Type,Date and time,Price,Qty,Net PnL,"
              f"Engine entry incarnation,{ENGINE_RANGE_END_COLUMN}\n")
# The engine CSV as the baseline wrote it: no range-end column at all.
ENG_HEADER_LEGACY = "Trade #,Type,Date and time,Price,Qty,Net PnL\n"

# Trade 1 closes normally: 5 units, bought at 40 and sold at 42. Trade 2, 5 units
# bought at 50, is open at the range's end. The quote in its Open row, 48.80, is
# (48.80 - 50) * 5 = -6; the last bar's close, 49, is (49 - 50) * 5 = -5.
TV_BROWSER = TV_HEADER + (
    "1,Exit long,2030-01-08 12:00,X,42,5,10\n"
    "1,Entry long,2030-01-07 12:00,A,40,5,10\n"
    "2,Exit long,2030-01-11 00:00,Open,48.80,5,-6.00\n"
    "2,Entry long,2030-01-10 12:00,B,50,5,-6.00\n"
)
TV_WS = TV_HEADER + (
    "1,Exit long,2030-01-08 12:00,X,42,5,10\n"
    "1,Entry long,2030-01-07 12:00,A,40,5,10\n"
    "2,Exit long,2030-01-11 00:00,,49,5,-5.00\n"
    "2,Entry long,2030-01-10 12:00,B,50,5,-5.00\n"
)
# The engine bounded at the range end: lot 2 marked on TV's last bar.
ENG_MARKED = ENG_HEADER + (
    "1,Exit long,2030-01-08 12:00,42,5,10,,\n"
    "1,Entry long,2030-01-07 12:00,40,5,10,,\n"
    "2,Exit long,2030-01-11 00:00,49,5,-5.00,,open\n"
    "2,Entry long,2030-01-10 12:00,50,5,-5.00,,\n"
)
# The engine closed lot 2 for real, on an earlier bar.
ENG_EARLIER_BAR = ENG_HEADER + (
    "1,Exit long,2030-01-08 12:00,42,5,10,,\n"
    "1,Entry long,2030-01-07 12:00,40,5,10,,\n"
    "2,Exit long,2030-01-10 18:00,49,5,-5.00,,\n"
    "2,Entry long,2030-01-10 12:00,50,5,-5.00,,\n"
)


def _analyze(tv_csv: str, eng_csv: str):
    with tempfile.TemporaryDirectory() as tmp:
        strategy = Path(tmp) / "made-up-probe"
        strategy.mkdir()
        (strategy / "inputs.json").write_text(json.dumps({"tv_trades_csv_tz": "utc"}),
                                              encoding="utf-8")
        (strategy / "tv_trades.csv").write_text(tv_csv, encoding="utf-8")
        (strategy / "engine_trades.csv").write_text(eng_csv, encoding="utf-8")
        return analyze_strategy(strategy)


class OpenMarkPairTests(unittest.TestCase):
    def test_the_mark_itself_is_outside_strict_exit(self) -> None:
        self.assertGreater(relative_max(48.80, 49), STRICT_EXIT_DELTA)

    def test_marked_lot_pairs_with_the_engines_mark(self) -> None:
        r = _analyze(TV_BROWSER, ENG_MARKED)
        self.assertEqual(r.open_mark_pairs, 1)
        self.assertEqual(r.matched_count, 2)
        self.assertEqual((r.tv_count, r.eng_count), (2, 2))
        self.assertEqual((r.tv_gate_count, r.eng_gate_count, r.gating_matched_count), (2, 2, 2))
        self.assertTrue(r.count_ok)
        self.assertEqual(r.count_abs_delta, 0)
        self.assertEqual(r.net_count_abs_delta, 0)
        self.assertTrue(r.entry_ok)
        self.assertTrue(r.exit_ok)            # the mark's 0.4% is not gated
        self.assertEqual(r.exit_p90, 0.0)
        self.assertEqual(r.exit_deltas, [0.0])   # trade 1 only
        self.assertTrue(r.pnl_ok)
        self.assertEqual(r.pnl_deltas, [0.0])    # trade 1 only
        self.assertTrue(r.coverage_ok)
        self.assertEqual(r.coverage, 1.0)
        self.assertEqual(r.coverage_tv_count, 2)
        self.assertEqual(r.unmatched_in_window, 0)
        self.assertEqual(r.label, "excellent")
        # The pair's P&L is reported at cents: TV -6.00 against the engine's
        # -5.00 is a miss of 1.00 — visible, not gated.
        # expectation corrected: the miss of the old prices -> that of these,
        # because the prices are made up.
        self.assertEqual(r.open_mark_pnl_cent_exact, 0)
        self.assertAlmostEqual(r.open_mark_pnl_max_abs_usd, 1.00)
        self.assertEqual([(t.trade_num, e.trade_num) for t, e in r.open_mark_matched], [(2, 2)])

    def test_marks_pair_on_the_lot_not_the_bar(self) -> None:
        # An engine mark booked on a later bar (a feed left unbounded) is
        # still the same lot's mark: paired, exit not gated.
        eng = ENG_MARKED.replace("2,Exit long,2030-01-11 00:00,49",
                                 "2,Exit long,2030-01-14 15:00,51")
        r = _analyze(TV_BROWSER, eng)
        self.assertEqual(r.open_mark_pairs, 1)
        self.assertTrue(r.exit_ok)
        self.assertEqual(r.label, "excellent")

    def test_mark_pnl_is_reported_at_cents(self) -> None:
        # The engine's 7.2512 is TV's 7.25 — exact at cents.
        tv = TV_BROWSER.replace("-6.00", "7.25")
        eng = ENG_MARKED.replace("5,-5.00,,", "5,7.2512,,")   # both rows of lot 2
        r = _analyze(tv, eng)
        self.assertEqual(r.open_mark_pairs, 1)
        self.assertEqual(r.open_mark_pnl_cent_exact, 1)
        self.assertLess(r.open_mark_pnl_max_abs_usd, TV_PNL_ROUNDING_EPSILON_USD)

    def test_open_row_closed_for_real_on_an_earlier_bar_keeps_its_deltas(self) -> None:
        r = _analyze(TV_BROWSER, ENG_EARLIER_BAR)
        self.assertEqual(r.open_mark_pairs, 0)
        self.assertEqual(r.matched_count, 2)
        self.assertFalse(r.exit_ok)
        self.assertNotEqual(r.label, "excellent")

    def test_legacy_engine_csv_without_the_column_pairs_nothing(self) -> None:
        # The baseline's CSV shape: the engine's row on the same bar is an
        # ordinary close against TV's Open row, and its exit is gated.
        eng = ENG_HEADER_LEGACY + (
            "1,Exit long,2030-01-08 12:00,42,5,10\n"
            "1,Entry long,2030-01-07 12:00,40,5,10\n"
            "2,Exit long,2030-01-11 00:00,49,5,-5.00\n"
            "2,Entry long,2030-01-10 12:00,50,5,-5.00\n"
        )
        r = _analyze(TV_BROWSER, eng)
        self.assertEqual(r.open_mark_pairs, 0)
        self.assertEqual(r.matched_count, 2)
        self.assertFalse(r.exit_ok)

    def test_ws_tape_pairs_the_engines_row_as_a_closed_trade(self) -> None:
        r = _analyze(TV_WS, ENG_MARKED)
        self.assertEqual(r.open_mark_pairs, 0)
        self.assertEqual(r.matched_count, 2)
        self.assertEqual(r.exit_deltas, [0.0, 0.0])
        self.assertTrue(r.exit_ok)
        self.assertTrue(r.pnl_ok)
        self.assertEqual(r.label, "excellent")

    def test_unmatched_open_row_still_leaves_the_coverage_denominator(self) -> None:
        # The engine never opened trade 2: the Open row is dropped from the
        # coverage denominator as before, and no pair is a mark pair.
        eng = ENG_HEADER + (
            "1,Exit long,2030-01-08 12:00,42,5,10,,\n"
            "1,Entry long,2030-01-07 12:00,40,5,10,,\n"
        )
        r = _analyze(TV_BROWSER, eng)
        self.assertEqual(r.open_mark_pairs, 0)
        self.assertEqual(r.coverage_tv_count, 1)
        # expectation corrected: excellent -> strong, because excellent means
        # every trade (the head of verify_corpus.py):
        # trade 2 is missing in ours.
        self.assertEqual(r.label, "strong")

    def test_engine_mark_without_a_tv_open_row_is_an_ordinary_engine_row(self) -> None:
        # TV closed lot 2 for real before the range end; the engine held it
        # and marked it. Matched by entry, the engine's row is gated like
        # any close: the exit differs, and the tier says so.
        tv = TV_HEADER + (
            "1,Exit long,2030-01-08 12:00,X,42,5,10\n"
            "1,Entry long,2030-01-07 12:00,A,40,5,10\n"
            "2,Exit long,2030-01-10 18:00,X,51,5,5\n"
            "2,Entry long,2030-01-10 12:00,B,50,5,5\n"
        )
        r = _analyze(tv, ENG_MARKED)
        self.assertEqual(r.open_mark_pairs, 0)
        self.assertEqual(r.matched_count, 2)
        self.assertFalse(r.exit_ok)
        self.assertNotEqual(r.label, "excellent")
        # TV never opened lot 2 at all (a later trade 3 keeps lot 2 inside
        # the common window): the engine's mark is an unmatched engine row.
        tv = TV_HEADER + (
            "1,Exit long,2030-01-08 12:00,X,42,5,10\n"
            "1,Entry long,2030-01-07 12:00,A,40,5,10\n"
            "3,Exit long,2030-01-10 15:00,X,51,5,5\n"
            "3,Entry long,2030-01-10 13:00,C,50,5,5\n"
        )
        eng = ENG_MARKED + (
            "3,Exit long,2030-01-10 15:00,51,5,5,,\n"
            "3,Entry long,2030-01-10 13:00,50,5,5,,\n"
        )
        r = _analyze(tv, eng)
        self.assertEqual(r.open_mark_pairs, 0)
        self.assertEqual(r.matched_count, 2)
        self.assertEqual((r.tv_gate_count, r.eng_gate_count), (2, 3))
        self.assertEqual(r.count_abs_delta, 1)
        self.assertEqual(r.net_count_abs_delta, 1)
        self.assertFalse(r.count_ok)

    def test_a_tape_of_one_open_lot_is_one_matched_trade(self) -> None:
        tv = TV_HEADER + (
            "1,Exit long,2030-01-11 00:00,Open,48.80,5,-6.00\n"
            "1,Entry long,2030-01-10 12:00,B,50,5,-6.00\n"
        )
        eng = ENG_HEADER + (
            "1,Exit long,2030-01-11 00:00,49,5,-5.00,,open\n"
            "1,Entry long,2030-01-10 12:00,50,5,-5.00,,\n"
        )
        r = _analyze(tv, eng)
        self.assertFalse(r.no_aligned_trades)
        self.assertEqual(r.open_mark_pairs, 1)
        self.assertEqual(r.matched_count, 1)
        self.assertEqual(r.count_abs_delta, 0)
        self.assertTrue(r.count_ok)
        self.assertEqual(r.coverage, 1.0)
        self.assertEqual(r.label, "excellent")


# --- the grid-bot shape: the schedule aggregate ---------------------------
#
# A fragmented FIFO grid (the grid-bot probes' shape): entry E1 drains through two
# exits and exit X2 closes quantity owned by E1 and E2, which is what sends
# pnlP90 to the schedule path's one aggregate. E3 is half closed at X3 and
# half still open at the range end (mark M). The interior carries one real
# P&L miss (the E2/X2 lot: TV 3.10, engine 3.00) so the aggregate is not 0.

def _grid(tv: bool, *, mark_pnl: str, with_mark: bool = True) -> str:
    sig = (lambda s: s) if tv else (lambda s: "")
    rows = [
        # (trade#, exit time, exit price, entry time, entry price, qty, pnl, exit signal, entry signal)
        (1, "2030-01-07 03:00", "11", "2030-01-07 01:00", "10", "1", "1", "", "E1"),
        (2, "2030-01-07 04:00", "12", "2030-01-07 01:00", "10", "1", "2", "", "E1"),
        (3, "2030-01-07 04:00", "12", "2030-01-07 02:00", "9", "1", "3.10" if tv else "3.00", "", "E2"),
        (4, "2030-01-07 06:00", "10.5", "2030-01-07 05:00", "10", "1", "0.5", "", "E3"),
    ]
    if with_mark:
        rows.append((5, "2030-01-18 00:00", "10.2", "2030-01-07 05:00", "10", "1", mark_pnl,
                     "Open" if tv else "open", "E3"))
    out = TV_HEADER if tv else ENG_HEADER
    for n, xt, xp, et, ep, q, pnl, xsig, esig in rows:
        if tv:
            out += f"{n},Exit long,{xt},{xsig},{xp},{q},{pnl}\n"
            out += f"{n},Entry long,{et},{sig(esig)},{ep},{q},{pnl}\n"
        else:
            out += f"{n},Exit long,{xt},{xp},{q},{pnl},,{xsig}\n"
            out += f"{n},Entry long,{et},{ep},{q},{pnl},,\n"
    return out


class ScheduleAggregateTests(unittest.TestCase):
    # The interior aggregate: |(1+2+3.10+0.5) - (1+2+3.00+0.5)| / 6.60.
    INTERIOR = 0.10 / 6.60

    def test_the_shape_takes_the_schedule_path(self) -> None:
        r = _analyze(_grid(True, mark_pnl="0.20", with_mark=False),
                     _grid(False, mark_pnl="0.2041", with_mark=False))
        self.assertEqual(r.open_mark_pairs, 0)
        self.assertEqual(r.entry_p90, 0.0)
        self.assertAlmostEqual(r.pnl_p90, self.INTERIOR)
        self.assertAlmostEqual(r.pnl_p100, self.INTERIOR)   # one aggregate, not a percentile

    def test_marks_do_not_move_the_aggregate(self) -> None:
        # The mark's rounding (TV 0.20, engine 0.2041) is out of the sum...
        r = _analyze(_grid(True, mark_pnl="0.20"), _grid(False, mark_pnl="0.2041"))
        self.assertEqual(r.open_mark_pairs, 1)
        self.assertEqual(r.matched_count, 4)
        self.assertTrue(r.count_ok)
        self.assertEqual(r.coverage, 1.0)
        self.assertAlmostEqual(r.pnl_p90, self.INTERIOR)
        self.assertAlmostEqual(r.pnl_p100, self.INTERIOR)
        self.assertEqual(r.open_mark_pnl_cent_exact, 1)
        # ... and so is a mark that is plainly wrong: reported, not gated.
        r = _analyze(_grid(True, mark_pnl="0.20"), _grid(False, mark_pnl="5.00"))
        self.assertEqual(r.open_mark_pairs, 1)
        self.assertAlmostEqual(r.pnl_p90, self.INTERIOR)
        self.assertEqual(r.open_mark_pnl_cent_exact, 0)
        self.assertAlmostEqual(r.open_mark_pnl_max_abs_usd, 4.80)

    def test_an_unpaired_mark_stays_in_the_aggregate(self) -> None:
        # The engine closed E3's second lot for real on an earlier bar: the
        # TV Open row and the engine's close are ordinary rows, both summed.
        eng = _grid(False, mark_pnl="0.2041").replace(
            "5,Exit long,2030-01-18 00:00,10.2,1,0.2041,,open",
            "5,Exit long,2030-01-12 00:00,10.2,1,0.2041,,")
        r = _analyze(_grid(True, mark_pnl="0.20"), eng)
        self.assertEqual(r.open_mark_pairs, 0)
        self.assertAlmostEqual(r.pnl_p90, abs(6.80 - 6.7041) / 6.80)


# --- the distinct-entry identity gate sees the marks -----------------------
#
# Two physical TV entries at ONE key (same bar, same price, same direction)
# with distinct Signals A and B prove a multi-entry key; B's lot is still
# open at the range's end. The Open row leaves the list as a mark pair, but
# the key it helped prove stays proven, and the engine's paired range-end
# row is held to the same identity requirement as any fill: without an
# entry incarnation the key fails closed, exactly as it did when the marks
# paired through the matcher (650b0cb).

# Lot B was bought at 40 as well: its Open row is (48.80 - 40) * 5 = 44, and
# ours (49 - 40) * 5 = 45.
TV_TWO_SIGNALS_ONE_KEY = TV_HEADER + (
    "1,Exit long,2030-01-08 12:00,X,42,5,10\n"
    "1,Entry long,2030-01-07 12:00,A,40,5,10\n"
    "2,Exit long,2030-01-11 00:00,Open,48.80,5,44\n"
    "2,Entry long,2030-01-07 12:00,B,40,5,44\n"
)
ENG_TWO_LOTS_NO_IDENTITY = ENG_HEADER + (
    "1,Exit long,2030-01-08 12:00,42,5,10,,\n"
    "1,Entry long,2030-01-07 12:00,40,5,10,,\n"
    "2,Exit long,2030-01-11 00:00,49,5,45,,open\n"
    "2,Entry long,2030-01-07 12:00,40,5,45,,\n"
)
ENG_TWO_LOTS_WITH_IDENTITY = ENG_HEADER + (
    "1,Exit long,2030-01-08 12:00,42,5,10,,\n"
    "1,Entry long,2030-01-07 12:00,40,5,10,1,\n"
    "2,Exit long,2030-01-11 00:00,49,5,45,,open\n"
    "2,Entry long,2030-01-07 12:00,40,5,45,2,\n"
)


class MarkPairIdentityGateTests(unittest.TestCase):
    def test_open_lot_still_proves_its_key_and_the_paired_mark_is_identity_checked(self) -> None:
        r = _analyze(TV_TWO_SIGNALS_ONE_KEY, ENG_TWO_LOTS_NO_IDENTITY)
        self.assertEqual(r.open_mark_pairs, 1)
        self.assertEqual(r.matched_count, 2)
        self.assertEqual(r.distinct_entry_mismatches, 1)
        self.assertFalse(r.distinct_entry_identity_ok)
        self.assertNotEqual(r.label, "excellent")
        self.assertIn("distinct-entry multiplicity", r.notes)

    def test_paired_mark_with_its_own_incarnation_satisfies_the_key(self) -> None:
        r = _analyze(TV_TWO_SIGNALS_ONE_KEY, ENG_TWO_LOTS_WITH_IDENTITY)
        self.assertEqual(r.open_mark_pairs, 1)
        self.assertEqual(r.matched_count, 2)
        self.assertEqual(r.distinct_entry_mismatches, 0)
        self.assertTrue(r.distinct_entry_identity_ok)
        self.assertEqual(r.label, "excellent")

    def test_the_pairing_matches_the_unpaired_grader_verdict(self) -> None:
        # The same tape graded as the baseline saw it -- the engine's row an
        # ordinary close, nothing paired -- reaches the same identity verdict.
        legacy = ENG_TWO_LOTS_NO_IDENTITY.replace(",,open\n", ",,\n")
        r_paired = _analyze(TV_TWO_SIGNALS_ONE_KEY, ENG_TWO_LOTS_NO_IDENTITY)
        r_plain = _analyze(TV_TWO_SIGNALS_ONE_KEY, legacy)
        self.assertEqual(r_plain.open_mark_pairs, 0)
        self.assertEqual((r_paired.distinct_entry_mismatches, r_paired.distinct_entry_identity_ok),
                         (r_plain.distinct_entry_mismatches, r_plain.distinct_entry_identity_ok))


if __name__ == "__main__":
    unittest.main()
