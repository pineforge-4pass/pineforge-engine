"""Money and price gates on synthetic trade lists."""

import csv
import json
import unittest
from dataclasses import replace
from datetime import datetime, timezone
from fractions import Fraction
from io import BytesIO, StringIO
from zipfile import Path, ZipFile

import verify_corpus as rubric
from verify_corpus import (
    TradePair, analyze_strategy, distinct_entry_fill_mismatches, has_cross_entry_fifo_allocation,
)


def lot(entry, **fields):
    return replace(TradePair("long", entry, 100, entry + 900, 101, 1, 1), **fields)


def grade(tv, eng, **inputs):
    # All paths the grader sees are members of this in-memory archive.
    with ZipFile(BytesIO(), "w") as archive:
        archive.filename = "trades.zip"
        archive.writestr("probe/inputs.json", json.dumps({"tv_trades_csv_tz": "utc", **inputs}))
        for name, trades in (("tv_trades.csv", tv), ("engine_trades.csv", eng)):
            is_tv = name == "tv_trades.csv"
            data = StringIO()
            writer = csv.writer(data)
            writer.writerow(("Trade #", "Type", "Date and time", "Price", "Qty", "Net PnL",
                             "Signal", "Engine entry incarnation", "Engine range-end"))
            for n, t in enumerate(trades, 1):
                for leg, time, price in (("Entry", t.entry_time, t.entry_price),
                                         ("Exit", t.exit_time, t.exit_price)):
                    stamp = datetime.fromtimestamp(time, timezone.utc).strftime("%Y-%m-%d %H:%M")
                    mark = "Open" if t.open_mark and leg == "Exit" else ""
                    signal = t.entry_signal if leg == "Entry" else (mark if is_tv else "")
                    writer.writerow((n, f"{leg} {t.direction}", stamp, price, t.qty, t.pnl,
                                     signal, t.entry_identity if leg == "Entry" else "",
                                     "" if is_tv else mark))
            archive.writestr("probe/" + name, data.getvalue())
        return analyze_strategy(Path(archive, "probe/"))


