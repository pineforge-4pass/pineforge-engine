#!/usr/bin/env python3
"""Focused tests for fragmented-FIFO schedule metric eligibility."""

from __future__ import annotations

import argparse
import csv
import json
import sys
import tempfile
import unittest
from contextlib import redirect_stdout
from dataclasses import replace
from datetime import datetime, timedelta, timezone
from io import StringIO
from pathlib import Path
from unittest.mock import patch

from private_fixture_policy import fixture_available
from test_verify_corpus_count_rule import _analyze_tapes, _checked_path
from test_verify_corpus_trail_profile import TRADE_COLUMNS
from verify_corpus import (
    STRICT_ENTRY_DELTA,
    TradePair,
    _apply_declared_tier_override,
    _print_verification,
    analyze_strategy,
    consolidate_fragments,
    distinct_entry_fill_keys,
    distinct_entry_fill_mismatches,
    has_cross_entry_fifo_allocation,
    main,
    parse_trades,
    relative_max,
    schedule_exit_metrics,
    schedule_rows_for_gate,
)


def trade(
    number: int,
    entry_time: int,
    entry_price: float,
    exit_time: int,
    exit_price: float,
    *,
    direction: str = "long",
    qty: float = 1.0,
    pnl: float = 0.0,
    entry_signal: str = "",
    entry_identity: str = "",
) -> TradePair:
    return TradePair(
        direction=direction,
        entry_time=entry_time,
        entry_price=entry_price,
        exit_time=exit_time,
        exit_price=exit_price,
        qty=qty,
        pnl=pnl,
        trade_num=number,
        entry_signal=entry_signal,
        entry_identity=entry_identity,
    )


def _write_trade_pairs(path: Path, rows: list[TradePair], *, tv_timezone: bool) -> None:
    """Keep raw partial-close quantities and their actual broker events."""
    offset = timedelta(hours=8 if tv_timezone else 0)
    with _checked_path(path).open("x", encoding="utf-8", newline="") as handle:
        writer = csv.writer(handle)
        writer.writerow([*TRADE_COLUMNS, "Engine entry ID"])
        for row in rows:
            entry = datetime.fromtimestamp(row.entry_time, timezone.utc) + offset
            exit_time = datetime.fromtimestamp(row.exit_time, timezone.utc) + offset
            writer.writerow([
                row.trade_num, "Entry " + row.direction,
                entry.strftime("%Y-%m-%d %H:%M"), row.entry_signal,
                row.entry_price, row.qty, 0.0, 0.0, row.entry_identity,
            ])
            writer.writerow([
                row.trade_num, "Exit " + row.direction,
                exit_time.strftime("%Y-%m-%d %H:%M"), "",
                row.exit_price, row.qty, row.pnl, 0.0, "",
            ])


