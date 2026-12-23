import ast
from array import array
import inspect
from itertools import permutations
import unittest
import json
import os
from pathlib import Path
import signal
import subprocess
import sys
import tempfile
import textwrap
import time

from live_request_equivalence import (
    Market, differences, fills, handed_in, handed_out, places, put_together, unlisted_days,
)
from native_live_equivalence_e2e import (
    Strategy, first_difference, live_action, ordered_delivery_effects,
    require_replay_after_restart, synthetic_prints,
)
from native_live_tick_tape import (
    TIMESTAMP_CONTRACT, bar_differences, file_digest, load_tick_tape,
    message_groups, message_hashes, parse_cost, run_genuine_tape,
)
from native_live_tick_oracle import classify_first_divergence, first_fill, modeled_points, script_bars
from native_live_genuine_retry_e2e import check_invocation_order
from native_live_receipts import receipts_by_sequence


class HarnessContract(unittest.TestCase):
    def test_timestamp_contract_matches_chart_batch_and_separate_reconstruction(self):
        calls = [node for node in ast.walk(ast.parse(inspect.getsource(run_genuine_tape)))
                 if isinstance(node, ast.Call)]
        batch_calls = [node for node in calls if isinstance(node.func, ast.Attribute)
                       and node.func.attr == "batch"]
        self.assertEqual(len(batch_calls), 1)
        batch = batch_calls[0]
        keywords = {entry.arg: ast.literal_eval(entry.value) for entry in batch.keywords}
        native_calls = [node for node in ast.walk(ast.parse(textwrap.dedent(inspect.getsource(Strategy.batch))))
                        if isinstance(node, ast.Call) and isinstance(node.func, ast.Attribute)
                        and node.func.attr == "run_backtest_full"]
        self.assertEqual(len(native_calls), 1)
        self.assertEqual(TIMESTAMP_CONTRACT["chart_input_batch"], {
            "input_tf": keywords["input_tf"], "script_tf": ast.literal_eval(batch.args[1]),
            "magnifier": ast.literal_eval(native_calls[0].args[5]),
            "tick_samples": ast.literal_eval(native_calls[0].args[6]),
            "distribution": keywords["distribution"], "distribution_name": "ENDPOINTS"})
        self.assertEqual(TIMESTAMP_CONTRACT["chart_input_batch"]["distribution"], 3)
        reconstruction = [node for node in calls if isinstance(node.func, ast.Name)
                          and node.func.id == "direct_tape" and any(
                              entry.arg == "observe_bars" and ast.literal_eval(entry.value)
                              for entry in node.keywords)]
        self.assertEqual(len(reconstruction), 1)
        timeframe = next(ast.literal_eval(entry.value) for entry in reconstruction[0].keywords
                         if entry.arg == "timeframe")
        self.assertEqual(timeframe, 1)
        self.assertEqual(TIMESTAMP_CONTRACT["one_minute_reconstruction"]["input_tf"], timeframe)
        self.assertEqual(TIMESTAMP_CONTRACT["one_minute_reconstruction"]["script_tf"], timeframe)

    def delivery_fixture(self, order=(1, 2, 3)):
        effects = [{"event_id": str(sequence), "delivery_id": f"key-{sequence}",
                    "sequence": sequence} for sequence in order]
        attempts = [{"event_id": str(sequence), "event_header": str(sequence),
                     "idempotency_header": f"key-{sequence}", "status": 503,
                     "body": json.dumps({"event_id": str(sequence),
                         "delivery_id": f"key-{sequence}", "sequence": sequence})}
                    for sequence in (1, 2, 3)]
        attempts += [{**attempt, "status": 200} for attempt in attempts]
        return attempts, effects

    def redelivery_fixture(self, event_ids, effects_before=0):
        return {"event_ids": event_ids, "attempts_before": 3, "effects_before": effects_before,
                "invocations": [{"attempts_before": 3, "effects_before": effects_before}]}

    def genuine_invocation_fixture(self):
        attempts, effects = self.delivery_fixture((2, 1, 3))
        attempts[1]["status"] = 200
        attempts = attempts[:4] + attempts[5:]
        invocations = [
            {"command": ["runner", "run"], "attempts_before": 0, "effects_before": 0},
            {"command": ["runner", "run"], "attempts_before": 1, "effects_before": 0},
            {"command": ["runner", "redeliver"], "attempts_before": 3, "effects_before": 1},
        ]
        return attempts, effects, invocations

    def test_genuine_invocations_allow_logical_order_across_explicit_redelivery(self):
        attempts, effects, invocations = self.genuine_invocation_fixture()
        redelivery = self.redelivery_fixture(["1", "3"], effects_before=1)
        self.assertEqual([effect["sequence"] for effect in ordered_delivery_effects(
            attempts, effects, redelivery)], [1, 2, 3])
        check_invocation_order(attempts, effects, invocations)

    def test_genuine_invocations_refuse_missing_overlapping_and_misattributed_boundaries(self):
        for index, key, value, diagnostic in (
                (0, "attempts_before", 1, "initial invocation"),
                (1, "attempts_before", 4, "invocation boundary"),
                (1, "effects_before", 1, "new successful attempts")):
            with self.subTest(index=index, key=key, value=value):
                attempts, effects, invocations = self.genuine_invocation_fixture()
                invocations[index][key] = value
                with self.assertRaisesRegex(AssertionError, diagnostic):
                    check_invocation_order(attempts, effects, invocations)

    def test_genuine_invocations_accept_redelivery_attempt_and_effect_permutations(self):
        for reorder_attempts in (False, True):
            for reorder_effects in (False, True):
                with self.subTest(attempts=reorder_attempts, effects=reorder_effects):
                    attempts, effects, invocations = self.genuine_invocation_fixture()
                    if reorder_effects:
                        effects[1], effects[2] = effects[2], effects[1]
                    if reorder_attempts:
                        attempts[3], attempts[4] = attempts[4], attempts[3]
                    check_invocation_order(attempts, effects, invocations)

    def test_genuine_invocations_match_first_pass_sequences_across_restart(self):
        attempts, effects = self.delivery_fixture((2, 1, 3))
        attempts = [attempts[4], attempts[3], attempts[5]]
        invocations = [
            {"command": ["runner", "run"], "attempts_before": 0, "effects_before": 0},
            {"command": ["runner", "run"], "attempts_before": 1, "effects_before": 1},
        ]
        check_invocation_order(attempts, effects, invocations)
        effects[0], effects[1] = effects[1], effects[0]
        with self.assertRaisesRegex(AssertionError, "new successful attempts"):
            check_invocation_order(attempts, effects, invocations)

    def test_explicit_redelivery_allows_an_earlier_failed_effect_after_later_effects(self):
        attempts, effects = self.delivery_fixture((2, 1, 3))
        attempts[1]["status"] = 200
        redelivery = self.redelivery_fixture(["1", "3"], effects_before=1)
        self.assertEqual([effect["sequence"] for effect in ordered_delivery_effects(
            attempts, effects, redelivery)], [1, 2, 3])
        self.assertEqual(ordered_delivery_effects(attempts, effects), self.delivery_fixture()[1])

    def test_redelivery_matches_permuted_initial_effects_and_first_attempts_by_sequence(self):
        expected = self.delivery_fixture()[1]
        for effect_order in permutations(range(1, len(expected) + 1)):
            for attempt_order in permutations(range(len(expected))):
                with self.subTest(effects=effect_order, attempts=attempt_order):
                    attempts, effects = self.delivery_fixture(effect_order)
                    for effect in effects[:2]:
                        attempts[effect["sequence"] - 1]["status"] = 200
                    attempts[:3] = [attempts[index] for index in attempt_order]
                    redelivery = self.redelivery_fixture(["1", "2", "3"], effects_before=2)
                    self.assertEqual(ordered_delivery_effects(attempts, effects, redelivery), expected)

    def test_redelivery_matches_unselected_effects_by_sequence(self):
        attempts, effects = self.delivery_fixture((2, 1, 3))
        attempts[0]["status"] = attempts[1]["status"] = 200
        attempts = attempts[:3] + attempts[5:]
        self.assertEqual(ordered_delivery_effects(attempts, effects,
            self.redelivery_fixture(["3"], effects_before=2)), self.delivery_fixture()[1])

    def test_redelivery_still_requires_exact_bodies_keys_and_complete_unique_effects(self):
        attempts, effects = self.delivery_fixture()
        for field, replacement in (("body", "{}"), ("idempotency_header", "wrong")):
            altered = [dict(attempt) for attempt in attempts]
            altered[-1][field] = replacement
            with self.assertRaises((RuntimeError, KeyError)):
                ordered_delivery_effects(altered, effects)
        for altered in (effects[:-1], effects + effects[:1]):
            with self.assertRaises(RuntimeError):
                ordered_delivery_effects(attempts, altered)

    def test_redelivery_selection_keeps_exact_attempts_and_effects_by_sequence(self):
        attempts, effects = self.delivery_fixture((2, 3, 1))
        attempts[1]["status"] = 200
        attempts = attempts[:3] + [attempts[5], attempts[3]]
        redelivery = self.redelivery_fixture(["1", "3"], effects_before=1)
        self.assertEqual(ordered_delivery_effects(attempts, effects, redelivery), self.delivery_fixture()[1])
        attempts[-1]["status"] = 503
        with self.assertRaisesRegex(RuntimeError, "new successful attempts"):
            ordered_delivery_effects(attempts, effects, redelivery)

    def test_redelivery_restart_reselects_exact_acknowledged_sequence_set(self):
        attempts, effects = self.delivery_fixture()
        attempts += [dict(attempt) for attempt in attempts[3:]]
        redelivery = self.redelivery_fixture(["1", "2", "3"])
        redelivery["invocations"].append({"attempts_before": 6, "effects_before": 3})
        self.assertEqual(ordered_delivery_effects(attempts, effects, redelivery), effects)
        for start in (3, 6):
            altered = list(attempts)
            altered[start + 1], altered[start + 2] = altered[start + 2], altered[start + 1]
            with self.subTest(invocation_start=start):
                self.assertEqual(ordered_delivery_effects(altered, effects, redelivery), effects)
        with self.assertRaisesRegex(RuntimeError, "selection is incomplete"):
            ordered_delivery_effects(attempts[:-1], effects, redelivery)

    def test_receipt_indexes_preserve_raw_bytes_and_reject_duplicate_sequences(self):
        attempts, effects = self.delivery_fixture()
        receipts = [(row["idempotency_header"], row["body"].encode()) for row in attempts[:3]]
        sequence_of = lambda receipt: json.loads(receipt[1])["sequence"]
        expected = dict(zip(range(1, len(effects) + 1), receipts))
        for reordered in permutations(receipts):
            self.assertEqual(receipts_by_sequence(reordered, sequence_of), expected)
        with self.assertRaisesRegex(RuntimeError, "duplicate receipt sequence"):
            receipts_by_sequence(receipts + receipts[:1], sequence_of)

    def test_delivery_comparison_rejects_sequence_gaps_aliases_and_changed_effect_payloads(self):
        attempts, effects = self.delivery_fixture()
        for sequence in (effects[0]["sequence"], len(effects) + 1):
            altered = [dict(effect) for effect in effects]
            altered[-1]["sequence"] = sequence
            with self.subTest(sequence=sequence):
                with self.assertRaisesRegex(RuntimeError, "sequence"):
                    ordered_delivery_effects(attempts, altered)
        altered = [dict(attempt) for attempt in attempts]
        payload = {**effects[-1], "sequence": effects[0]["sequence"]}
        altered[2]["body"] = altered[-1]["body"] = json.dumps(payload)
        with self.assertRaisesRegex(RuntimeError, "duplicate receipt sequence"):
            ordered_delivery_effects(altered, effects)
        missing = [attempt for attempt in attempts
                   if json.loads(attempt["body"])["sequence"] != effects[-1]["sequence"]]
        with self.assertRaisesRegex(RuntimeError, "first-attempt deliveries are incomplete"):
            ordered_delivery_effects(missing, effects)
        duplicate_ids = [dict(effect) for effect in effects]
        duplicate_ids[-1]["event_id"] = effects[0]["event_id"]
        with self.assertRaisesRegex(RuntimeError, "duplicate logical effect"):
            ordered_delivery_effects(attempts, duplicate_ids)
        altered_effects = [dict(effect) for effect in effects]
        altered_effects[-1]["delivery_id"] = "changed"
        with self.assertRaisesRegex(RuntimeError, "effect body differs"):
            ordered_delivery_effects(attempts, altered_effects)

    def test_redelivery_restart_preserves_exact_bytes_keys_and_unique_effects(self):
        attempts, effects = self.delivery_fixture()
        attempts += [dict(attempt) for attempt in attempts[3:]]
        redelivery = self.redelivery_fixture(["1", "2", "3"])
        redelivery["invocations"].append({"attempts_before": 6, "effects_before": 3})
        for field, replacement in (("body", attempts[-1]["body"] + " "),
                                   ("idempotency_header", "wrong"), ("event_header", "wrong")):
            altered = [dict(attempt) for attempt in attempts]
            altered[-1][field] = replacement
            with self.subTest(field=field):
                with self.assertRaises(RuntimeError):
                    ordered_delivery_effects(altered, effects, redelivery)
        for altered in (effects[:-1], effects + effects[:1]):
            with self.assertRaises(RuntimeError):
                ordered_delivery_effects(attempts, altered, redelivery)

    def test_redelivery_invocation_boundaries_cannot_omit_or_overlap_attempts(self):
        attempts, effects = self.delivery_fixture()
        for boundaries in ([], [{"attempts_before": 4, "effects_before": 0}],
                           [{"attempts_before": 3, "effects_before": 0},
                            {"attempts_before": 2, "effects_before": 3}]):
            redelivery = self.redelivery_fixture(["1", "2", "3"])
            redelivery["invocations"] = boundaries
            with self.assertRaisesRegex(RuntimeError, "invocation boundary"):
                ordered_delivery_effects(attempts, effects, redelivery)

    def test_acknowledgement_loss_requires_success_after_restart_boundary(self):
        attempts, _ = self.delivery_fixture()
        restart = {"attempts_before": 6, "effects_before": 3}
        # The original 503 and the accepted pre-crash request are not replay.
        with self.assertRaisesRegex(RuntimeError, "not replayed after restart"):
            require_replay_after_restart(attempts, "3", restart)
        with self.assertRaisesRegex(RuntimeError, "not replayed after restart"):
            require_replay_after_restart(attempts + attempts[3:5], "3", restart)
        require_replay_after_restart(attempts + attempts[3:], "3", restart)

    def test_live_filter_uses_the_sealed_script_bucket(self):
        self.assertFalse(live_action(1439, 15, 1447))
        self.assertFalse(live_action(1441, 15, 1455))
        self.assertTrue(live_action(1440, 15, 1447))
        self.assertTrue(live_action(1454, 15, 1447))
        self.assertFalse(live_action(1446, 1, 1447))
        self.assertTrue(live_action(1447, 1, 1447))

    def test_synthetic_prints_preserve_ohlcv_and_sequence(self):
        rows = [{"timestamp": "120000", "open": "10", "high": "12", "low": "9",
                 "close": "11", "volume": "0.1"},
                {"timestamp": "180000", "open": "11", "high": "13", "low": "10",
                 "close": "12", "volume": "0.125"}]
        packets = synthetic_prints(rows, 0)
        ticks = [packet for packet in packets if packet["type"] == "tick"]
        self.assertEqual([packet["seq"] for packet in ticks], list(range(1, 9)))
        for index, row in enumerate(rows):
            group = ticks[index * 4:index * 4 + 4]
            self.assertTrue(all(packet["qty"] > 0 for packet in group))
            actual = [group[0]["price"], max(packet["price"] for packet in group),
                      min(packet["price"] for packet in group), group[-1]["price"],
                      sum(packet["qty"] for packet in group)]
            expected = [float(row[field]) for field in ("open", "high", "low", "close", "volume")]
            self.assertIsNone(first_difference(expected, actual))
            self.assertEqual(packets[index * 5 + 4], {"type": "time", "ts": int(row["timestamp"]) + 60000})

    def test_zero_volume_cannot_be_a_positive_print_tape(self):
        with self.assertRaisesRegex(ValueError, "positive corpus volume"):
            synthetic_prints([{"timestamp": "120000", "volume": "0"}], 0)

    def test_binary64_comparison_never_adds_tolerance(self):
        self.assertIsNotNone(first_difference([0.0], [-0.0]))
        self.assertIsNotNone(first_difference([1.0], [1.0000000000000002]))
        self.assertIsNone(first_difference([1.0], [1.0]))

    def test_live_runs_begin_after_half_of_each_requested_bar(self):
        # Twelve days of 15-minute bars from Thursday, 1 January 2026, 00:00 UTC. The middle, bar
        # 576, opens on Wednesday the 7th at 00:00. Monday the 5th at 00:00 is bar 4 * 96 = 384.
        times = [1767225600000 + index * 900000 for index in range(12 * 96)]
        self.assertEqual(places(times, {"15", "60", "240", "D", "W", "M"}, Market()), {
            "a third": 384,                 # 1152 / 3
            "half of 15": 576,              # a bar of its own has no half
            "half of 60": 576 + 2,          # 4 bars from 00:00 on
            "half of 240": 576 + 8,         # 16 bars from 00:00 on
            "half of D": 576 + 48,          # 96 bars from 00:00 on
            "half of W": 384 + 336,         # 672 bars from Monday on
            "half of M": 576,               # all 1152 bars lie in January
            "a bar before the end": 1151})

    def market_by_day_and_evening(self):
        # Tokyo trades sixteen bars of 15 minutes by day, from 09:45 on, and 24 from 20:00 on, which
        # belong to the next weekday. The comma gives the day a grid of its own.
        with tempfile.TemporaryDirectory() as directory:
            file = Path(directory) / "market.json"
            file.write_text(json.dumps({"timezone": "Asia/Tokyo", "session": "2000-0200,0945-1345",
                                        "session_holidays": [20260116],
                                        "session_corrections": [[20260114, "0945-1145"]]}))
            return Market(file)

    def bars_after_an_opening(self, day, first, count):
        # Day 0 is Tuesday, 6 January 2026, and bar 0 of a day opens at 09:45, bar 41 at 20:00.
        return [1767660300000 + day * 86400000 + (first + index) * 900000 for index in range(count)]

    def test_the_half_of_a_requested_bar_follows_the_trading_hours(self):
        # Three days with the two evenings between them. The middle, bar 48, opens on Wednesday
        # at 11:45: bar 16 + 24 + 8.
        times = [time for day in range(3) for time in self.bars_after_an_opening(day, 0, 16)
                 + self.bars_after_an_opening(day, 41, 24)][:-24]
        self.assertEqual(places(times, {"60", "240", "D"}, self.market_by_day_and_evening()), {
            "a third": 32,                  # 96 / 3
            "half of 60": 48 + 2,           # 4 bars from 11:45 on
            "half of 240": 40 + 8,          # 16 bars from 09:45 on
            "half of D": 16 + 20,           # 40 bars from Tuesday evening on
            "a bar before the end": 95})

    def test_a_day_with_other_bars_than_usual_is_named_unless_the_market_file_lists_it(self):
        # Three weeks by day alone. Wednesday the 14th is short and Friday the 16th a holiday, and
        # the file lists both. Thursday the 15th lacks its bar of 10:00, and nothing says so.
        times = [time for day in range(21) if (day + 1) % 7 not in (5, 6) and day != 10
                 for time in self.bars_after_an_opening(day, 0, 8 if day == 8 else 16)]
        times.remove(*self.bars_after_an_opening(9, 1, 1))
        self.assertEqual(list(map(str, unlisted_days(times, self.market_by_day_and_evening()))),
                         ["2026-01-15"])

    def test_finer_bars_are_put_together_by_the_trading_hours(self):
        # Half hours round the clock from Friday, 2 January 2026, 08:30 UTC. Bar n opens at the price n,
        # so Friday 10:00 is bar 3, Sunday 18:00 is 115 and Monday 10:00 is 147. The last is Monday 18:30.
        start = 1767342600000
        tape = [{"timestamp": str(start + n * 1800000), "open": str(n), "high": str(n + 0.5),
                 "low": str(n - 0.5), "close": str(n + 0.25), "volume": "2"} for n in range(165)]

        def bar(first, last):
            return [first, first, last + 0.5, first - 0.5, last + 0.25, 2 * (last - first + 1)]

        # Each session with its period. The break from 12:00 to 12:30 counts in the hour that opens at
        # 12:00. The evening of 18:00 trades under the next date, so on Sunday and not on Friday.
        for session, period, expected in (
                ("1000-1200E1000-1205U1230-1500", "60",
                 [bar(5, 6), bar(8, 8), bar(9, 10), bar(11, 12),
                  bar(147, 148), bar(149, 150), bar(152, 152), bar(153, 154), bar(155, 156)]),
                ("1800-1700", "D", [bar(115, 160), bar(163, 164)])):
            with tempfile.TemporaryDirectory() as directory:
                file = Path(directory) / "market.json"
                file.write_text(json.dumps({"timezone": "UTC", "session": session}))
                bars = put_together(tape, period, Market(file))
            self.assertEqual([[(int(row["timestamp"]) - start) // 1800000, *(float(row[field]) for field in (
                "open", "high", "low", "close", "volume"))] for row in bars], expected)

    def test_finer_bars_are_handed_in_up_to_a_whole_bar_of_the_chart(self):
        def quarters(day, first, last):
            # Day 0 is Monday, 5 January 2026. Bar 0 of a day opens at 09:30 UTC, bar 25 at 15:45.
            return [{"timestamp": str(1767605400000 + day * 86400000 + n * 900000)} for n in range(first, last + 1)]

        with tempfile.TemporaryDirectory() as directory:
            file = Path(directory) / "market.json"
            file.write_text(json.dumps({"timezone": "UTC", "session": "0930-1600",
                                        "session_corrections": [[20260106, "0930-1300"]]}))
            market = Market(file)
        # Tuesday closes early, as the file says. Wednesday lacks its bar of 12:00, so that of 12:15 is
        # bar 50 of the tape. Thursday has two bars so far.
        tape = (quarters(0, 0, 25) + quarters(1, 0, 13) + quarters(2, 0, 9) + quarters(2, 11, 25)
                + quarters(3, 0, 1))
        # The last hour that the next one follows at once is Wednesday's from 14:30 on. A bar that opens
        # at Monday's close is left out.
        self.assertEqual(handed_in(tape[:26] + quarters(0, 26, 26) + tape[26:], "60", market),
                         (tape[:63], "15", {50}, False))
        # On a daily chart a night follows each bar.
        self.assertEqual(handed_in(tape, "D", market), (tape[:65], "15", {50}, True))
        # Without its bar of 15:45 Wednesday isn't whole.
        self.assertEqual(handed_in(tape[:64] + tape[65:], "D", market), (tape[:40], "15", set(), True))

    def test_report_differences_come_in_the_order_of_their_bars(self):
        def report(plotted, exit_price):
            return {"totals": {"net_profit": exit_price - 100.0},
                    "closed_trades": [{"entry_time": 60000, "exit_time": 180000, "entry_price": 100.0,
                                       "exit_price": exit_price}],
                    "bar_times": [{"open_ms": index * 60000} for index in range(4)],
                    "plotted 0": array("d", [float("nan"), 1.0, plotted, 3.0]).tobytes()}

        whole = report(2.0, 101.0)
        self.assertEqual(differences(whole, report(2.0, 101.0)), [])
        # The plotted value parts on bar 2, the trade at its exit on bar 3, and a total has no bar.
        self.assertEqual(differences(whole, report(2.0000000000000004, 102.0)), [
            {"time": "1970-01-01T00:02:00+00:00", "path": "plotted 0[2]",
             "expected": 2.0, "actual": 2.0000000000000004},
            {"time": "1970-01-01T00:03:00+00:00", "path": "closed_trades[0].exit_price",
             "expected": 101.0, "actual": 102.0},
            {"time": None, "path": "totals.net_profit", "expected": 1.0, "actual": 2.0}])
        # A trade that is missing altogether parts at its entry, on bar 1.
        self.assertEqual(differences(whole, {**whole, "closed_trades": []})[0]["time"],
                         "1970-01-01T00:01:00+00:00")

    def test_order_actions_are_the_entries_and_exits_of_the_trades(self):
        def trade(lot, entry, exit, units):
            return {"entry_incarnation": lot, "is_long": 1, "qty": units,
                    "entry_bar_index": entry, "entry_time": entry * 60000, "entry_price": 100.0 + entry,
                    "exit_bar_index": exit, "exit_time": exit * 60000, "exit_price": 100.0 + exit}

        def action(lot, bar, is_entry, units, after_bar=None):
            return {"entry_incarnation": lot, "is_entry": is_entry, "is_long": 1, "quantity": units,
                    "bar_index": bar, "timestamp_ms": bar * 60000, "price": 100.0 + bar,
                    "order_id": "", "comment": "", "after_bar": bar if after_bar is None else after_bar}

        # The live run begins with bar 4. Lot 7 was bought before it. Lot 8 is sold in two parts, and
        # 10,000,000 + 20,000,000 steps of 0.00000001 are 0.3, not 0.1 + 0.2. Lot 9 stays open.
        report = {"closed_trades": [trade(7, 2, 5, 1.0), trade(8, 5, 6, 0.1), trade(8, 5, 8, 0.2)],
                  "terminal_trades": [trade(9, 6, 9, 0.5)]}
        actions = [action(7, 5, 0, 1.0), action(8, 5, 1, 0.3), action(8, 6, 0, 0.1),
                   action(9, 6, 1, 0.5), action(8, 8, 0, 0.2)]
        self.assertEqual(differences(fills(report, 4), handed_out(actions)), [])
        # An action that comes one bar late is found, though it names the right bar.
        late = [*actions[:2], action(8, 6, 0, 0.1, after_bar=7), *actions[3:]]
        self.assertEqual(differences(fills(report, 4), handed_out(late)), [
            {"time": "1970-01-01T00:06:00+00:00", "path": "exits[1].after_bar", "expected": 6, "actual": 7}])

    def test_genuine_tape_checks_digest_ids_and_exact_decimal_volume(self):
        with tempfile.TemporaryDirectory() as directory:
            tape = Path(directory) / "ticks.csv"
            tape.write_text("agg_trade_id,price,quantity,transact_time\n7,10.01,0.1,1\n8,10.02,0.2,1\n")
            manifest = {"source": "local test fixture", "sha256": file_digest(tape),
                "first_id": 7, "last_id": 8, "count": 2, "start_ms": 0, "end_ms": 60000}
            manifest_path = Path(str(tape) + ".manifest.json")
            manifest_path.write_text(json.dumps(manifest))
            _, packets, bars = load_tick_tape(tape)
            self.assertEqual(bars[0]["volume"], "0.3")
            self.assertEqual([event["seq"] for event in packets[:-1]], [7, 8])
            self.assertEqual(packets[-1], {"type": "time", "ts": 60000})
            tape.write_text(tape.read_text().replace("8,10.02", "9,10.02"))
            with self.assertRaisesRegex(ValueError, "SHA256"):
                load_tick_tape(tape)
            manifest["sha256"] = file_digest(tape)
            manifest_path.write_text(json.dumps(manifest))
            with self.assertRaisesRegex(ValueError, "id hole"):
                load_tick_tape(tape)

    def test_message_boundaries_do_not_claim_per_tick_hashes_for_batches(self):
        events = [{"type": "time", "ts": index} for index in range(2050)]
        groups = list(message_groups(events, 1024))
        self.assertEqual([len(group["events"]) for group in groups], [1024, 1024, 2])
        self.assertEqual(message_hashes([{"hash": str(index)} for index in range(2050)], 2050, 1024),
                         ["1023", "2047", "2049"])
        self.assertEqual(message_hashes([{"event_index": index, "hash": str(index)}
            for index in (599, 1023, 1799, 2047, 2049)], 2050, 1024), ["1023", "2047", "2049"])
        with self.assertRaisesRegex(ValueError, "1..1024"):
            list(message_groups(events, 1025))

    def test_bar_volume_comparator_does_not_hide_binary64_drift(self):
        expected = [{"timestamp": "0", "open": "10", "high": "10", "low": "10", "close": "10", "volume": "0.3"}]
        actual = {0: {"open": 10, "high": 10, "low": 10, "close": 10, "volume": 0.1 + 0.2}}
        self.assertEqual(bar_differences(expected, actual),
            [{"minute": 0, "field": "volume", "expected": "0.3", "actual": "0.30000000000000004"}])

    def test_cost_receipt_preserves_cpu_and_peak_rss(self):
        with tempfile.TemporaryDirectory() as directory:
            receipt = Path(directory) / "time.txt"
            receipt.write_text("User time (seconds): 1.25\nSystem time (seconds): 0.50\nMaximum resident set size (kbytes): 4096\n")
            self.assertEqual(parse_cost(receipt)["cpu_seconds"], 1.75)
            self.assertEqual(parse_cost(receipt)["max_rss_kib"], 4096)

    def test_independent_stop_oracle_gaps_at_print_and_applies_slippage(self):
        request = {"type": "stop", "levels": {"stop": 10.1}, "not_before": 100}
        points = [{"ts": 99, "seq": 7, "price": 11}, {"ts": 101, "seq": 8, "price": 10.09},
            {"ts": 101, "seq": 9, "price": 10.13}]
        fill = first_fill(request, points, True, slippage=2)
        self.assertEqual((fill["timestamp"], fill["sequence"], fill["raw_price"]), (101, 9, 10.13))
        self.assertIsNone(first_difference(fill["resolved_price"], 10.15))

    def test_independent_limit_oracle_distinguishes_open_gap_from_print(self):
        request = {"type": "limit", "levels": {"limit": 10.005}, "not_before": 0}
        tick = first_fill(request, [{"ts": 1, "seq": 7, "price": 10.2}], False, slippage=5)
        bar = script_bars([{"timestamp": 0, "open": "10.2", "high": "10.4", "low": "10", "close": "10.3"}])
        batch = first_fill(request, modeled_points(bar, 0), False, modeled=True, slippage=5)
        self.assertIsNone(first_difference(tick["resolved_price"], 10.01))
        self.assertIsNone(first_difference(batch["resolved_price"], 10.200000000000001))

    def test_independent_stop_limit_oracle_is_unslipped(self):
        request = {"type": "stop_limit", "levels": {"stop": 10.015, "limit": 10.05}, "not_before": 0}
        tick = first_fill(request, [{"ts": 1, "seq": 7, "price": 10},
            {"ts": 2, "seq": 8, "price": 10.03}], True, slippage=3)
        bar = script_bars([{"timestamp": 0, "open": "10", "high": "10.1", "low": "9", "close": "10"}])
        batch = first_fill(request, modeled_points(bar, 0), True, modeled=True, slippage=3)
        self.assertEqual(tick["sequence"], 8)
        self.assertIsNone(first_difference(tick["resolved_price"], 10.03))
        self.assertIsNone(first_difference(batch["resolved_price"], 10.01))

    def test_independent_trail_oracle_tracks_running_best_and_first_print(self):
        request = {"type": "trail", "levels": {"arm": 10.595, "best_seed": 10.6, "offset": 0.4}, "not_before": 0}
        points = [{"ts": index, "seq": index + 7, "price": price}
            for index, price in enumerate((10.5, 10.6, 10.7, 10.31, 10.29))]
        fill = first_fill(request, points, False)
        self.assertEqual((fill["sequence"], fill["running_best"], fill["activation"]["sequence"]), (11, "10.7", 8))
        self.assertIsNone(first_difference(fill["resolved_price"], 10.290000000000001))
        with self.assertRaisesRegex(ValueError, "positive-offset"):
            first_fill({"type": "trail", "levels": {"offset": 0}, "not_before": 0}, points, False)

    def test_genuine_tape_rejects_nonpositive_quantity_before_window(self):
        with tempfile.TemporaryDirectory() as directory:
            tape = Path(directory) / "ticks.csv"
            tape.write_text("agg_trade_id,price,quantity,transact_time\n7,10,0,-1\n8,10,1,1\n")
            manifest = {"source": "local fixture", "sha256": file_digest(tape), "first_id": 8,
                "last_id": 8, "count": 1, "start_ms": 0, "end_ms": 60000}
            Path(str(tape) + ".manifest.json").write_text(json.dumps(manifest))
            with self.assertRaisesRegex(ValueError, "nonpositive"):
                load_tick_tape(tape)

    def test_report_only_difference_is_not_explained_as_a_priced_fill(self):
        classification = classify_first_divergence([], [], [], [], [], [],
            {"path": ".totals.net_profit", "expected": 1, "actual": 2})
        self.assertEqual(classification["status"], "UNEXPLAINED")
        self.assertIn("report-only", classification["proof_gap"])