class MoneyTests(unittest.TestCase):
    def assert_pairs(self, r, n):
        self.assertEqual((r.tv_gate_count, r.eng_gate_count, r.matched_count,
                          r.gating_matched_count, r.count_abs_delta, r.coverage_tv_count),
                         (n, n, n, n, 0, n))

    def test_fifo_uses_proven_same_tick_entry_owners(self):
        def rows(spec, tv):
            return [lot(entry, exit_time=close, qty=qty, pnl=qty,
                        entry_signal=tag if tv else "comment",
                        entry_identity="unused" if tv else tag)
                    for entry, close, tag, qty in spec]

        a = (0, 900, "A", 1)
        b = (0, 1800, "B", 1)
        c = (900, 1800, "C", 1)
        single = (900, 2700, "C", 1)
        # Each reference has the same logical fills but no shared, split owner.
        cases = (
            ([(0, 900, "A", .5), (0, 1800, "A", .5), b], [a, b], 2, 1),
            ([a, b, c], [a, (0, 900, "B", 1), c], 3, 3),
            ([a, (0, 1800, "A", 1), (0, 1800, "", 1), single],
             [(0, 900, "A", 3), single], 2, 2),
            ([a, b, (0, 900, "", 1), (0, 1800, "", 1)],
             [a, (0, 900, "B", 1), (0, 900, "", 1), (0, 900, "", 1)], 4, 4),
        )
        for shape, reference, deals, observations in cases:
            for tv, eng in ((shape, reference), (reference, shape)):
                with self.subTest(tv=tv, eng=eng):
                    r = grade(rows(tv, True), rows(eng, False))
                    self.assert_pairs(r, deals)
                    self.assertEqual(r.pnl_deltas, [0.] * observations)
            for field in ("entry_signal", "entry_identity"):
                with self.subTest(field=field, shape=shape):
                    tape = [lot(entry, exit_time=close, qty=qty, **{field: tag})
                            for entry, close, tag, qty in shape]
                    self.assertEqual(has_cross_entry_fifo_allocation(tape), observations == 1)

    def test_quantity_normalization_includes_both_two_percent_edges(self):
        for tv_qty, eng_qty, tv_pnl, eng_pnl, residual in (
            (98, 100, 98, 100, 0), (102, 100, 102, 100, 0),
            (.98, 1, 98, 100, 0), (1.02, 1, 102, 100, 0),
            (103, 100, 103, 100, 3), (97, 100, 97, 100, 3),
            (101, 100, 100, 100, 0), (0, 100, 98, 100, 2),
        ):
            with self.subTest(tv_qty=tv_qty, eng_qty=eng_qty):
                tv = [lot(i * 900, qty=tv_qty, pnl=tv_pnl) for i in range(6)]
                eng = [replace(t, qty=eng_qty, pnl=eng_pnl) for t in tv]
                r = grade(tv, eng)
                self.assert_pairs(r, 6)
                self.assertEqual(len(r.pnl_deltas), 6)
                self.assertAlmostEqual(r.pnl_p90, residual / tv_pnl)
                self.assertEqual(r.label, "weak" if residual else "excellent")

    def test_exit_drift_explains_only_the_signed_money_change(self):
        for direction, side in (("long", 1), ("short", -1)):
            tv = [lot(i * 900, direction=direction, entry_price=1000 - side * .125,
                      exit_price=1000, pnl=.125) for i in range(6)]
            for proceeds, residual in ((.0625, .0625), (.140625, .015625),
                                       (.1875, 0), (.190625, 0), (.125, 0)):
                with self.subTest(direction=direction, proceeds=proceeds):
                    eng = [replace(t, exit_price=1000 + side * .0625, pnl=proceeds) for t in tv]
                    r = grade(tv, eng)
                    self.assert_pairs(r, 6)
                    self.assertTrue(r.exit_ok)
                    self.assertEqual(r.pnl_deltas, [residual / .125] * 6)
                    self.assertEqual(r.label, "strong" if residual else "excellent")

        # With 101 engine units, only the comparison scaled to 100 TV units
        # explains the three-dollar improvement from a three-cent better exit.
        tv = [lot(i * 900, entry_price=1001, exit_price=1000, qty=100, pnl=-100)
              for i in range(6)]
        eng = [replace(t, qty=101, exit_price=1000.03, pnl=-97.97) for t in tv]
        r = grade(tv, eng)
        self.assert_pairs(r, 6)
        self.assertEqual((r.pnl_deltas, r.label), ([0.] * 6, "excellent"))

        # Outside the sizing band only the eight actual engine units can
        # explain an improvement: eight sixteenths of a dollar, not ten.
        tv = [lot(i * 900, entry_price=999.875, exit_price=1000, qty=10, pnl=1.25)
              for i in range(6)]
        for proceeds, delta in ((1.75, 0), (1.875, .625 / 1.25)):
            with self.subTest(proceeds=proceeds):
                eng = [replace(t, qty=8, exit_price=1000.0625, pnl=proceeds) for t in tv]
                r = grade(tv, eng)
                self.assert_pairs(r, 6)
                self.assertEqual(r.pnl_deltas, [delta] * 6)

    def test_profit_p90_is_strict_at_the_decimal_limit(self):
        for n in (6, 7):
            tv = [lot(i * 900, pnl=10) for i in range(n)]
            for proceeds, millionths, allowed in (
                (10.10, 100000, False), (10.099999, 99999, True),
                (10.100001, 100001, False),
            ):
                with self.subTest(n=n, proceeds=proceeds):
                    r = grade(tv, [replace(t, pnl=proceeds) for t in tv])
                    self.assert_pairs(r, n)
                    self.assertEqual(len(r.pnl_deltas), n)
                    self.assertEqual(r.pnl_ok, allowed)
                    self.assertAlmostEqual(r.pnl_p90, millionths / 10000000)
                    if proceeds == 10.10:
                        self.assertEqual(r.pnl_p90, 1 / 100)
                    self.assertEqual(r.label, "excellent" if allowed else "strong")

        # At index 4.5 the two different endpoints must still interpolate.
        tv = [lot(i * 900, pnl=10) for i in range(6)]
        eng = [replace(t, pnl=amount) for t, amount in zip(tv, (10, 10, 10, 10, 11, 12))]
        r = grade(tv, eng)
        self.assert_pairs(r, 6)
        self.assertEqual(len(r.pnl_deltas), 6)
        self.assertAlmostEqual(r.pnl_p90, (1 + 2) / (2 * 10))

    def test_scored_price_p90_is_strict_at_the_decimal_limit(self):
        prices = ((9.999, 1000, False), (9.999001, 999, True), (9.998999, 1001, False))
        for field, mark in (("exit_price", False), ("entry_price", False), ("entry_price", True)):
            entry, close = (9, 10) if field == "exit_price" else (10, 11)
            tv = [lot(i * 900, entry_price=entry, exit_price=close, open_mark=mark)
                  for i in range(6)]
            for price, millionths, allowed in prices:
                with self.subTest(field=field, mark=mark, price=price):
                    r = grade(tv, [replace(t, **{field: price}) for t in tv])
                    self.assert_pairs(r, 6)
                    self.assertEqual((r.open_mark_pairs, len(r.entry_deltas), len(r.exit_deltas)),
                                     (6 if mark else 0, 6, 0 if mark else 6))
                    ok, p90 = ((r.exit_ok, r.exit_p90) if field == "exit_price"
                               else (r.entry_ok, r.entry_p90))
                    self.assertEqual(ok, allowed)
                    self.assertAlmostEqual(p90, millionths / 10000000)
                    self.assertEqual(r.label, "excellent" if allowed else "strong")

        # On 100 units this exit explains ten cents, but only a price
        # strictly inside the profile limit can forgive that money change.
        tv = [lot(i * 900, entry_price=9.99, exit_price=10, qty=100, pnl=1) for i in range(6)]
        for price, _, allowed in prices:
            with self.subTest(exit_price=price):
                r = grade(tv, [replace(t, exit_price=price, pnl=.9) for t in tv])
                self.assert_pairs(r, 6)
                self.assertEqual(r.pnl_deltas, [0. if allowed else 1 / 10] * 6)

    def test_relative_price_uses_the_actual_nonzero_scale(self):
        # Exercise identity directly: a five-percent entry miss is also
        # outside the separate gate that pairs trades.
        for tv_price, price, mismatches in ((1e-12, 1.05e-12, 1),
                                            (1e-12, 1.00005e-12, 0), (0, 0, 0)):
            with self.subTest(entry=(tv_price, price)):
                tv = [lot(0, entry_price=tv_price, entry_signal=s) for s in ("A", "B")]
                eng = [lot(0, entry_price=price, entry_identity=s) for s in ("1", "2")]
                self.assertEqual(distinct_entry_fill_mismatches(
                    tv, eng, {(0, tv_price, "long")}), mismatches)

        # Identical entries admit every pair so the tiny exits really get scored.
        for close, price, delta, tier in ((1e-12, 1.05e-12, 1 / 21, "moderate"),
                                          (1e-12, 1.00005e-12, 1 / 20001, "excellent"),
                                          (0, 1e-14, 1, "moderate"), (0, 0, 0, "excellent")):
            with self.subTest(exit=(close, price)):
                tv = [lot(i * 900, exit_price=close) for i in range(6)]
                r = grade(tv, [replace(t, exit_price=price) for t in tv])
                self.assert_pairs(r, 6)
                self.assertEqual(r.exit_deltas, [delta] * 6)
                self.assertEqual((r.exit_p90, r.label), (delta, tier))