class FragmentConsolidationIdentityTests(unittest.TestCase):
    def test_distinct_tv_entry_signals_preserve_same_tick_trades(self) -> None:
        rows = [
            trade(221, 100, 4627.73, 100, 4627.73,
                  entry_signal="Long"),
            trade(222, 100, 4627.73, 100, 4627.73,
                  entry_signal="Close entry(s) order Short"),
        ]

        self.assertEqual(len(consolidate_fragments(rows)), 2)
        self.assertEqual(
            distinct_entry_fill_keys(rows), {(100, 4627.73, "long")})

    def test_engine_fragments_share_one_physical_identity(self) -> None:
        tv_rows = [
            trade(221, 100, 4627.73, 100, 4627.73,
                  entry_signal="Long"),
            trade(222, 100, 4627.73, 100, 4627.73,
                  entry_signal="Close entry(s) order Short"),
        ]
        engine_rows = [
            trade(221, 100, 4627.73, 100, 4627.73,
                  entry_identity="41"),
            trade(222, 100, 4627.73, 100, 4627.73,
                  entry_identity="41"),
        ]

        preserve = distinct_entry_fill_keys(tv_rows)
        self.assertEqual(
            len(consolidate_fragments(
                engine_rows, preserve_entry_keys=preserve,
                identity_field="entry_identity")), 1)
        self.assertEqual(
            distinct_entry_fill_mismatches(tv_rows, engine_rows, preserve), 1)

    def test_direction_substitution_fails_distinct_entry_identity(self) -> None:
        tv_rows = [
            trade(221, 100, 4627.73, 100, 4627.73,
                  entry_signal="Long"),
            trade(222, 100, 4627.73, 100, 4627.73,
                  entry_signal="Close entry(s) order Short"),
        ]
        engine_rows = [
            trade(221, 100, 4627.73, 100, 4627.73),
            trade(222, 100, 4627.73, 100, 4627.73, direction="short"),
        ]

        preserve = distinct_entry_fill_keys(tv_rows)
        self.assertEqual(
            distinct_entry_fill_mismatches(tv_rows, engine_rows, preserve), 1)

    def test_distinct_engine_incarnations_pass_identity_gate(self) -> None:
        tv_rows = [
            trade(221, 100, 4627.73, 100, 4627.73,
                  entry_signal="Long"),
            trade(222, 100, 4627.73, 100, 4627.73,
                  entry_signal="Close entry(s) order Short"),
        ]
        engine_rows = [
            trade(221, 100, 4627.73, 100, 4627.73,
                  entry_identity="41"),
            trade(222, 100, 4627.73, 100, 4627.73,
                  entry_identity="42"),
        ]

        preserve = distinct_entry_fill_keys(tv_rows)
        self.assertEqual(
            distinct_entry_fill_mismatches(tv_rows, engine_rows, preserve), 0)

    def test_tolerant_projection_preserves_fragmented_multiplicity(self) -> None:
        tv_rows = [
            trade(1, 100, 100.0, 200, 102.0, qty=0.25,
                  entry_signal="A"),
            trade(2, 100, 100.0, 250, 103.0, qty=0.75,
                  entry_signal="A"),
            trade(3, 100, 100.0, 300, 104.0, qty=1.0,
                  entry_signal="B"),
        ]
        engine_rows = [
            trade(1, 100, 100.000001, 200, 102.0, qty=0.25,
                  entry_identity="41"),
            trade(2, 100, 100.000001, 250, 103.0, qty=0.75,
                  entry_identity="41"),
            trade(3, 100, 100.000001, 300, 104.0, qty=1.0,
                  entry_identity="42"),
        ]

        preserve = distinct_entry_fill_keys(tv_rows)
        consolidated = consolidate_fragments(
            engine_rows, preserve_entry_keys=preserve,
            identity_field="entry_identity")

        self.assertEqual(len(consolidated), 2)
        self.assertEqual(
            [row.entry_identity for row in consolidated], ["41", "42"])
        self.assertEqual(
            distinct_entry_fill_mismatches(
                tv_rows, consolidated, preserve), 0)

    def test_tolerant_projection_rejects_just_outside_price(self) -> None:
        tv_rows = [
            trade(1, 100, 100.0, 200, 102.0, entry_signal="A"),
            trade(2, 100, 100.0, 200, 102.0, entry_signal="B"),
        ]
        engine_rows = [
            trade(1, 100, 100.0101, 200, 102.0, entry_identity="41"),
            trade(2, 100, 100.0101, 200, 102.0, entry_identity="42"),
        ]

        self.assertGreater(
            relative_max(100.0, 100.0101), STRICT_ENTRY_DELTA)
        preserve = distinct_entry_fill_keys(tv_rows)
        self.assertEqual(
            distinct_entry_fill_mismatches(
                tv_rows, engine_rows, preserve), 1)

    def test_tolerant_projection_uses_strict_boundary(self) -> None:
        def mismatches_at(tv_price: float, price: float) -> int:
            tv_rows = [
                trade(1, 100, tv_price, 200, 102.0, entry_signal="A"),
                trade(2, 100, tv_price, 200, 102.0, entry_signal="B"),
            ]
            engine_rows = [
                trade(1, 100, price, 200, 102.0, entry_identity="41"),
                trade(2, 100, price, 200, 102.0, entry_identity="42"),
            ]
            return distinct_entry_fill_mismatches(
                tv_rows, engine_rows, {(100, tv_price, "long")})

        for price, expected in ((9.999, 1), (9.999001, 0), (9.998999, 1)):
            with self.subTest(price=price):
                self.assertEqual(mismatches_at(10, price), expected)
        # Above 100 the larger denominator is the engine price: the upper
        # boundary is 1000000/9999, between these adjacent printed prices.
        self.assertEqual(mismatches_at(100, 100.0100010001), 0)
        self.assertEqual(mismatches_at(100, 100.01000100010002), 1)

    def test_tolerant_projection_fails_closed_on_non_transitive_overlap(
        self,
    ) -> None:
        low, middle, high = 100.0, 100.009, 100.018
        self.assertLess(relative_max(low, middle), STRICT_ENTRY_DELTA)
        self.assertLess(relative_max(middle, high), STRICT_ENTRY_DELTA)
        self.assertGreater(relative_max(low, high), STRICT_ENTRY_DELTA)
        tv_rows = [
            trade(1, 100, low, 200, 102.0, entry_signal="A1"),
            trade(2, 100, low, 200, 102.0, entry_signal="A2"),
            trade(3, 100, high, 200, 102.0, entry_signal="B1"),
            trade(4, 100, high, 200, 102.0, entry_signal="B2"),
        ]
        engine_rows = [
            trade(1, 100, middle, 200, 102.0, entry_identity="41"),
            trade(2, 100, middle, 200, 102.0, entry_identity="42"),
        ]

        preserve = distinct_entry_fill_keys(tv_rows)
        consolidated = consolidate_fragments(
            engine_rows, preserve_entry_keys=preserve,
            identity_field="entry_identity")

        self.assertEqual(len(consolidated), 2)
        self.assertEqual(
            distinct_entry_fill_mismatches(
                tv_rows, consolidated, preserve), 2)

    def test_exact_distinct_prices_win_inside_overlapping_tolerance(
        self,
    ) -> None:
        low, high = 100.0, 100.005
        self.assertLess(relative_max(low, high), STRICT_ENTRY_DELTA)
        tv_rows = [
            trade(1, 100, low, 200, 102.0, entry_signal="A1"),
            trade(2, 100, low, 200, 102.0, entry_signal="A2"),
            trade(3, 100, high, 200, 102.0, entry_signal="B1"),
            trade(4, 100, high, 200, 102.0, entry_signal="B2"),
        ]
        engine_rows = [
            trade(1, 100, low, 200, 102.0, entry_identity="41"),
            trade(2, 100, low, 200, 102.0, entry_identity="42"),
            trade(3, 100, high, 200, 102.0, entry_identity="43"),
            trade(4, 100, high, 200, 102.0, entry_identity="44"),
        ]

        preserve = distinct_entry_fill_keys(tv_rows)
        consolidated = consolidate_fragments(
            engine_rows, preserve_entry_keys=preserve,
            identity_field="entry_identity")

        self.assertEqual(len(preserve), 2)
        self.assertEqual(len(consolidated), 4)
        self.assertEqual(
            distinct_entry_fill_mismatches(
                tv_rows, consolidated, preserve), 0)

    # A calc_on_order_fills refill cascade of unique-id adds, as TradingView
    # exported it (tests/fixtures/coof_cascade_identity, BINANCE:BTCUSDT 15,
    # the 2025-04-05 08:45 UTC bar): L0 and L1 fill at the open, L2 at the
    # high one tick above it, L3 at the low. The open is a proven two-Signal
    # key; the high is a one-Signal key inside the strict entry tolerance.
    CASCADE_OPEN, CASCADE_HIGH, CASCADE_LOW = 83566.71, 83566.72, 83505.69

    def cascade_tv_rows(self) -> list[TradePair]:
        return [
            trade(1, 100, self.CASCADE_OPEN, 200, 83600.0, entry_signal="L0"),
            trade(2, 100, self.CASCADE_OPEN, 200, 83600.0, entry_signal="L1"),
            trade(3, 100, self.CASCADE_HIGH, 200, 83600.0, entry_signal="L2"),
            trade(4, 100, self.CASCADE_LOW, 200, 83600.0, entry_signal="L3"),
        ]

    def test_exact_unproven_neighbour_keeps_its_own_entry(self) -> None:
        tv_rows = self.cascade_tv_rows()
        self.assertLess(
            relative_max(self.CASCADE_OPEN, self.CASCADE_HIGH),
            STRICT_ENTRY_DELTA)
        engine_rows = [
            trade(1, 100, self.CASCADE_OPEN, 200, 83600.0,
                  entry_identity="41"),
            trade(2, 100, self.CASCADE_OPEN, 200, 83600.0,
                  entry_identity="42"),
            trade(3, 100, self.CASCADE_HIGH, 200, 83600.0,
                  entry_identity="43"),
            trade(4, 100, self.CASCADE_LOW, 200, 83600.0,
                  entry_identity="44"),
        ]

        preserve = distinct_entry_fill_keys(tv_rows)
        self.assertEqual(preserve, {(100, self.CASCADE_OPEN, "long")})
        self.assertEqual(
            distinct_entry_fill_mismatches(tv_rows, engine_rows, preserve), 0)

    def test_exact_unproven_neighbour_cannot_hide_a_merged_entry(self) -> None:
        tv_rows = self.cascade_tv_rows()
        engine_rows = [
            trade(1, 100, self.CASCADE_OPEN, 200, 83600.0, qty=2.0,
                  entry_identity="41"),
            trade(3, 100, self.CASCADE_HIGH, 200, 83600.0,
                  entry_identity="43"),
            trade(4, 100, self.CASCADE_LOW, 200, 83600.0,
                  entry_identity="44"),
        ]

        preserve = distinct_entry_fill_keys(tv_rows)
        self.assertEqual(
            distinct_entry_fill_mismatches(tv_rows, engine_rows, preserve), 1)

    def test_drifted_neighbour_cannot_hide_a_merged_entry(self) -> None:
        tv_rows = self.cascade_tv_rows()
        drifted = self.CASCADE_HIGH + 0.001
        self.assertLess(
            relative_max(self.CASCADE_OPEN, drifted), STRICT_ENTRY_DELTA)
        self.assertLess(
            relative_max(self.CASCADE_HIGH, drifted), STRICT_ENTRY_DELTA)
        engine_rows = [
            trade(1, 100, self.CASCADE_OPEN, 200, 83600.0, qty=2.0,
                  entry_identity="41"),
            trade(3, 100, drifted, 200, 83600.0, entry_identity="43"),
            trade(4, 100, self.CASCADE_LOW, 200, 83600.0,
                  entry_identity="44"),
        ]

        preserve = distinct_entry_fill_keys(tv_rows)
        self.assertEqual(
            distinct_entry_fill_mismatches(tv_rows, engine_rows, preserve), 1)

    def test_drifted_correct_engine_fails_closed_as_ambiguous(self) -> None:
        tv_rows = self.cascade_tv_rows()
        drifted = self.CASCADE_HIGH + 0.001
        engine_rows = [
            trade(1, 100, self.CASCADE_OPEN, 200, 83600.0,
                  entry_identity="41"),
            trade(2, 100, self.CASCADE_OPEN, 200, 83600.0,
                  entry_identity="42"),
            trade(3, 100, drifted, 200, 83600.0, entry_identity="43"),
            trade(4, 100, self.CASCADE_LOW, 200, 83600.0,
                  entry_identity="44"),
        ]

        preserve = distinct_entry_fill_keys(tv_rows)
        self.assertEqual(
            distinct_entry_fill_mismatches(tv_rows, engine_rows, preserve), 1)

    def test_extra_entry_at_exact_neighbour_is_not_merged_away(self) -> None:
        tv_csv = ["Trade #,Type,Date and time,Signal,Price,Qty,Net PnL"]
        engine_csv = ["Trade #,Type,Date and time,Price,Qty,Net PnL,"
                      "Engine entry incarnation"]
        number = 0

        def add(entry: str, exit_: str, price: float, signal: str,
                identities: list[str]) -> None:
            nonlocal number
            tv_number = len(tv_csv) // 2 + 1
            tv_csv.append(f"{tv_number},Exit long,{exit_},X,{price + 1},1,1")
            tv_csv.append(f"{tv_number},Entry long,{entry},{signal},{price},"
                          f"1,1")
            for identity in identities:
                number += 1
                engine_csv.append(f"{number},Exit long,{exit_},{price + 1},"
                                  f"1,1,")
                engine_csv.append(f"{number},Entry long,{entry},{price},1,1,"
                                  f"{identity}")

        for hour in range(40):
            day = f"2025-01-0{1 + hour // 24}"
            add(f"{day} {hour % 24:02d}:00", f"{day} {hour % 24:02d}:30",
                50.0 + hour, f"F{hour}", [str(1000 + hour)])
        add("2025-01-03 00:00", "2025-01-03 00:30", 100.0, "L0", ["41"])
        add("2025-01-03 00:00", "2025-01-03 00:30", 100.0, "L1", ["42"])
        add("2025-01-03 00:00", "2025-01-03 00:30", 100.005, "L2",
            ["43", "44"])

        with tempfile.TemporaryDirectory() as tmp:
            strategy = Path(tmp) / "extra-neighbour-entry"
            strategy.mkdir()
            (strategy / "inputs.json").write_text(
                json.dumps({"tv_trades_csv_tz": "utc"}), encoding="utf-8")
            (strategy / "tv_trades.csv").write_text(
                "\n".join(tv_csv) + "\n", encoding="utf-8")
            (strategy / "engine_trades.csv").write_text(
                "\n".join(engine_csv) + "\n", encoding="utf-8")

            result = analyze_strategy(strategy)

        self.assertTrue(result.distinct_entry_identity_ok)
        self.assertEqual((result.tv_count, result.eng_count), (43, 44))
        self.assertEqual(result.count_abs_delta, 1)
        self.assertNotEqual(result.label, "excellent")

    def test_tolerant_projection_keeps_time_and_direction_exact(self) -> None:
        tv_rows = [
            trade(1, 100, 100.0, 200, 102.0, entry_signal="A"),
            trade(2, 100, 100.0, 200, 102.0, entry_signal="B"),
        ]
        preserve = distinct_entry_fill_keys(tv_rows)

        for entry_time, direction in [(101, "long"), (100, "short")]:
            with self.subTest(entry_time=entry_time, direction=direction):
                engine_rows = [
                    trade(1, entry_time, 100.000001, 200, 102.0,
                          direction=direction, entry_identity="41"),
                    trade(2, entry_time, 100.000001, 200, 102.0,
                          direction=direction, entry_identity="42"),
                ]
                self.assertEqual(
                    distinct_entry_fill_mismatches(
                        tv_rows, engine_rows, preserve), 1)

    def test_missing_engine_identity_fails_closed_despite_matching_rows(self) -> None:
        tv_rows = [
            trade(1, 100, 10.0, 200, 12.0, qty=0.25,
                  entry_signal="A"),
            trade(2, 100, 10.0, 200, 12.0, qty=0.75,
                  entry_signal="A"),
            trade(3, 100, 10.0, 200, 12.0, qty=1.0,
                  entry_signal="B"),
        ]
        engine_rows = [
            trade(1, 100, 10.0, 200, 12.0, qty=1.0),
            trade(2, 100, 10.0, 200, 12.0, qty=1.0),
        ]

        preserve = distinct_entry_fill_keys(tv_rows)
        self.assertEqual(
            distinct_entry_fill_mismatches(tv_rows, engine_rows, preserve), 1)

    def test_same_signal_fragments_still_merge(self) -> None:
        rows = [
            trade(1, 100, 10.0, 200, 12.0, qty=0.25,
                  entry_signal="Long"),
            trade(2, 100, 10.0, 200, 12.0, qty=0.75,
                  entry_signal="Long"),
        ]

        merged = consolidate_fragments(rows)
        self.assertEqual(len(merged), 1)
        self.assertEqual(merged[0].qty, 1.0)
        self.assertEqual(merged[0].entry_signal, "Long")

    def test_mixed_unique_and_repeated_signals_preserve_physical_buckets(self) -> None:
        rows = [
            trade(1, 100, 10.0, 200, 12.0, qty=0.25,
                  entry_signal="Grid_L35"),
            trade(2, 100, 10.0, 200, 12.0, qty=0.75,
                  entry_signal="Grid_L35"),
            trade(3, 100, 10.0, 200, 12.0, qty=1.0,
                  entry_signal="Grid_L36"),
        ]

        self.assertEqual(
            distinct_entry_fill_keys(rows), {(100, 10.0, "long")})
        merged = consolidate_fragments(rows)
        self.assertEqual(len(merged), 2)
        self.assertEqual([trade.entry_signal for trade in merged],
                         ["Grid_L35", "Grid_L36"])
        self.assertEqual([trade.qty for trade in merged], [1.0, 1.0])

    def test_mixed_signal_identity_cannot_false_certify_one_engine_row(self) -> None:
        tv_rows = [
            trade(1, 100, 10.0, 200, 12.0, qty=0.25,
                  entry_signal="Grid_L35"),
            trade(2, 100, 10.0, 200, 12.0, qty=0.75,
                  entry_signal="Grid_L35"),
            trade(3, 100, 10.0, 200, 12.0, qty=1.0,
                  entry_signal="Grid_L36"),
        ]
        engine_rows = [trade(1, 100, 10.0, 200, 12.0, qty=2.0)]

        preserve = distinct_entry_fill_keys(tv_rows)
        tv_consolidated = consolidate_fragments(
            tv_rows, preserve_entry_keys=preserve)
        engine_consolidated = consolidate_fragments(
            engine_rows, preserve_entry_keys=preserve)

        self.assertEqual(len(tv_consolidated), 2)
        self.assertEqual(len(engine_consolidated), 1)
        self.assertEqual(
            distinct_entry_fill_mismatches(
                tv_consolidated, engine_consolidated, preserve),
            1,
        )

    def test_parser_retains_entry_side_signal(self) -> None:
        with tempfile.TemporaryDirectory() as tmp:
            path = Path(tmp) / "trades.csv"
            path.write_text(
                "Trade #,Type,Date and time,Signal,Price,Qty,Net PnL\n"
                "1,Exit long,2025-01-01 00:00,Short,100,1,0\n"
                "1,Entry long,2025-01-01 00:00,"
                "Close entry(s) order Short,100,1,0\n",
                encoding="utf-8",
            )

            parsed = parse_trades(path, tz=timezone.utc)

        self.assertEqual(len(parsed), 1)
        self.assertEqual(
            parsed[0].entry_signal, "Close entry(s) order Short")

    def test_parser_retains_engine_entry_incarnation(self) -> None:
        with tempfile.TemporaryDirectory() as tmp:
            path = Path(tmp) / "engine_trades.csv"
            path.write_text(
                "Trade #,Type,Date and time,Price,Qty,Net PnL,"
                "Engine entry incarnation\n"
                "1,Exit long,2025-01-01 00:00,100,1,0,41\n"
                "1,Entry long,2025-01-01 00:00,100,1,0,41\n",
                encoding="utf-8",
            )

            parsed = parse_trades(path, tz=timezone.utc)

        self.assertEqual(len(parsed), 1)
        self.assertEqual(parsed[0].entry_identity, "41")

    def test_end_to_end_engine_identity_matrix(self) -> None:
        tv_csv = (
            "Trade #,Type,Date and time,Signal,Price,Qty,Net PnL\n"
            "1,Exit long,2025-08-15 12:45,X,100,0.5,0\n"
            "1,Entry long,2025-08-15 12:45,A,100,0.5,0\n"
            "2,Exit long,2025-08-15 12:45,X,100,0.5,0\n"
            "2,Entry long,2025-08-15 12:45,A,100,0.5,0\n"
            "3,Exit long,2025-08-15 12:45,X,100,1,0\n"
            "3,Entry long,2025-08-15 12:45,B,100,1,0\n"
        )
        scenarios = {
            "same-incarnation": (
                "Trade #,Type,Date and time,Price,Qty,Net PnL,"
                "Engine entry incarnation\n"
                "1,Exit long,2025-08-15 12:45,100,0.5,0,41\n"
                "1,Entry long,2025-08-15 12:45,100,0.5,0,41\n"
                "2,Exit long,2025-08-15 12:45,100,0.5,0,41\n"
                "2,Entry long,2025-08-15 12:45,100,0.5,0,41\n",
                "weak", 1, False, 1,
            ),
            "every-row-and-distinct-incarnations": (
                "Trade #,Type,Date and time,Price,Qty,Net PnL,"
                "Engine entry incarnation\n"
                "1,Exit long,2025-08-15 12:45,100,0.5,0,41\n"
                "1,Entry long,2025-08-15 12:45,100,0.5,0,41\n"
                "2,Exit long,2025-08-15 12:45,100,0.5,0,41\n"
                "2,Entry long,2025-08-15 12:45,100,0.5,0,41\n"
                "3,Exit long,2025-08-15 12:45,100,1,0,42\n"
                "3,Entry long,2025-08-15 12:45,100,1,0,42\n",
                "excellent", 0, True, 0,
            ),
            # expectation corrected: excellent -> strong, because excellent means
            # every trade (the head of verify_corpus.py):
            # ours prints TradingView's first two trades as one, and below another entry price.
            "distinct-incarnations": (
                "Trade #,Type,Date and time,Price,Qty,Net PnL,"
                "Engine entry incarnation\n"
                "1,Exit long,2025-08-15 12:45,100,1,0,41\n"
                "1,Entry long,2025-08-15 12:45,100,1,0,41\n"
                "2,Exit long,2025-08-15 12:45,100,1,0,42\n"
                "2,Entry long,2025-08-15 12:45,100,1,0,42\n",
                "strong", 0, True, 0,
            ),
            "tolerant-distinct-incarnations": (
                "Trade #,Type,Date and time,Price,Qty,Net PnL,"
                "Engine entry incarnation\n"
                "1,Exit long,2025-08-15 12:45,100,1,0,41\n"
                "1,Entry long,2025-08-15 12:45,100.000001,1,0,41\n"
                "2,Exit long,2025-08-15 12:45,100,1,0,42\n"
                "2,Entry long,2025-08-15 12:45,100.000001,1,0,42\n",
                "strong", 0, True, 0,
            ),
            "missing-identity": (
                "Trade #,Type,Date and time,Price,Qty,Net PnL\n"
                "1,Exit long,2025-08-15 12:45,100,1,0\n"
                "1,Entry long,2025-08-15 12:45,100,1,0\n"
                "2,Exit long,2025-08-15 12:45,100,1,0\n"
                "2,Entry long,2025-08-15 12:45,100,1,0\n",
                "strong", 0, False, 1,
            ),
        }

        for name, (
            engine_csv, expected_label, expected_count_delta,
            expected_identity_ok, expected_identity_delta,
        ) in scenarios.items():
            with self.subTest(name=name), tempfile.TemporaryDirectory() as tmp:
                strategy = Path(tmp) / name
                strategy.mkdir()
                (strategy / "inputs.json").write_text(
                    json.dumps({"tv_trades_csv_tz": "utc"}),
                    encoding="utf-8",
                )
                (strategy / "tv_trades.csv").write_text(
                    tv_csv, encoding="utf-8")
                (strategy / "engine_trades.csv").write_text(
                    engine_csv, encoding="utf-8")

                result = analyze_strategy(strategy)

            self.assertEqual(result.label, expected_label)
            self.assertEqual(result.count_abs_delta, expected_count_delta)
            self.assertEqual(
                result.distinct_entry_identity_ok, expected_identity_ok)
            self.assertEqual(
                result.distinct_entry_mismatches, expected_identity_delta)

    def test_identity_collision_outside_declared_interior_is_excluded(
        self,
    ) -> None:
        with tempfile.TemporaryDirectory() as tmp:
            strategy = Path(tmp) / "outside-interior"
            strategy.mkdir()
            (strategy / "inputs.json").write_text(
                json.dumps({"tv_trades_csv_tz": "utc", "trim_bars": 1}),
                encoding="utf-8",
            )
            (strategy / "ohlcv.csv").write_text(
                "timestamp,open\n"
                "1735689600,1\n"
                "1735693200,1\n"
                "1735696800,1\n"
                "1735700400,1\n"
                "1735704000,1\n",
                encoding="utf-8",
            )
            (strategy / "tv_trades.csv").write_text(
                "Trade #,Type,Date and time,Signal,Price,Qty,Net PnL\n"
                "1,Exit long,2025-01-01 00:00,X,100,0.5,0\n"
                "1,Entry long,2025-01-01 00:00,A,100,0.5,0\n"
                "2,Exit long,2025-01-01 00:00,X,100,0.5,0\n"
                "2,Entry long,2025-01-01 00:00,A,100,0.5,0\n"
                "3,Exit long,2025-01-01 00:00,X,100,1,0\n"
                "3,Entry long,2025-01-01 00:00,B,100,1,0\n",
                encoding="utf-8",
            )
            (strategy / "engine_trades.csv").write_text(
                "Trade #,Type,Date and time,Price,Qty,Net PnL\n"
                "1,Exit long,2025-01-01 00:00,100,1,0\n"
                "1,Entry long,2025-01-01 00:00,100,1,0\n"
                "2,Exit long,2025-01-01 00:00,100,1,0\n"
                "2,Entry long,2025-01-01 00:00,100,1,0\n",
                encoding="utf-8",
            )

            result = analyze_strategy(strategy)

        self.assertIsNotNone(result.bounds)
        self.assertEqual(result.tv_gate_count, 0)
        self.assertEqual(result.eng_gate_count, 0)
        self.assertEqual(result.count_abs_delta, 0)
        self.assertEqual(result.net_count_abs_delta, 0)
        self.assertTrue(result.count_ok)
        self.assertTrue(result.distinct_entry_identity_ok)
        self.assertEqual(result.distinct_entry_mismatches, 0)
        # expectation corrected: excellent -> strong, because excellent means
        # every trade (the head of verify_corpus.py):
        # the edge bars don't excuse that ours prints two of the trades as one.
        self.assertEqual(result.label, "strong")

    def test_identity_gate_blocks_false_excellent_direction_substitution(
        self,
    ) -> None:
        with tempfile.TemporaryDirectory() as tmp:
            strategy = Path(tmp) / "identity-substitution"
            strategy.mkdir()
            (strategy / "inputs.json").write_text(
                json.dumps({"tv_trades_csv_tz": "utc"}),
                encoding="utf-8",
            )
            (strategy / "tv_trades.csv").write_text(
                "Trade #,Type,Date and time,Signal,Price,Qty,Net PnL\n"
                "1,Exit long,2025-08-15 12:45,Short,100,1,0\n"
                "1,Entry long,2025-08-15 12:45,Long,100,1,0\n"
                "2,Exit long,2025-08-15 12:45,Short,100,1,0\n"
                "2,Entry long,2025-08-15 12:45,"
                "Close entry(s) order Short,100,1,0\n",
                encoding="utf-8",
            )
            (strategy / "engine_trades.csv").write_text(
                "Trade #,Type,Date and time,Price,Qty,Net PnL\n"
                "1,Exit long,2025-08-15 12:45,100,1,0\n"
                "1,Entry long,2025-08-15 12:45,100,1,0\n"
                "2,Exit short,2025-08-15 12:45,100,1,0\n"
                "2,Entry short,2025-08-15 12:45,100,1,0\n",
                encoding="utf-8",
            )

            result = analyze_strategy(strategy)

        self.assertEqual(result.tv_count, 2)
        self.assertEqual(result.eng_count, 2)
        # expectation corrected: 0 -> 2, because the unmatched long and short
        # are separate mismatches despite equal gated list sizes.
        self.assertEqual(result.count_abs_delta, 2)
        self.assertEqual(result.net_count_abs_delta, 0)
        self.assertFalse(result.count_ok)
        self.assertEqual(result.unmatched_in_window, 1)
        # expectation corrected: True -> False, because one of two TV trades is below the 99% coverage floor.
        self.assertFalse(result.coverage_ok)
        self.assertFalse(result.distinct_entry_identity_ok)
        self.assertEqual(result.distinct_entry_mismatches, 1)
        # expectation corrected: 0 -> 1 and strong -> weak, because both
        # unmatched trades count against the two-trade compared population.
        self.assertEqual(result.count_delta, 1.0)
        self.assertEqual(result.report_row()["count_delta"], 1.0)
        self.assertEqual(result.label, "weak")