class PortableProcessContract(unittest.TestCase):
    def setUp(self):
        from native_live_test_process import TimedProcess, isolated_output, peak_rss_kib
        self.process_type = TimedProcess
        self.isolated_output = isolated_output
        self.peak_rss_kib = peak_rss_kib

    def test_direct_child_identity_and_cost_without_external_tools(self):
        with tempfile.TemporaryDirectory() as directory:
            output = Path(directory)
            command = [sys.executable, "-B", "-c",
                "import os, time; print(os.getpid(), flush=True); "
                "start = time.process_time()\n"
                "while time.process_time() - start < 0.05: pass\n"
                "raise SystemExit(7)"]
            with (output / "child.log").open("w") as log:
                child = self.process_type(command, output / "cost.json", stdout=log,
                    stderr=subprocess.STDOUT, env={**os.environ, "PATH": ""})
                self.assertEqual(child.wait(), 7)
                self.assertEqual(child.poll(), 7)
            self.assertEqual(int((output / "child.log").read_text()), child.pid)
            receipt = parse_cost(output / "cost.json")
            self.assertEqual(receipt["command"], command)
            self.assertEqual(receipt["pid"], child.pid)
            self.assertEqual(receipt["returncode"], 7)
            self.assertEqual(receipt["backend"], "wait4")
            self.assertGreater(receipt["cpu_seconds"], 0.04)
            self.assertGreater(receipt["wall_seconds"], 0)
            self.assertGreater(receipt["max_rss_kib"], 0)

    def test_sigkill_reaps_the_owned_child_and_retains_its_receipt(self):
        with tempfile.TemporaryDirectory() as directory:
            output = Path(directory)
            command = [sys.executable, "-B", "-c",
                "import time; print('ready', flush=True); time.sleep(60)"]
            with (output / "child.log").open("w") as log:
                child = self.process_type(command, output / "cost.json", stdout=log)
                try:
                    while not (output / "child.log").read_text():
                        self.assertIsNone(child.poll())
                        time.sleep(0.01)
                    self.assertEqual((output / "child.log").read_text(), "ready\n")
                    child.kill()
                    self.assertEqual(child.wait(), -signal.SIGKILL)
                finally:
                    if child.poll() is None:
                        child.kill()
                        child.wait()
            receipt = parse_cost(output / "cost.json")
            self.assertEqual(receipt["pid"], child.pid)
            self.assertEqual(receipt["returncode"], -signal.SIGKILL)
            self.assertGreater(receipt["max_rss_kib"], 0)
            with self.assertRaises(ChildProcessError):
                os.waitpid(child.pid, os.WNOHANG)

    def test_wait_timeout_leaves_child_available_for_cleanup(self):
        with tempfile.TemporaryDirectory() as directory:
            child = self.process_type([sys.executable, "-B", "-c",
                "import time; time.sleep(60)"], Path(directory) / "cost.json")
            try:
                with self.assertRaises(subprocess.TimeoutExpired):
                    child.wait(timeout=0.02)
                self.assertIsNone(child.poll())
            finally:
                child.kill()
                self.assertEqual(child.wait(), -signal.SIGKILL)

    def test_wait_does_not_reap_another_process(self):
        with tempfile.TemporaryDirectory() as directory:
            output = Path(directory)
            first = self.process_type([sys.executable, "-B", "-c", "raise SystemExit(11)"],
                output / "first.json")
            second = self.process_type([sys.executable, "-B", "-c", "raise SystemExit(12)"],
                output / "second.json")
            try:
                self.assertEqual(second.wait(), 12)
                self.assertEqual(first.wait(), 11)
            finally:
                for child in (first, second):
                    if child.poll() is None:
                        child.kill()
                        child.wait()
            self.assertEqual(parse_cost(output / "first.json")["pid"], first.pid)
            self.assertEqual(parse_cost(output / "second.json")["pid"], second.pid)

    def test_each_output_is_fresh_and_existing_ledger_is_preserved(self):
        with tempfile.TemporaryDirectory() as directory:
            root = Path(directory)
            first = self.isolated_output(root)
            (first / "orders.sqlite3").write_bytes(b"existing evidence")
            second = self.isolated_output(root)
            self.assertNotEqual(first, second)
            self.assertEqual(first.parent, root.resolve())
            self.assertEqual(second.parent, root.resolve())
            self.assertEqual(list(second.iterdir()), [])
            self.assertEqual((first / "orders.sqlite3").read_bytes(), b"existing evidence")

    def test_peak_rss_units_are_normalized_for_linux_and_darwin(self):
        self.assertEqual(self.peak_rss_kib(4096, "linux"), 4096)
        self.assertEqual(self.peak_rss_kib(4096, "darwin"), 4)