class InstrumentUnitTests(unittest.TestCase):
    def test_u1_mintick_scales_price_gates(self):
        # A 0.012 gap is just outside the first tick's entry allowance.
        tick = .0004
        tv = lot(0, exit_price=100)
        eng = replace(tv, entry_price=100.012, exit_price=99.988)
        scores = [grade([tv], [eng], mintick=size) for size in (tick, 2 * tick)]
        self.assertEqual([(r.entry_ok, r.exit_ok) for r in scores],
                         [(False, False), (True, True)])
        self.assertTrue(grade([tv], [eng], mintick=tick, parity_profile="production").exit_ok)
        for miss in (replace(tv, entry_price=100.12), replace(tv, exit_price=100.6)):
            self.assertEqual([grade([tv], [miss], mintick=size).label
                              for size in (tick, 2 * tick)], ["moderate", "strong"])
        for mark in (False, True):
            tv = replace(tv, open_mark=mark)
            eng = replace(tv, entry_price=100.18)
            self.assertEqual([grade([tv], [eng], mintick=size).matched_count
                              for size in (tick, 2 * tick)], [0, 1])
        self.assertEqual(scores[0].report_row()["unitsAbsent"],
                         ["point_value", "qty_step", "bar_seconds"])
        # The printed decimal boundary is inclusive, even at a price
        # far below the instrument used to calibrate the limit.
        boundary = replace(tv, open_mark=False, entry_price=1)
        self.assertEqual([grade([boundary], [replace(boundary, entry_price=price)],
                                mintick=tick).entry_ok
                          for price in (1.01131634, 1.011316340001)], [True, False])

    def test_u2_money_uses_tick_point_value_and_position_size(self):
        tick = .01

        def score(size, point, qty):
            tv = [lot(0, qty=qty, pnl=.015), lot(60, qty=qty)]
            eng = [replace(tv[0], pnl=.03), replace(tv[1], pnl=1.0075)]
            return grade(tv, eng, mintick=size, point_value=point).pnl_deltas

        # Doubling any factor filters the first trade and rounds the second.
        base = score(tick, 1, 1)
        self.assertEqual(len(base), 2)
        self.assertGreater(base[1], 0)
        self.assertEqual(score(2 * tick, 1, 1), [0.0])
        self.assertEqual(score(tick, 2, 1), [0.0])
        self.assertEqual(score(tick, 1, 2), [0.0])
        self.assertEqual(score(2 * tick, None, 1), base)

        # A FIFO split preserves the aggregate position size. Its 0.012
        # miss costs 0.4 ticks on three units, below the rounding allowance.
        tv = [lot(0, exit_time=120), lot(0, exit_time=180), lot(60, exit_time=180)]
        eng = [replace(tv[0], pnl=1.012), *tv[1:]]
        self.assertEqual(grade(tv, eng, mintick=tick, point_value=1).pnl_deltas, [0.0])

        # A tolerated exit gap explains a money change in points times
        # point value times position size, with the same rounding unit.
        tv = lot(0, qty=2)
        eng = replace(tv, exit_price=101.02, pnl=1.12)
        self.assertEqual(grade([tv], [eng], mintick=tick, point_value=3).pnl_deltas, [0.0])

        # Only the comparison on 102 units can absorb a miss just above
        # 0.005. First it is raw, then it is the normalized comparison.
        for tv_qty, eng_qty, proceeds in ((100, 102, 1.00505), (102, 100, .98535)):
            r = grade([lot(0, qty=tv_qty)], [lot(0, qty=eng_qty, pnl=proceeds)],
                      mintick=tick / 100, point_value=1)
            self.assertEqual(r.pnl_deltas, [0.0])

        # The same miss costs different numbers of ticks on the two sizes.
        for profile in ("strict", "production"):
            tv = [lot(0, pnl=100), lot(60, qty=2, pnl=100)]
            eng = [replace(t, pnl=100.015) for t in tv]
            for factor, tier in ((1, "strong"), (2, "excellent")):
                r = grade(tv, eng, mintick=tick, point_value=factor, parity_profile=profile)
                self.assertEqual(r.label, tier)
            eng = [replace(t, pnl=101.5) for t in tv]
            self.assertEqual([grade(tv, eng, mintick=tick, point_value=factor,
                                    parity_profile=profile).label for factor in (1, 2)],
                             ["moderate", "strong"])

    def test_u3_quantity_step_scales_normalization(self):
        step = .01
        tv, eng = lot(0, qty=103, pnl=103), lot(0, qty=100, pnl=100)
        narrow = grade([tv], [eng], qty_step=step)
        wide = grade([tv], [eng], qty_step=2 * step)
        self.assertEqual((narrow.pnl_ok, wide.pnl_ok), (False, True))
        self.assertTrue(wide.qty_ok)
        # A large position still fails a narrow step band even when this
        # absolute difference lies inside the old relative tolerance.
        large = grade([lot(0, qty=1003)], [lot(0, qty=1000)], qty_step=step)
        self.assertFalse(large.qty_ok)
        self.assertEqual(grade([tv], [eng], syminfo={"qty_step": 2 * step}).pnl_deltas,
                         [0.0])

    def test_u4_bar_seconds_scale_common_window(self):
        # MATCH_WINDOW_SECONDS governs the tail after an exact match.
        # The second entry is 1.5 long bars after that anchor.
        long_bar = rubric.MATCH_WINDOW_SECONDS
        bars = (long_bar // 4, long_bar)
        anchor = lot(0)
        tail = lot(3 * long_bar // 2)
        scores = [grade([anchor], [anchor, tail], bar_seconds=seconds)
                  for seconds in bars]
        self.assertEqual([(r.eng_count, r.count_abs_delta) for r in scores],
                         [(1, 0), (2, 1)])
        # Holding the anchor fixed, only the longer window admits the
        # later pair on both tapes for exact-time alignment.
        for seconds, count in zip(bars, (1, 2)):
            tv, eng = rubric.trim_to_common_match_window(
                [anchor, tail], [anchor, tail], [(anchor, anchor)], bar_seconds=seconds)
            self.assertEqual(len(rubric.align_by_time(tv, eng)), count)

    def test_u5_reference_allowances(self):
        # Exercise the original calibration on both versions of the grader.
        price = Fraction(lot(0).entry_price)
        self.assertEqual(rubric.entry_price_gate(price),
                         Fraction(str(rubric.ENTRY_PRICE_GATE_RATIO)) * price)
        self.assertEqual(rubric._common_window_ms([(lot(0), lot(0))])[1],
                         1000 * rubric.MATCH_WINDOW_SECONDS)
        for profile, entry, exit_ in (("strict", rubric.STRICT_ENTRY_DELTA, rubric.STRICT_EXIT_DELTA),
                                      ("production", rubric.PRODUCTION_ENTRY_DELTA,
                                       rubric.PRODUCTION_EXIT_DELTA)):
            policy = rubric.parity_for_profile(profile)
            self.assertEqual((policy["entry"], policy["exit"]), (entry, exit_))

        if hasattr(rubric, "REFERENCE_PRICE"):
            tick = rubric.REFERENCE_MINTICK
            for ticks, ratio in (
                (rubric.STRICT_ENTRY_TICKS, rubric.STRICT_ENTRY_DELTA),
                (rubric.STRICT_EXIT_TICKS, rubric.STRICT_EXIT_DELTA),
                (rubric.PRODUCTION_ENTRY_TICKS, rubric.PRODUCTION_ENTRY_DELTA),
                (rubric.PRODUCTION_EXIT_TICKS, rubric.PRODUCTION_EXIT_DELTA),
                (rubric.STRONG_ENTRY_TICKS, rubric.STRONG_ENTRY_DELTA),
                (rubric.STRONG_EXIT_TICKS, rubric.STRONG_EXIT_DELTA),
                (rubric.ENTRY_PRICE_GATE_TICKS, rubric.ENTRY_PRICE_GATE_RATIO),
            ):
                self.assertEqual(ticks * tick, Fraction(str(ratio)) * rubric.REFERENCE_PRICE)
            money = tick * rubric.REFERENCE_POINT_VALUE * rubric.REFERENCE_QTY
            self.assertEqual(rubric.PNL_NEAR_ZERO_TICKS * money,
                             Fraction(str(rubric.PNL_NEAR_ZERO_USD)))
            self.assertEqual(rubric.TV_PNL_ROUNDING_EPSILON_TICKS * money,
                             Fraction(str(rubric.TV_PNL_ROUNDING_EPSILON_USD)))
            for ticks, original in ((rubric.STRICT_PNL_TICKS, rubric.STRICT_PNL_DELTA),
                                    (rubric.PRODUCTION_PNL_TICKS, rubric.PRODUCTION_PNL_DELTA),
                                    (rubric.STRONG_PNL_TICKS, rubric.STRONG_PNL_DELTA)):
                self.assertEqual(ticks * money, Fraction(str(original)))
            self.assertEqual(rubric.QTY_NORM_STEPS * rubric.REFERENCE_QTY_STEP,
                             Fraction(str(rubric.QTY_NORM_BAND)) * rubric.REFERENCE_QTY)
            self.assertEqual(rubric.MATCH_WINDOW_BARS * rubric.REFERENCE_BAR_SECONDS,
                             rubric.MATCH_WINDOW_SECONDS)

    def test_u6_absent_units_keep_legacy_verdicts(self):
        tv = lot(0, qty=100)
        # The two controls run against the old module too. It predates
        # the reference constants and the missing-unit report field.
        for engine, expected in (
            ([replace(tv, qty=102, pnl=1.02), lot(3660)], ("excellent", True, True, True, True)),
            ([replace(tv, entry_price=100.012)], ("strong", False, True, True, True)),
            ([replace(tv, exit_price=102, pnl=2)], ("moderate", True, False, False, True)),
            ([replace(tv, qty=103)], ("weak", True, True, True, False)),
            ([replace(tv, entry_price=100.16)], ("minimal", False, False, False, True)),
        ):
            result = grade([tv], engine)
            self.assertEqual((result.label, result.entry_ok, result.exit_ok,
                              result.pnl_ok, result.qty_ok), expected)
            if hasattr(rubric, "REFERENCE_PRICE"):
                self.assertEqual(result.report_row()["unitsAbsent"],
                                 ["mintick", "point_value", "qty_step", "bar_seconds"])


if __name__ == "__main__":
    unittest.main()