PRIVATE_FIXTURE_SKIP_LITERAL = "SKIP private fixtures not present: "

# The private-fixture PRs move tests/fixtures/coof_cascade_identity/ out of
# the public tree; the tape controls below skip with the project's pinned
# literal when their input is absent, and every other control in this file --
# the ones that read the tree or build their own world -- keeps running.
_coof_cascade_tape = (Path(__file__).resolve().parents[1] / "tests" / "fixtures"
                      / "coof_cascade_identity" / "w7-coof-cascade-identity")
_coof_cascade_skip = unittest.skipUnless(
    fixture_available(_coof_cascade_tape.exists(),
                      _coof_cascade_tape.relative_to(Path(__file__).resolve().parents[1])),
    PRIVATE_FIXTURE_SKIP_LITERAL + "tests/fixtures/coof_cascade_identity/w7-coof-cascade-identity")


@_coof_cascade_skip
class CoofCascadeIdentityTapeTests(unittest.TestCase):
    """TradingView's tape of a calc_on_order_fills refill cascade and the
    engine's trades for it (tests/fixtures/coof_cascade_identity/README.md)."""

    PROBE = (Path(__file__).resolve().parents[1] / "tests" / "fixtures"
             / "coof_cascade_identity" / "w7-coof-cascade-identity")

    def test_tape_holds_one_signal_entries_beside_proven_keys(self) -> None:
        tv = parse_trades(self.PROBE / "tv_trades.csv",
                          tz=timezone(timedelta(hours=8)))
        proven = distinct_entry_fill_keys(tv)
        neighbours = {
            (t.entry_time, t.entry_price, t.direction) for t in tv
            if (t.entry_time, t.entry_price, t.direction) not in proven
            and any(key[0] == t.entry_time and key[2] == t.direction
                    and relative_max(key[1], t.entry_price)
                    < STRICT_ENTRY_DELTA for key in proven)
        }

        self.assertEqual(len(tv), 72)
        self.assertEqual(len(proven), 18)
        self.assertEqual(sorted(price for _, price, _ in neighbours),
                         [83566.72, 83757.42])

    def test_refill_cascade_tape_catches_a_merged_entry(self) -> None:
        tv = parse_trades(self.PROBE / "tv_trades.csv",
                          tz=timezone(timedelta(hours=8)))
        engine = parse_trades(self.PROBE / "engine_trades.csv",
                              tz=timezone.utc)
        proven = distinct_entry_fill_keys(tv)
        bar = int(datetime(2025, 4, 5, 8, 45, tzinfo=timezone.utc).timestamp())
        tv_bar = [t for t in tv if t.entry_time == bar]
        merged = [
            replace(t, entry_identity="41") if t.entry_identity == "42" else t
            for t in engine if t.entry_time == bar
        ]

        self.assertEqual(sorted(t.entry_identity for t in merged),
                         ["41", "41", "43", "44"])
        self.assertEqual(
            distinct_entry_fill_mismatches(tv_bar, merged, proven), 1)

    def test_refill_cascade_tape_certifies_every_physical_entry(self) -> None:
        result = analyze_strategy(self.PROBE)

        self.assertEqual((result.tv_count, result.eng_count), (72, 72))
        self.assertEqual(result.count_abs_delta, 0)
        self.assertTrue(result.distinct_entry_identity_ok)
        self.assertEqual(result.distinct_entry_mismatches, 0)
        self.assertEqual(result.label, "excellent")