class SanitizerEpilogueContract(unittest.TestCase):
    def run_child(self, body):
        return subprocess.run([sys.executable, "-B", "-c", textwrap.dedent(body)],
            cwd=Path(__file__).resolve().parent, capture_output=True, text=True)

    def test_main_exception_is_preserved_after_cleanup_and_finalization(self):
        child = self.run_child('''
            from native_live_sanitizer import run_with_finalizer
            def main():
                try:
                    raise RuntimeError("MAIN_FAILURE")
                finally:
                    print("native-cleanup", flush=True)
            def finalize():
                print("finalized", flush=True)
            raise SystemExit(run_with_finalizer(main, finalize))
        ''')
        self.assertEqual(child.returncode, 1, child)
        self.assertIn("RuntimeError: MAIN_FAILURE", child.stderr)
        self.assertEqual(child.stdout.splitlines(), ["native-cleanup", "finalized"])

    def test_explicit_nonzero_exit_and_return_are_preserved(self):
        for statement in ("raise SystemExit(7)", "return 7"):
            with self.subTest(statement=statement):
                child = self.run_child(f'''
                    from native_live_sanitizer import run_with_finalizer
                    def main():
                        {statement}
                    def finalize():
                        print("finalized", flush=True)
                    raise SystemExit(run_with_finalizer(main, finalize))
                ''')
                self.assertEqual(child.returncode, 7, child)
                self.assertEqual(child.stdout, "finalized\n")
                self.assertEqual(child.stderr, "")

    def test_finalization_exceptions_cannot_leave_success(self):
        for fault in ("collection", "completion-report"):
            with self.subTest(fault=fault):
                child = self.run_child(f'''
                    import native_live_sanitizer as sanitizer
                    def fail(*args, **kwargs):
                        raise RuntimeError("FINALIZATION_FAILURE")
                    sanitizer._native_leak_check = lambda: None
                    if {fault!r} == "collection":
                        sanitizer.gc.collect = fail
                    else:
                        sanitizer.print = fail
                    raise SystemExit(sanitizer.run_with_finalizer(lambda: 0,
                        sanitizer.finalize_sanitizer))
                ''')
                self.assertEqual(child.returncode, 1, child)
                self.assertIn("RuntimeError: FINALIZATION_FAILURE", child.stderr)
                self.assertNotIn("Exception ignored", child.stderr)

    def test_successful_completion_finalizes_after_native_cleanup(self):
        child = self.run_child('''
            from native_live_sanitizer import run_with_finalizer
            def main():
                try:
                    return 0
                finally:
                    print("native-cleanup", flush=True)
            def finalize():
                print("finalized", flush=True)
            raise SystemExit(run_with_finalizer(main, finalize))
        ''')
        self.assertEqual(child.returncode, 0, child)
        self.assertEqual(child.stdout.splitlines(), ["native-cleanup", "finalized"])
        self.assertEqual(child.stderr, "")


if __name__ == "__main__":
    unittest.main()