class FragmentedFifoEligibilityTests(unittest.TestCase):
    retain_artifacts: Path | None = None

    def test_gross_count_limit_blocks_fifo_metric_replacement(self) -> None:
        if self.retain_artifacts is None:
            temporary = tempfile.TemporaryDirectory(prefix="verify-corpus-fifo-")
            self.addCleanup(temporary.cleanup)
            run_root = _checked_path(Path(temporary.name))
        else:
            run_root = _checked_path(Path(tempfile.mkdtemp(
                prefix="verify-corpus-fifo-", dir=_checked_path(self.retain_artifacts)
            )))
        start = int(datetime(2025, 1, 1, tzinfo=timezone.utc).timestamp())
        results = []
        for substitutions in (2, 3):
            tv_rows = []
            engine_rows = []
            moved = set((10, 20, 30)[:substitutions])
            for group in range(50):
                base = start + group * 2 * 86400
                for entry_index in range(2):
                    entry_time = base + entry_index * 12 * 3600
                    engine_entry_time = entry_time + (
                        6 * 3600 if group in moved and entry_index == 0 else 0
                    )
                    # Same exit schedule, different allocation across the two
                    # entry fills: TV consolidates to 115/125, engine to 125/115.
                    for exit_index, exit_price in enumerate((110.0, 130.0)):
                        tv_qty = 0.75 if entry_index == exit_index else 0.25
                        engine_qty = 1.0 - tv_qty
                        exit_time = base + (24 + exit_index * 12) * 3600
                        number = len(tv_rows) + 1
                        tv_rows.append(trade(
                            number, entry_time, 100.0, exit_time, exit_price,
                            qty=tv_qty, pnl=(exit_price - 100.0) * tv_qty,
                            entry_signal=f"entry-{group}-{entry_index}",
                        ))
                        engine_rows.append(trade(
                            number, engine_entry_time, 100.0, exit_time, exit_price,
                            qty=engine_qty, pnl=(exit_price - 100.0) * engine_qty,
                            entry_identity=f"engine-{group}-{entry_index}",
                        ))
            self.assertTrue(has_cross_entry_fifo_allocation(tv_rows))
            self.assertTrue(has_cross_entry_fifo_allocation(engine_rows))
            schedule_exit, schedule_pnl = schedule_exit_metrics(tv_rows, engine_rows)
            self.assertEqual(schedule_exit, [0.0] * 100)
            self.assertEqual(schedule_pnl, [0.0])

            result, row, cli = _analyze_tapes(
                run_root, f"fifo-{substitutions}", tv_rows, engine_rows,
                write_trades=_write_trade_pairs,
            )
            self.assertEqual((result.tv_gate_count, result.eng_gate_count), (100, 100))
            self.assertEqual(result.gating_matched_count, 100 - substitutions)
            self.assertEqual(result.count_abs_delta, 2 * substitutions)
            self.assertEqual(result.net_count_abs_delta, 0)
            self.assertEqual(result.entry_p90, 0.0)
            self.assertEqual(result.coverage, (100 - substitutions) / 100)
            self.assertGreaterEqual(result.coverage, 0.95)
            self.assertFalse(result.coverage_ok)  # Excellent still requires 99%.
            self.assertTrue(result.distinct_entry_identity_ok)
            if substitutions == 2:
                self.assertEqual((result.exit_p90, result.pnl_p90), (0.0, 0.0))
                self.assertEqual(row["metric_observations"]["exit"], 100)
                self.assertEqual(result.label, "strong")
                self.assertEqual(cli["exit"], 0)
            else:
                # On the previous grader this is the first failing assertion:
                # net zero wrongly enables the perfect schedule at 6% gross.
                self.assertAlmostEqual(
                    result.exit_p90, 0.08,
                    msg="gross count at the 6% limit must block FIFO replacement",
                )
                self.assertAlmostEqual(result.pnl_p90, 2 / 3)
                self.assertEqual(row["metric_observations"]["exit"], 97)
                self.assertEqual(row["metric_observations"]["pnl"], 97)
                self.assertEqual(result.label, "moderate")
                self.assertEqual(cli["exit"], 1)
            results.append((result, substitutions))

        for result, substitutions in results:
            self.assertEqual(result.count_delta, 2 * substitutions / 100)

    def test_true_fifo_requires_split_entry_and_cross_entry_exit(self) -> None:
        rows = [
            trade(1, 100, 10.0, 200, 12.0, qty=0.5),
            trade(2, 100, 10.0, 300, 14.0, qty=0.5),
            trade(3, 150, 11.0, 300, 14.0, qty=1.0),
        ]
        self.assertTrue(has_cross_entry_fifo_allocation(rows))

    def test_margin_fragments_are_not_fifo_allocation(self) -> None:
        rows = [
            trade(1, 100, 10.0, 200, 9.0, qty=0.1),
            trade(2, 100, 10.0, 250, 8.0, qty=0.9),
            trade(3, 300, 11.0, 400, 12.0, qty=1.0),
        ]
        self.assertFalse(has_cross_entry_fifo_allocation(rows))

    def test_shared_exit_without_split_entry_needs_no_rescue(self) -> None:
        rows = [
            trade(1, 100, 10.0, 300, 14.0),
            trade(2, 150, 11.0, 300, 14.0),
        ]
        self.assertFalse(has_cross_entry_fifo_allocation(rows))

    def test_same_exit_qty_fragments_do_not_create_fifo_allocation(self) -> None:
        rows = [
            trade(1, 100, 10.0, 300, 14.0, qty=0.01),
            trade(2, 100, 10.0, 300, 14.0, qty=0.99),
            trade(3, 150, 11.0, 300, 14.0),
        ]
        self.assertFalse(has_cross_entry_fifo_allocation(rows))

    def test_unrelated_split_and_shared_exit_do_not_compose(self) -> None:
        rows = [
            # One isolated margin-fragmented entry.
            trade(1, 100, 10.0, 200, 9.0, qty=0.1),
            trade(2, 100, 10.0, 250, 8.0, qty=0.9),
            # A separate shared exit whose owners are not fragmented.
            trade(3, 300, 11.0, 500, 14.0),
            trade(4, 350, 12.0, 500, 14.0),
        ]
        self.assertFalse(has_cross_entry_fifo_allocation(rows))

    def test_schedule_rows_include_matched_counterpart_not_in_gate(self) -> None:
        tv_scored = trade(3, 100, 10.0, 200, 11.0)
        eng_scored = trade(3, 90, 10.0, 200, 11.0)
        tv_raw = [
            trade(1, 80, 8.0, 180, 9.0),
            trade(2, 95, 9.5, 195, 10.5),
            tv_scored,
            trade(4, 120, 12.0, 220, 13.0),
        ]
        eng_raw = [
            trade(1, 70, 7.0, 170, 8.0),
            eng_scored,
            trade(2, 95, 9.5, 195, 10.5),
            trade(4, 110, 12.0, 220, 13.0),
        ]

        tv_rows, eng_rows = schedule_rows_for_gate(
            tv_raw,
            eng_raw,
            [tv_scored],
            [],
            [(tv_scored, eng_scored)],
        )

        self.assertEqual([row.entry_time for row in tv_rows], [100])
        self.assertEqual([row.entry_time for row in eng_rows], [90])

    def test_empty_gate_keeps_complete_raw_schedules(self) -> None:
        tv_raw = [trade(1, 100, 10.0, 200, 11.0)]
        eng_raw = [trade(1, 90, 10.0, 200, 11.0)]
        tv_rows, eng_rows = schedule_rows_for_gate(tv_raw, eng_raw, [], [], [])
        self.assertIs(tv_rows, tv_raw)
        self.assertIs(eng_rows, eng_raw)

    def test_schedule_eligibility_ignores_fifo_outside_gate(self) -> None:
        tv_raw = [trade(1, 100, 10.0, 200, 12.0)]
        eng_raw = [
            # A genuine FIFO collision outside the scored window.
            trade(1, 10, 8.0, 20, 9.0, qty=0.5),
            trade(2, 10, 8.0, 30, 10.0, qty=0.5),
            trade(3, 15, 9.0, 30, 10.0),
            # The only engine row inside the scored window.
            trade(4, 100, 10.0, 200, 12.0),
        ]
        self.assertTrue(has_cross_entry_fifo_allocation(eng_raw))

        tv_rows, eng_rows = schedule_rows_for_gate(
            tv_raw,
            eng_raw,
            [tv_raw[-1]],
            [eng_raw[-1]],
            [(tv_raw[-1], eng_raw[-1])],
        )

        self.assertFalse(has_cross_entry_fifo_allocation(tv_rows))
        self.assertFalse(has_cross_entry_fifo_allocation(eng_rows))

    def test_schedule_metrics_penalize_engine_surplus_at_shared_exit(self) -> None:
        tv_raw = [trade(1, 100, 10.0, 200, 12.0, qty=1.0, pnl=2.0)]
        eng_raw = [trade(1, 100, 10.0, 200, 12.0, qty=2.0, pnl=2.0)]

        exit_deltas, pnl_deltas = schedule_exit_metrics(tv_raw, eng_raw)

        self.assertEqual(exit_deltas, [0.0, 1.0])
        self.assertEqual(pnl_deltas, [0.0])


class DeclaredTierOverrideTests(unittest.TestCase):
    CSV_HEADER = (
        "Trade #,Type,Date and time,Price,Position size (qty),Net P&L USD\n"
    )

    def setUp(self) -> None:
        self.temp = tempfile.TemporaryDirectory()
        self.root = Path(self.temp.name)

    def tearDown(self) -> None:
        self.temp.cleanup()

    def strategy(
        self,
        name: str,
        meta: dict,
        *,
        tv_empty: bool = False,
        engine_empty: bool = False,
        aligned: bool = False,
    ) -> Path:
        strategy = self.root / name
        strategy.mkdir()
        (strategy / "strategy.pine").write_text(
            "//@version=6\nstrategy('zero alignment')\n",
            encoding="utf-8",
        )
        applied_meta = {**meta}
        if aligned:
            applied_meta["tv_trades_csv_tz"] = "utc"
        (strategy / "inputs.json").write_text(
            json.dumps(applied_meta), encoding="utf-8"
        )
        tv = self.CSV_HEADER
        engine = self.CSV_HEADER
        if not tv_empty:
            tv += (
                "1,Entry long,2025-01-01 00:00,100,1,0\n"
                "1,Exit long,2025-01-01 01:00,101,1,1\n"
            )
        if not engine_empty:
            engine_day = "2025-01-01" if aligned else "2025-01-03"
            engine += (
                f"1,Entry long,{engine_day} 00:00,100,1,0\n"
                f"1,Exit long,{engine_day} 01:00,101,1,1\n"
            )
        (strategy / "tv_trades.csv").write_text(tv, encoding="utf-8")
        (strategy / "engine_trades.csv").write_text(engine, encoding="utf-8")
        return strategy

    def test_zero_alignment_honors_declared_tiers_and_precedence(self) -> None:
        cases = (
            ("ordinary", {}, "minimal"),
            ("anomaly", {"expected_tier": "anomaly"}, "anomaly"),
            ("expected-engine", {"expected_tier": "engine_only"}, "engine_only"),
            (
                "override-engine",
                {"validation_overrides": {"expect_tv_match": False}},
                "engine_only",
            ),
            (
                "override-precedence",
                {
                    "expected_tier": "anomaly",
                    "validation_overrides": {"expect_tv_match": False},
                },
                "engine_only",
            ),
        )
        for name, meta, expected in cases:
            with self.subTest(name=name):
                result = analyze_strategy(self.strategy(name, meta))
                self.assertTrue(result.no_aligned_trades)
                self.assertEqual(result.label, expected)
                self.assertEqual((result.tv_count, result.eng_count), (1, 1))
                self.assertEqual(result.count_abs_delta, 2)
                self.assertEqual(result.net_count_abs_delta, 0)
                self.assertFalse(result.count_ok)
                self.assertEqual(result.report_row()["count_abs_delta"], 2)
                # expectation corrected: 0 -> 2, because two unmatched trades
                # are normalized by the larger one-trade pool, even unaligned.
                self.assertEqual(result.count_delta, 2.0)
                self.assertEqual(result.report_row()["count_delta"], 2.0)

                output = StringIO()
                with redirect_stdout(output):
                    _print_verification(result)
                self.assertIn(f"-> {expected}", output.getvalue())
                self.assertRegex(
                    output.getvalue(),
                    r"Count delta:\s+200\.0000%\s+\(X; abs=2; net=0\)",
                )
                self.assertIn("abs=2; net=0", output.getvalue())

    def test_both_empty_honors_declaration_precedence(self) -> None:
        strategy = self.strategy(
            "both-empty",
            {
                "expected_tier": "anomaly",
                "validation_overrides": {"expect_tv_match": False},
            },
            tv_empty=True,
            engine_empty=True,
        )

        result = analyze_strategy(strategy)

        self.assertTrue(result.no_aligned_trades)
        # expectation corrected: excellent -> engine_only, because explicit false overrides a declared anomaly without matches.
        self.assertEqual(result.label, "engine_only")
        self.assertEqual(result.count_abs_delta, 0)
        self.assertEqual(result.count_delta, 0.0)
        self.assertTrue(result.count_ok)

    def test_single_sided_empty_results_honor_valid_declarations(self) -> None:
        anomaly = analyze_strategy(self.strategy(
            "tv-empty",
            {"expected_tier": "anomaly"},
            tv_empty=True,
        ))
        engine_only = analyze_strategy(self.strategy(
            "engine-empty",
            {"validation_overrides": {"expect_tv_match": False}},
            engine_empty=True,
        ))

        self.assertEqual((anomaly.tv_raw_count, anomaly.eng_raw_count), (0, 1))
        self.assertEqual(anomaly.label, "anomaly")
        self.assertEqual(
            (engine_only.tv_raw_count, engine_only.eng_raw_count), (1, 0)
        )
        self.assertEqual(engine_only.label, "engine_only")
        for result in (anomaly, engine_only):
            self.assertEqual(result.count_abs_delta, 1)
            self.assertEqual(result.net_count_abs_delta, 1)
            self.assertEqual(result.count_delta, 1.0)
            self.assertFalse(result.count_ok)

    def test_single_sided_empty_without_declaration_is_minimal(self) -> None:
        for name, kwargs in (
            ("tv-empty-plain", {"tv_empty": True}),
            ("engine-empty-plain", {"engine_empty": True}),
        ):
            with self.subTest(name=name):
                result = analyze_strategy(self.strategy(name, {}, **kwargs))
                self.assertTrue(result.no_aligned_trades)
                self.assertEqual(result.label, "minimal")
                self.assertEqual(result.count_abs_delta, 1)
                self.assertEqual(result.net_count_abs_delta, 1)
                self.assertFalse(result.count_ok)

    def test_matched_excellent_preserves_malformed_override_failure(self) -> None:
        strategy = self.strategy(
            "matched-malformed",
            {"validation_overrides": "oops"},
            aligned=True,
        )

        with self.assertRaisesRegex(AttributeError, "has no attribute 'get'"):
            analyze_strategy(strategy)

    def test_malformed_override_fails_on_empty_tapes(self) -> None:
        # expectation corrected: excellent -> AttributeError, because all no-match grades apply the normal override rules.
        empty_sides = (
            ("both-empty-malformed", {"tv_empty": True, "engine_empty": True}),
            ("tv-empty-malformed", {"tv_empty": True}),
            ("engine-empty-malformed", {"engine_empty": True}),
        )
        for name, empty_side in empty_sides:
            with self.subTest(name=name):
                strategy = self.strategy(
                    name,
                    {"validation_overrides": "oops"},
                    **empty_side,
                )
                with self.assertRaisesRegex(
                    AttributeError, "has no attribute 'get'"
                ):
                    analyze_strategy(strategy)

    def test_override_helper_preserves_normal_path_precedence(self) -> None:
        both = {
            "expected_tier": "anomaly",
            "validation_overrides": {"expect_tv_match": False},
        }
        self.assertEqual(
            _apply_declared_tier_override("weak", both), "engine_only"
        )
        self.assertEqual(
            _apply_declared_tier_override("weak", {"expected_tier": "anomaly"}),
            "anomaly",
        )
        self.assertEqual(
            _apply_declared_tier_override("excellent", both), "excellent"
        )

    def test_single_strategy_cli_exit_matches_declared_zero_alignment(self) -> None:
        cases = (
            ("cli-minimal", {}, 1, "minimal"),
            ("cli-anomaly", {"expected_tier": "anomaly"}, 0, "anomaly"),
            (
                "cli-engine-only",
                {"validation_overrides": {"expect_tv_match": False}},
                0,
                "engine_only",
            ),
        )
        for name, meta, expected_rc, expected_label in cases:
            strategy = self.strategy(name, meta)
            output = StringIO()
            with self.subTest(name=name), patch.object(
                sys, "argv", ["verify_corpus.py", str(strategy)]
            ), redirect_stdout(output):
                rc = main()

            self.assertEqual(rc, expected_rc)
            self.assertIn(f"-> {expected_label}", output.getvalue())
            self.assertIn("abs=2; net=0", output.getvalue())


# TradingView's current trade-list header, verbatim. Only the header is real:
# every row built under it below is invented.
TV_RETURN_HEADER = (
    "Trade number,Type,Date and time,Signal,Price USD,Size (qty),Size (value),"
    "Net PnL USD,Return %,Commission USD,Favorable excursion USD,"
    "Favorable excursion %,Adverse excursion USD,Adverse excursion %,"
    "Cumulative PnL USD,Cumulative PnL %,Duration (bars)"
)
# The engine's own trades CSV header (run_strategy.py _ENGINE_TRADES_HEADER);
# the spelling of the percent column is a parameter.
ENGINE_PCT_HEADER = (
    "Trade #,Type,Date and time,Price,Qty,Net PnL,{pct},"
    "Favorable excursion USD,Adverse excursion USD,Cumulative PnL,"
    "Engine entry incarnation,Engine range-end"
)


def tv_return_tape(
    *percents: str | tuple[str, str], return_column: bool = True,
) -> str:
    """TradingView's header over invented rows.

    Trade ``n`` is a long entered at 2025-01-0n 00:00 and closed at 02:00 the
    same day, its exit row first as the export writes a pair. Each argument
    is that trade's ``Return %`` cell, written on both of its rows, or an
    ``(exit row, entry row)`` pair of cells; every other cell is the same
    invented number on every trade. ``return_column=False`` drops the column
    from the header and from every row: the same tape without a percent.
    """
    header = TV_RETURN_HEADER.split(",")
    rows = []
    for number, percent in enumerate(percents, start=1):
        exit_cell, entry_cell = (
            (percent, percent) if isinstance(percent, str) else percent)
        for kind, hour, signal, price, cell in (
            ("Exit long", "02", "Exit", "99.58", exit_cell),
            ("Entry long", "00", "Long", "100.00", entry_cell),
        ):
            rows.append([
                str(number), kind, f"2025-01-{number:02d} {hour}:00", signal,
                price, "20", "2000.00", "-8.40", cell, "0.00", "4.00", "0.20",
                "-12.00", "-0.60", "-8.40", "-0.08", "2",
            ])
    if not return_column:
        drop = header.index("Return %")
        header = header[:drop] + header[drop + 1:]
        rows = [row[:drop] + row[drop + 1:] for row in rows]
    return "\n".join(",".join(row) for row in [header, *rows]) + "\n"


def engine_pct_csv(*percents: str, spelling: str = "Net PnL %") -> str:
    """The engine's trades CSV over the same invented trades as
    ``tv_return_tape`` (same entries, exits, qty and P&L); each argument is
    one trade's percent cell, written on both of its rows."""
    rows = [ENGINE_PCT_HEADER.format(pct=spelling)]
    for number, cell in enumerate(percents, start=1):
        for kind, hour, price in (("Exit long", "02", "99.58"),
                                  ("Entry long", "00", "100.00")):
            rows.append(
                f"{number},{kind},2025-01-{number:02d} {hour}:00,{price},20,"
                f"-8.40,{cell},4.00,-12.00,-8.40,,")
    return "\n".join(rows) + "\n"


class TradingViewReturnPercentTests(unittest.TestCase):
    """A trade's percent is report-only (never gated). TradingView names the
    column ``Return %``; the engine's CSV says ``Net PnL %`` and older
    exports ``Net P&L %``. A blank or absent cell is NOT OBSERVED (None),
    never 0.0, and the report-only delta skips a pair with a None side."""

    def parse(self, text: str) -> list[TradePair]:
        with tempfile.TemporaryDirectory() as tmp:
            path = Path(tmp) / "trades.csv"
            path.write_text(text, encoding="utf-8")
            return parse_trades(path, tz=timezone.utc)

    def grade(self, tv_text: str, engine_text: str):
        with tempfile.TemporaryDirectory() as tmp:
            strategy = Path(tmp) / "return-percent"
            strategy.mkdir()
            (strategy / "inputs.json").write_text(
                json.dumps({"tv_trades_csv_tz": "utc"}), encoding="utf-8")
            (strategy / "tv_trades.csv").write_text(tv_text, encoding="utf-8")
            (strategy / "engine_trades.csv").write_text(
                engine_text, encoding="utf-8")
            return analyze_strategy(strategy)

    def test_return_percent_column_is_read(self) -> None:
        parsed = self.parse(tv_return_tape("-0.42", "1.37"))

        self.assertEqual([t.pnl_pct for t in parsed], [-0.42, 1.37])
        # The USD P&L beside it is still the Net PnL USD cell.
        self.assertEqual([t.pnl for t in parsed], [-8.40, -8.40])

    def test_absent_return_percent_column_is_not_observed(self) -> None:
        text = tv_return_tape("-0.42", "1.37", return_column=False)
        self.assertNotIn("Return %", text)

        parsed = self.parse(text)

        self.assertEqual(len(parsed), 2)
        self.assertEqual([t.pnl for t in parsed], [-8.40, -8.40])
        self.assertEqual([t.pnl_pct for t in parsed], [None, None])

    def test_blank_return_percent_cell_is_not_observed(self) -> None:
        parsed = self.parse(tv_return_tape("", "1.37", "  "))

        self.assertEqual([t.pnl_pct for t in parsed], [None, 1.37, None])

    def test_explicit_zero_return_percent_is_observed(self) -> None:
        parsed = self.parse(tv_return_tape("0.00", "0", "2.50"))

        self.assertIsNotNone(parsed[0].pnl_pct)
        self.assertIsNotNone(parsed[1].pnl_pct)
        self.assertEqual([t.pnl_pct for t in parsed], [0.0, 0.0, 2.5])

    def test_a_blank_row_keeps_the_percent_of_the_trades_other_row(
        self,
    ) -> None:
        parsed = self.parse(
            tv_return_tape(("-0.42", ""), ("", "1.37"), ("", "")))

        self.assertEqual([t.pnl_pct for t in parsed], [-0.42, 1.37, None])

    def test_engine_and_older_spellings_are_still_read(self) -> None:
        for spelling in ("Net PnL %", "Net P&L %"):
            with self.subTest(spelling=spelling):
                parsed = self.parse(
                    engine_pct_csv("-0.40", "0.77", spelling=spelling))

                self.assertEqual([t.pnl_pct for t in parsed], [-0.40, 0.77])

    def test_blank_engine_percent_cell_is_not_observed(self) -> None:
        parsed = self.parse(engine_pct_csv("", "0.77"))

        self.assertEqual([t.pnl_pct for t in parsed], [None, 0.77])

    def test_a_pair_built_without_a_percent_has_none(self) -> None:
        self.assertIsNone(trade(1, 100, 10.0, 200, 12.0).pnl_pct)

    def test_fragment_merge_has_a_percent_only_if_every_fragment_does(
        self,
    ) -> None:
        def merged(first: float | None, second: float | None) -> TradePair:
            out = consolidate_fragments([
                replace(trade(1, 100, 10.0, 200, 12.0, qty=1.0),
                        pnl_pct=first),
                replace(trade(2, 100, 10.0, 200, 12.0, qty=3.0),
                        pnl_pct=second),
            ])
            self.assertEqual(len(out), 1)
            return out[0]

        # Both observed: the qty-weighted average, as before.
        self.assertAlmostEqual(
            merged(1.0, 2.0).pnl_pct, (1.0 * 1.0 + 3.0 * 2.0) / 4.0)
        self.assertIsNone(merged(1.0, None).pnl_pct)
        self.assertIsNone(merged(None, 2.0).pnl_pct)
        self.assertIsNone(merged(None, None).pnl_pct)

    def test_report_only_delta_skips_a_pair_with_a_missing_percent(
        self,
    ) -> None:
        result = self.grade(
            tv_return_tape("-0.42", "", "1.50", "2.25"),
            engine_pct_csv("-0.40", "0.77", "", "2.00"),
        )

        # All four trades are matched and gated; only the first and the last
        # have a percent on both sides, so only they are compared.
        self.assertEqual(len(result.matched), 4)
        self.assertEqual(len(result.pnlpct_deltas), 2)
        self.assertAlmostEqual(
            result.pnlpct_deltas[0], abs(-0.42 - (-0.40)))
        self.assertAlmostEqual(result.pnlpct_deltas[1], abs(2.25 - 2.00))
        self.assertAlmostEqual(result.pnlpct_p100, abs(2.25 - 2.00))

    def test_tape_without_the_percent_leaves_the_delta_list_empty(
        self,
    ) -> None:
        result = self.grade(
            tv_return_tape("-0.42", "1.37", return_column=False),
            engine_pct_csv("-0.40", "0.77"),
        )

        self.assertEqual(len(result.matched), 2)
        self.assertEqual(result.pnlpct_deltas, [])
        self.assertEqual(result.pnlpct_p100, 0.0)
        output = StringIO()
        with redirect_stdout(output):
            _print_verification(result)
        self.assertIn(
            "PnL%  p90/p100 (pts):  0.0000 / 0.0000", output.getvalue())

    def test_the_percent_never_reaches_a_gate_or_the_tier(self) -> None:
        engine = engine_pct_csv("-0.40", "0.77")
        with_percent = self.grade(tv_return_tape("-0.42", "1.37"), engine)
        without = self.grade(
            tv_return_tape("-0.42", "1.37", return_column=False), engine)

        self.assertEqual(len(with_percent.pnlpct_deltas), 2)
        for gated in ("label", "count_abs_delta", "entry_p90", "exit_p90",
                      "pnl_p90", "coverage"):
            with self.subTest(gated=gated):
                self.assertEqual(
                    getattr(with_percent, gated), getattr(without, gated))


class MatchedTradeQuantityMismatchTests(unittest.TestCase):
    TIER_RANK = {
        "minimal": 0,
        "weak": 1,
        "moderate": 2,
        "strong": 3,
        "excellent": 4,
    }
    BASE = int(datetime(2024, 6, 10, 0, 0, tzinfo=timezone.utc).timestamp())

    def grade(
        self,
        tv_rows: list[TradePair],
        eng_rows: list[TradePair],
        *,
        meta: dict | None = None,
    ):
        with tempfile.TemporaryDirectory() as tmp:
            strategy = Path(tmp) / "qty-mismatch"
            strategy.mkdir()
            applied_meta = {"tv_trades_csv_tz": "utc", **(meta or {})}
            (strategy / "inputs.json").write_text(
                json.dumps(applied_meta), encoding="utf-8")
            _write_trade_pairs(
                strategy / "tv_trades.csv", tv_rows, tv_timezone=False)
            _write_trade_pairs(
                strategy / "engine_trades.csv", eng_rows, tv_timezone=False)
            return analyze_strategy(strategy)

    def test_quantity_mismatch_lowers_tier_to_missing_trade_tier(self) -> None:
        t0 = self.BASE
        t1 = self.BASE + 86400
        t2 = self.BASE + 2 * 86400
        tv_rows = [
            trade(1, t0, 50.0, t0 + 3600, 55.0, qty=2.0, pnl=10.0),
            trade(2, t1, 60.0, t1 + 3600, 60.2, qty=1.0, pnl=-0.8),
            trade(3, t2, 70.0, t2 + 3600, 75.0, qty=2.0, pnl=10.0),
        ]
        eng_rows = [
            trade(1, t0, 50.0, t0 + 3600, 55.0, qty=2.0, pnl=10.0),
            trade(2, t1, 60.0, t1 + 3600, 60.2, qty=3.0, pnl=-0.4),
            trade(3, t2, 70.0, t2 + 3600, 75.0, qty=2.0, pnl=10.0),
        ]
        missing_eng_rows = [
            trade(1, t0, 50.0, t0 + 3600, 55.0, qty=2.0, pnl=10.0),
            trade(3, t2, 70.0, t2 + 3600, 75.0, qty=2.0, pnl=10.0),
        ]

        result = self.grade(tv_rows, eng_rows)
        missing = self.grade(tv_rows, missing_eng_rows)

        self.assertEqual(missing.label, "weak")
        self.assertLessEqual(
            self.TIER_RANK[result.label],
            self.TIER_RANK[missing.label],
        )
        self.assertEqual(result.label, "weak")
        self.assertEqual(result.count_abs_delta, 0)
        self.assertFalse(result.qty_ok)
        expected = [{"pair_index": 1, "tv_qty": 1.0, "eng_qty": 3.0}]
        self.assertEqual(result.qty_mismatches, expected)
        row = result.report_row()
        self.assertFalse(row["qty_ok"])
        self.assertEqual(row["qty_mismatch_count"], 1)
        self.assertEqual(row["qty_mismatches"], expected)
        self.assertIn("pair 1 (tv=1.0, eng=3.0)", result.notes)
        output = StringIO()
        with redirect_stdout(output):
            _print_verification(result)
        self.assertIn("Qty mismatches:", output.getvalue())
        self.assertIn("pair 1 (tv=1.0, eng=3.0)", output.getvalue())

    def test_quantity_mismatch_on_breakeven_trade_lowers_excellent_case(
        self,
    ) -> None:
        t0 = self.BASE
        t1 = self.BASE + 86400
        t2 = self.BASE + 2 * 86400
        tv_rows = [
            trade(1, t0, 50.0, t0 + 3600, 55.0, qty=2.0, pnl=10.0),
            trade(2, t1, 60.0, t1 + 3600, 60.0, qty=1.0, pnl=0.0),
            trade(3, t2, 70.0, t2 + 3600, 75.0, qty=2.0, pnl=10.0),
        ]
        eng_rows = [
            trade(1, t0, 50.0, t0 + 3600, 55.0, qty=2.0, pnl=10.0),
            trade(2, t1, 60.0, t1 + 3600, 60.0, qty=3.0, pnl=0.0),
            trade(3, t2, 70.0, t2 + 3600, 75.0, qty=2.0, pnl=10.0),
        ]

        result = self.grade(tv_rows, eng_rows)

        self.assertEqual(result.label, "weak")
        self.assertFalse(result.qty_ok)
        expected = [{"pair_index": 1, "tv_qty": 1.0, "eng_qty": 3.0}]
        self.assertEqual(result.qty_mismatches, expected)
        row = result.report_row()
        self.assertFalse(row["qty_ok"])
        self.assertEqual(row["qty_mismatch_count"], 1)
        self.assertEqual(row["qty_mismatches"], expected)
        self.assertIn("pair 1 (tv=1.0, eng=3.0)", result.notes)
        output = StringIO()
        with redirect_stdout(output):
            _print_verification(result)
        self.assertIn("Qty mismatches:", output.getvalue())
        self.assertIn("pair 1 (tv=1.0, eng=3.0)", output.getvalue())

    def test_equal_quantities_keep_excellent_tier(self) -> None:
        t0 = self.BASE
        t1 = self.BASE + 86400
        t2 = self.BASE + 2 * 86400
        rows = [
            trade(1, t0, 50.0, t0 + 3600, 55.0, qty=2.0, pnl=10.0),
            trade(2, t1, 60.0, t1 + 3600, 65.0, qty=1.0, pnl=5.0),
            trade(3, t2, 70.0, t2 + 3600, 75.0, qty=2.0, pnl=10.0),
        ]

        result = self.grade(rows, list(rows))

        self.assertEqual(result.label, "excellent")
        self.assertEqual(result.count_abs_delta, 0)

    def test_sub_step_quantity_difference_is_no_wrong_size(self) -> None:
        t0 = self.BASE
        t1 = self.BASE + 86400
        t2 = self.BASE + 2 * 86400
        tv_rows = [
            trade(1, t0, 50.0, t0 + 3600, 55.0, qty=0.0020, pnl=0.01),
            trade(2, t1, 60.0, t1 + 3600, 65.0, qty=0.0020, pnl=0.01),
            trade(3, t2, 70.0, t2 + 3600, 75.0, qty=0.0020, pnl=0.01),
        ]
        eng_rows = [
            trade(1, t0, 50.0, t0 + 3600, 55.0, qty=0.0020, pnl=0.01),
            trade(2, t1, 60.0, t1 + 3600, 65.0, qty=0.0022, pnl=0.011),
            trade(3, t2, 70.0, t2 + 3600, 75.0, qty=0.0020, pnl=0.01),
        ]

        result = self.grade(tv_rows, eng_rows, meta={"qty_step": 0.0005})

        # expectation corrected: excellent -> strong, because excellent means
        # every trade (the head of verify_corpus.py).
        self.assertEqual((result.label, result.qty_ok), ("strong", True))
        self.assertEqual(result.count_abs_delta, 0)

    def test_consolidated_qty_step_fragments_count_as_one_trade(self) -> None:
        t0 = self.BASE
        t1 = self.BASE + 86400
        t2 = self.BASE + 2 * 86400
        tv_rows = [
            trade(1, t0, 50.0, t0 + 3600, 55.0, qty=2.0, pnl=10.0),
            trade(2, t1, 60.0, t1 + 3600, 65.0, qty=0.4, pnl=2.0),
            trade(3, t1, 60.0, t1 + 3600, 65.0, qty=1.6, pnl=8.0),
            trade(4, t2, 70.0, t2 + 3600, 75.0, qty=2.0, pnl=10.0),
        ]
        eng_rows = [
            trade(1, t0, 50.0, t0 + 3600, 55.0, qty=2.0, pnl=10.0),
            trade(2, t1, 60.0, t1 + 3600, 65.0, qty=2.0, pnl=10.0),
            trade(3, t2, 70.0, t2 + 3600, 75.0, qty=2.0, pnl=10.0),
        ]

        result = self.grade(tv_rows, eng_rows)

        # expectation corrected: excellent -> strong, because excellent means
        # every trade (the head of verify_corpus.py):
        # TradingView prints the second trade in two rows, ours in one.
        self.assertEqual(result.label, "strong")
        self.assertEqual(result.matched_count, 3)
        self.assertEqual(result.count_abs_delta, 0)

    def test_a_size_two_percent_off_is_wrong_and_its_profit_still_compared_per_unit(self) -> None:
        t0 = self.BASE
        t1 = self.BASE + 86400
        t2 = self.BASE + 2 * 86400
        tv_rows = [
            trade(1, t0, 50.0, t0 + 3600, 55.0, qty=100.0, pnl=500.0),
            trade(2, t1, 60.0, t1 + 3600, 61.0, qty=102.0, pnl=102.0),
            trade(3, t2, 70.0, t2 + 3600, 75.0, qty=100.0, pnl=500.0),
        ]
        eng_rows = [
            trade(1, t0, 50.0, t0 + 3600, 55.0, qty=100.0, pnl=500.0),
            trade(2, t1, 60.0, t1 + 3600, 61.0, qty=100.0, pnl=100.0),
            trade(3, t2, 70.0, t2 + 3600, 75.0, qty=100.0, pnl=500.0),
        ]

        result = self.grade(tv_rows, eng_rows)

        # Two of three trades have the right size. Each unit earns the same in both lists.
        self.assertEqual((result.label, result.qty_ok, result.pnl_ok), ("weak", False, True))
        self.assertEqual(result.count_abs_delta, 0)

    def test_zero_quantity_mismatches_leave_output_unchanged(self) -> None:
        t0 = self.BASE
        t1 = self.BASE + 86400
        t2 = self.BASE + 2 * 86400
        rows = [
            trade(1, t0, 40.0, t0 + 3600, 44.0, qty=4.0, pnl=16.0),
            trade(2, t1, 52.0, t1 + 3600, 56.0, qty=3.0, pnl=12.0),
            trade(3, t2, 64.0, t2 + 3600, 68.0, qty=5.0, pnl=20.0),
        ]

        result = self.grade(rows, list(rows))

        self.assertEqual(result.label, "excellent")
        row = result.report_row()
        present_qty_keys = [
            key
            for key in ("qty_ok", "qty_mismatch_count", "qty_mismatches")
            if key in row
        ]
        self.assertEqual(present_qty_keys, [])
        output = StringIO()
        with redirect_stdout(output):
            _print_verification(result)
        qty_lines = [
            line
            for line in output.getvalue().splitlines()
            if "Qty mismatches" in line
        ]
        self.assertEqual(qty_lines, [])
        self.assertNotIn("qty mismatches", result.notes)
        self.assertNotIn("qty_ok=", repr(result))
        self.assertNotIn("qty_mismatches=", repr(result))

    def test_tv_extra_same_bar_slice_counts_unmatched_not_quantity(
        self,
    ) -> None:
        # TradingView enters one bar twice (a 1-unit slice, then 52 units at
        # another fill); the engine enters 52 units once. The greedy pairing
        # hands the engine's entry to the first TradingView row, the 1-unit
        # slice, so the two quantities belong to different entries.
        t0 = self.BASE
        t1 = self.BASE + 86400
        t2 = self.BASE + 2 * 86400
        tv_rows = [
            trade(1, t0, 50.0, t0 + 3600, 55.0, qty=2.0, pnl=10.0),
            trade(2, t1, 60.0, t1 + 3600, 61.0, qty=1.0, pnl=1.0),
            trade(3, t1, 60.05, t1 + 3600, 61.0, qty=52.0, pnl=49.4),
            trade(4, t2, 70.0, t2 + 3600, 75.0, qty=2.0, pnl=10.0),
        ]
        eng_rows = [
            trade(1, t0, 50.0, t0 + 3600, 55.0, qty=2.0, pnl=10.0),
            trade(2, t1, 60.05, t1 + 3600, 61.0, qty=52.0, pnl=49.4),
            trade(3, t2, 70.0, t2 + 3600, 75.0, qty=2.0, pnl=10.0),
        ]

        result = self.grade(tv_rows, eng_rows)

        self.assertEqual(result.count_abs_delta, 1)
        self.assertEqual(result.qty_mismatches, [])
        self.assertTrue(result.qty_ok)
        self.assertNotIn("qty_mismatch_count", result.report_row())

    def test_engine_extra_same_bar_slice_counts_unmatched_not_quantity(
        self,
    ) -> None:
        # The mirror: the engine holds the extra 1-unit slice, at the fill
        # nearest TradingView's single 52-unit entry, so the pairing takes it.
        t0 = self.BASE
        t1 = self.BASE + 86400
        t2 = self.BASE + 2 * 86400
        tv_rows = [
            trade(1, t0, 50.0, t0 + 3600, 55.0, qty=2.0, pnl=10.0),
            trade(2, t1, 60.0, t1 + 3600, 61.0, qty=52.0, pnl=52.0),
            trade(3, t2, 70.0, t2 + 3600, 75.0, qty=2.0, pnl=10.0),
        ]
        eng_rows = [
            trade(1, t0, 50.0, t0 + 3600, 55.0, qty=2.0, pnl=10.0),
            trade(2, t1, 60.0, t1 + 3600, 61.0, qty=1.0, pnl=1.0),
            trade(3, t1, 60.05, t1 + 3600, 61.0, qty=52.0, pnl=49.4),
            trade(4, t2, 70.0, t2 + 3600, 75.0, qty=2.0, pnl=10.0),
        ]

        result = self.grade(tv_rows, eng_rows)

        self.assertEqual(result.count_abs_delta, 1)
        self.assertEqual(result.qty_mismatches, [])
        self.assertTrue(result.qty_ok)
        self.assertNotIn("qty_mismatch_count", result.report_row())

    def test_equal_same_bar_counts_keep_quantity_mismatch(self) -> None:
        t0 = self.BASE
        t1 = self.BASE + 86400
        t2 = self.BASE + 2 * 86400
        tv_rows = [
            trade(1, t0, 50.0, t0 + 3600, 55.0, qty=2.0, pnl=10.0),
            trade(2, t1, 60.0, t1 + 3600, 61.0, qty=2.0, pnl=2.0),
            trade(3, t2, 70.0, t2 + 3600, 75.0, qty=2.0, pnl=10.0),
        ]
        eng_rows = [
            trade(1, t0, 50.0, t0 + 3600, 55.0, qty=2.0, pnl=10.0),
            trade(2, t1, 60.0, t1 + 3600, 61.0, qty=1.0, pnl=1.0),
            trade(3, t2, 70.0, t2 + 3600, 75.0, qty=2.0, pnl=10.0),
        ]

        result = self.grade(tv_rows, eng_rows)

        self.assertEqual(result.count_abs_delta, 0)
        self.assertFalse(result.qty_ok)
        self.assertEqual(
            result.qty_mismatches,
            [{"pair_index": 1, "tv_qty": 2.0, "eng_qty": 1.0}],
        )


if __name__ == "__main__":
    parser = argparse.ArgumentParser(add_help=False, allow_abbrev=False)
    parser.add_argument("--retain-artifacts", type=Path, metavar="DIR")
    options, unittest_args = parser.parse_known_args()
    FragmentedFifoEligibilityTests.retain_artifacts = options.retain_artifacts
    if not _coof_cascade_tape.exists():
        print(PRIVATE_FIXTURE_SKIP_LITERAL
              + "tests/fixtures/coof_cascade_identity/w7-coof-cascade-identity")
    unittest.main(argv=[sys.argv[0], *unittest_args])
