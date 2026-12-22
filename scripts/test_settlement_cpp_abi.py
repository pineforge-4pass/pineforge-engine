#!/usr/bin/env python3
"""Mutation controls for real C++ ABI acceptance/rejection pair handling."""
from __future__ import annotations

from itertools import product
import json
import math
from pathlib import Path
import shutil
import struct
import tempfile
import unittest
from unittest.mock import patch

import check_settlement_cpp_abi as checker
from private_fixture_policy import fixture_available
from cpp_abi_pairing import CURRENT_EPOCH, PairingError, run_synthetic_pair

ROOT = Path(__file__).resolve().parents[1]
LIVE_HOST_MACRO = "PINEFORGE_HAS_NATIVE_STRATEGY_HOST_" + CURRENT_EPOCH.rsplit("_", 1)[-1].upper()

# The private-fixture PRs move tests/fixtures/native_cpp_abi/ (both relocation
# manifests checker.verify reads) out of the public tree.  Absent, every
# control that reads a manifest skips with the project's pinned literal
# instead of failing inside the checker; present, the suite runs exactly as
# before. Compiler and order-value controls read no private fixture and run
# in both worlds.
PRIVATE_FIXTURE_SKIP_LITERAL = "SKIP private fixtures not present: "
PRIVATE_FIXTURE_MANIFESTS = (checker.MANIFEST, checker.V16_V18_MANIFEST)
requires_private_fixtures = unittest.skipUnless(
    all(fixture_available(path.exists(), path.relative_to(ROOT)) for path in PRIVATE_FIXTURE_MANIFESTS),
    PRIVATE_FIXTURE_SKIP_LITERAL + "tests/fixtures/native_cpp_abi")


class SettlementAbi(unittest.TestCase):
    @requires_private_fixtures
    def test_current_include_tree(self):
        result = checker.verify(ROOT / "include")
        self.assertEqual(result["transition"]["to"], "engine_script_run_v19")

    def test_margin_hooks_follow_host_epoch(self):
        # Supply only the historical records. Check the real public headers
        # even when the private relocation manifests are not installed.
        historical = {
            "schema": "pineforge-r4-d-relocation/v1",
            "transition": {"from": "engine_script_run_v16", "to": "engine_script_run_v18"},
            "addedVirtuals": [
                "prepare_native_begin", "on_native_bar_open", "on_native_input",
                "on_native_tick", "on_native_timeframe_bar", "on_native_margin_call",
                "on_native_recalculate", "on_native_sub_bar", "resolve_margin_requirement",
                "margin_check_allowed", "resolve_anchored_level", "hash_host_extension",
            ],
        }
        transition = {
            "schema": "pineforge-epoch-relocation/v1",
            "transition": {"from": "engine_script_run_v18", "to": "engine_script_run_v19"},
            "hostCapability": {"from": "PINEFORGE_HAS_NATIVE_STRATEGY_HOST_V18",
                               "to": "PINEFORGE_HAS_NATIVE_STRATEGY_HOST_V19"},
            "orderEpoch": {"from": "native_order_v6", "to": "native_order_v7"},
            "addedVirtuals": [], "removedVirtuals": [],
            "rejectionPairs": [["v18-frozen", "v19-current"], ["v19-current", "v18-frozen"]],
        }
        with patch.object(checker, "V16_V18_MANIFEST") as older, patch.object(checker, "MANIFEST") as later:
            older.read_text.return_value = json.dumps(historical)
            later.read_text.return_value = json.dumps(transition)
            checker.verify(ROOT / "include")

            with tempfile.TemporaryDirectory() as directory:
                include = Path(directory) / "include"
                shutil.copytree(ROOT / "include", include)
                path = include / "pineforge/native_host.hpp"
                text = path.read_text()
                self.assertIn("virtual void on_margin_call(", text)
                path.write_text(text.replace("virtual void on_margin_call(",
                                             "virtual void on_native_margin_call(", 1))
                with self.assertRaisesRegex(RuntimeError, "required hook: on_margin_call"):
                    checker.verify(include)

            for name in ("on_native_margin_call", "resolve_margin_requirement", "margin_check_allowed"):
                with self.subTest(missing=name):
                    hooks = [hook for hook in historical["addedVirtuals"] if hook != name]
                    older.read_text.return_value = json.dumps({**historical, "addedVirtuals": hooks})
                    with self.assertRaisesRegex(RuntimeError, "relocation manifest omits a native hook"):
                        checker.verify(ROOT / "include")

    @requires_private_fixtures
    def test_retired_header_is_refused(self):
        with tempfile.TemporaryDirectory() as directory:
            root = Path(directory)
            include = root / "include"
            shutil.copytree(ROOT / "include", include)
            path = include / checker.RETIRED_HEADER
            path.parent.mkdir(parents=True, exist_ok=True)
            path.write_text("#pragma once\n")
            with self.assertRaises(RuntimeError):
                checker.verify(include)

    @requires_private_fixtures
    def test_missing_hook_is_refused(self):
        with tempfile.TemporaryDirectory() as directory:
            root = Path(directory)
            include = root / "include"
            shutil.copytree(ROOT / "include", include)
            path = include / "pineforge/native_host.hpp"
            path.write_text(path.read_text().replace(
                "virtual void prepare_native_begin", "virtual void missing_begin_hook", 1))
            with self.assertRaises(RuntimeError):
                checker.verify(include)

    def test_real_link_accept_and_reject_pair(self) -> None:
        compiler = shutil.which("c++")
        self.assertIsNotNone(compiler)
        self.assertEqual(run_synthetic_pair(compiler), ["accept", "reject"])

    def test_unknown_pair_kind_is_refused(self) -> None:
        from cpp_abi_pairing import _source
        with self.assertRaises(PairingError):
            _source("engine_script_run_v19", "unknown")

    @requires_private_fixtures
    def test_capability_macros_of_earlier_epochs_are_refused(self):
        live = f"#define {LIVE_HOST_MACRO} 1"
        for earlier in ("PINEFORGE_HAS_NATIVE_STRATEGY_HOST_V18",
                        "PINEFORGE_HAS_NATIVE_STRATEGY_HOST_V19"):
            with self.subTest(earlier=earlier), tempfile.TemporaryDirectory() as directory:
                include = Path(directory) / "include"
                shutil.copytree(ROOT / "include", include)
                path = include / "pineforge/native_host.hpp"
                text = path.read_text()
                self.assertIn(live, text)
                path.write_text(text.replace(live, live + "\n#define " + earlier + " 1", 1))
                with self.assertRaisesRegex(RuntimeError, "still defines the " + earlier):
                    checker.verify(include)

    @requires_private_fixtures
    def test_missing_live_capability_macro_is_refused(self):
        live = f"#define {LIVE_HOST_MACRO} 1"
        with tempfile.TemporaryDirectory() as directory:
            include = Path(directory) / "include"
            shutil.copytree(ROOT / "include", include)
            path = include / "pineforge/native_host.hpp"
            text = path.read_text()
            self.assertIn(live, text)
            path.write_text(text.replace(live, "#define PINEFORGE_HAS_NATIVE_STRATEGY_HOST_V19 1", 1))
            with self.assertRaisesRegex(
                    RuntimeError,
                    f"omits its {LIVE_HOST_MACRO} capability macro"):
                checker.verify(include)

    def test_current_order_epoch(self):
        self.assertEqual(checker.verify_order_epoch(ROOT / "include"), "native_order_v9")

    def test_stale_order_epochs_are_refused(self):
        for stale in ("native_order_v6", "native_order_v7"):
            with self.subTest(stale=stale), tempfile.TemporaryDirectory() as directory:
                include = Path(directory) / "include"
                shutil.copytree(ROOT / "include", include)
                path = include / "pineforge/native_order.hpp"
                before = "inline namespace native_order_v9 {"
                self.assertIn(before, path.read_text())
                path.write_text(path.read_text().replace(before, "inline namespace " + stale + " {", 1))
                with self.assertRaisesRegex(RuntimeError, "native_order_v9"):
                    checker.verify_order_epoch(include)

    def test_successful_stale_link_is_not_a_refusal(self):
        with self.assertRaisesRegex(PairingError, "unexpectedly linked"):
            checker.require_order_rejection(0, "")

    def test_unrelated_link_failure_is_not_a_refusal(self):
        for diagnostic in ("cannot find -lpineforge",
                           "undefined reference to `unrelated_symbol'",
                           "native_order_v7::WorkingRequestCore::WorkingRequestCore: syntax error",
                           "native_order_v7::WorkingRequestCore::WorkingRequestCore: syntax error\n"
                           "undefined reference to `unrelated_symbol'"):
            with self.subTest(diagnostic=diagnostic):
                with self.assertRaisesRegex(PairingError, "wrong reason"):
                    checker.require_order_rejection(1, diagnostic)

    def test_old_namespace_must_be_named_by_the_linker(self):
        checker.require_order_rejection(
            1, "undefined reference to `pineforge::native_order::native_order_v7"
               "::WorkingRequestCore::WorkingRequestCore(...)'")
        checker.require_order_rejection(
            1, 'Undefined symbols for architecture arm64:\n'
               '  "pineforge::native_order::native_order_v7::WorkingRequestCore'
               '::WorkingRequestCore(...)", referenced from:\n  _main in order_v7.o')
        with self.assertRaisesRegex(PairingError, "signal"):
            checker.require_order_rejection(
                -11, "undefined reference to `pineforge::native_order::native_order_v7"
                     "::WorkingRequestCore::WorkingRequestCore(...)'")
        with self.assertRaisesRegex(PairingError, "wrong reason"):
            checker.require_order_rejection(
                1, "undefined reference to `pineforge::native_order::native_order_v9"
                   "::WorkingRequestCore::WorkingRequestCore(...)'")

    def test_empty_or_banner_only_report_comparison_is_refused(self):
        for raw in (b"", b"test_native_settlement_row_finite: ok (0 rows)\n",
                    b"finite_closed_zero not-a-binary64-word\n"):
            with self.subTest(raw=raw):
                with self.assertRaises(PairingError):
                    checker.require_report_transcript(raw)

    @requires_private_fixtures
    def test_missing_tick_hook_is_refused(self):
        with tempfile.TemporaryDirectory() as directory:
            root = Path(directory)
            include = root / "include"
            shutil.copytree(ROOT / "include", include)
            path = include / "pineforge/native_host.hpp"
            path.write_text(path.read_text().replace(
                "virtual void on_native_tick", "virtual void missing_tick_hook", 1))
            with self.assertRaises(RuntimeError):
                checker.verify(include)

    @requires_private_fixtures
    def test_missing_host_hash_extension_is_refused(self):
        # The generic hash extension and the deprecated spelling it
        # forwards to are both v18 BacktestEngine virtuals.
        for name in ("hash_host_extension", "hash_source_extension"):
            with self.subTest(name=name), tempfile.TemporaryDirectory() as directory:
                root = Path(directory)
                include = root / "include"
                shutil.copytree(ROOT / "include", include)
                path = include / "pineforge/engine.hpp"
                path.write_text(path.read_text().replace(
                    "virtual void " + name + "(", "virtual void missing_" + name + "(", 1))
                with self.assertRaises(RuntimeError):
                    checker.verify(include)


class OrderRebuildComparison(unittest.TestCase):
    @staticmethod
    def row(name, *words):
        def hex_word(value):
            return struct.pack(">d", value).hex() if isinstance(value, float) else f"{value:016x}"

        return (" ".join([name, *map(hex_word, words)]) + "\n").encode("ascii")

    @staticmethod
    def empty_group(bars):
        nan = float("nan")
        return [0, 0, 0, 0, nan, *([0] * 6), *([nan] * 12), 0, nan, 0, 0, bars, bars, bars]

    def snapshot_pair(self, mark, closed_pnl, before, rebuilt):
        old_empty, new_empty = map(self.empty_group, (float("nan"), 0.))
        count = 1 if closed_pnl is None else 2
        net = 0.0 if closed_pnl is None else closed_pnl
        total = net + mark
        closed = [1, 2, 50., 50. + net, net, net * 2, 1, 0, 0, 1., 0, 1, 2, 0]
        marked = [1, 4, 200., 200. + mark, mark, mark / 2, 1, 0, 0, 1., 0, 1, 4, 1]
        trades = marked if closed_pnl is None else closed + marked

        def snapshot(profit, stats, empty, hashes):
            report = [count, count, profit, 5, 5] + [0] * 13
            equity = [0] * 14 + [mark]
            curve = [2, 0, 10000., 0, 4, 10000. + total, mark]
            return self.row("sample", *report, *trades, *stats, *stats, *empty,
                            *equity, *curve, len(hashes), *hashes)

        return (snapshot(total, before, old_empty, [20, 21]),
                snapshot(net, new_empty if rebuilt is None else rebuilt, new_empty, [30, 31]))

    def snapshots(self, mixed, *, even=False):
        nan = float("nan")

        def winners(n, net, mean, pct, largest, largest_pct, bars, loss_bars=nan):
            capital_pct = net / 10000.0 * 100.0
            return [n, n, 0, 0, 100., net, capital_pct, net, capital_pct, 0, 0, nan,
                    mean, pct, mean, pct, nan, nan, nan, largest, largest_pct, nan, nan,
                    0, mean, n, 0, bars, bars, loss_bars]

        if mixed:
            before = winners(2, 6., 3., 3., 4., 4., 3.)
            rebuilt = winners(1, 2., 2., 4., 2., 4., 2., 0.)
            return self.snapshot_pair(4., 2., before, rebuilt)
        if even:
            before = [1, 0, 0, 1, 0, *([0] * 6), nan, 0, 0, *([nan] * 9),
                      0, 0, 0, 0, 4., nan, nan]
            return self.snapshot_pair(0., None, before, None)
        return self.snapshot_pair(4., None, winners(1, 4., 4., 2., 4., 2., 4.), None)

    def loss_snapshots(self, closed_pnl):
        nan = float("nan")

        def losses(n, amount, mean, pct, largest, largest_pct, bars, no_wins=nan):
            capital_pct = amount / 10000.0 * 100.0
            return [n, 0, n, 0, 0, -amount, -capital_pct, 0, 0, amount, capital_pct, 0,
                    -mean, -pct, nan, nan, mean, pct, no_wins, nan, nan, largest, largest_pct,
                    0, -mean, 0, n, bars, no_wins, bars]

        if closed_pnl is None:
            before = losses(1, 4., 4., 2., 4., 2., 4.)
            rebuilt = None
        elif closed_pnl < 0:
            # The mark loses more money, but the closed trade loses a larger percentage.
            before = losses(2, 6., 3., 3., 4., 4., 3.)
            rebuilt = losses(1, 2., 2., 4., 2., 4., 2., 0.)
        else:
            before = [2, 1, 1, 0, 50., -2., -0.02, 2., 0.02, 4., 0.04, 0.5,
                      -1., 1., 2., 4., 4., 2., 0.5, 2., 4., 4., 2., 0, -1., 1, 1, 3., 2., 4.]
            rebuilt = [1, 1, 0, 0, 100., 2., 0.02, 2., 0.02, 0, 0, nan, 2., 4., 2., 4.,
                       nan, nan, nan, 2., 4., nan, nan, 0, 2., 1, 0, 2., 2., 0.]
        return self.snapshot_pair(-4., closed_pnl, before, rebuilt)

    def test_new_identity_accepts_open_loss_alone_or_after_closed_loss(self):
        for closed_pnl in (None, -2.):
            with self.subTest(closed_pnl=closed_pnl):
                before, rebuilt = self.loss_snapshots(closed_pnl)
                result = checker.compare_order_transcripts(before, rebuilt, "alpha", "beta")
                self.assertIn("open lot explained a difference in 1 row", result)

    def test_open_loss_after_win_changes_both_ratios_to_nan(self):
        before, rebuilt = self.loss_snapshots(2.)
        result = checker.compare_order_transcripts(before, rebuilt, "alpha", "beta")
        self.assertIn("open lot explained a difference in 1 row", result)

    def test_open_loss_refuses_one_bit_error_in_either_report(self):
        loss_offsets = (2, 9, 10, 11, 16, 17, 18, 21, 22, 26, 29)
        for closed_pnl in (None, -2., 2.):
            before, rebuilt = self.loss_snapshots(closed_pnl)
            first_stats = 33 if closed_pnl is None else 47
            for block, offset, side in product((0, 30), loss_offsets, (0, 1)):
                index = first_stats + block + offset
                with self.subTest(closed_pnl=closed_pnl, word=index, side=side):
                    rows = [before, rebuilt]
                    words = rows[side].split()
                    words[index] = f"{int(words[index], 16) ^ 1:016x}".encode()
                    rows[side] = b" ".join(words) + b"\n"
                    with self.assertRaisesRegex(PairingError, f"non-hash word {index} "):
                        checker.compare_order_transcripts(*rows, "alpha", "beta")

    def test_new_identity_checks_open_mark_and_mixed_report(self):
        for mixed in (False, True):
            with self.subTest(mixed=mixed):
                before, rebuilt = self.snapshots(mixed)
                result = checker.compare_order_transcripts(before, rebuilt, "alpha", "beta")
                self.assertIn("open lot explained a difference in 1 row", result)

    def test_open_lot_count_includes_even_mark_with_unchanged_net(self):
        before, rebuilt = self.snapshots(False)
        flat_before, flat_rebuilt = self.snapshots(False, even=True)
        result = checker.compare_order_transcripts(before + flat_before, rebuilt + flat_rebuilt,
                                                   "alpha", "beta")
        self.assertIn("open lot explained a difference in 2 rows", result)

    def test_open_report_rejects_wrong_bits_or_missing_change(self):
        for mixed in (False, True):
            before, rebuilt = self.snapshots(mixed)
            left, right = before.split(), rebuilt.split()
            with self.subTest(mixed=mixed, unchanged="whole report"):
                stale = b" ".join(left[:-2] + right[-2:]) + b"\n"
                with self.assertRaises(PairingError):
                    checker.compare_order_transcripts(before, stale, "alpha", "beta")
            # Include the hash length, but leave the two new hash values distinct.
            # The six equity words that follow the account's path may differ.
            equity = 1 + 18 + 14 * int(left[2], 16) + 3 * 30
            path = {equity + offset for offset in (0, 1, 2, 3, 11, 12)}
            for index in range(1, len(left) - 2):
                for side in (left, right):
                    original = side[index]
                    with self.subTest(mixed=mixed, word=index, before=side is left):
                        side[index] = f"{int(original, 16) ^ 1:016x}".encode()
                        if index in path:
                            checker.compare_order_transcripts(b" ".join(left), b" ".join(right),
                                                              "alpha", "beta")
                        else:
                            with self.assertRaises(PairingError):
                                checker.compare_order_transcripts(b" ".join(left), b" ".join(right),
                                                                  "alpha", "beta")
                    side[index] = original
                if left[index] != right[index]:
                    with self.subTest(mixed=mixed, unchanged=index):
                        stale = right.copy()
                        stale[index] = left[index]
                        with self.assertRaises(PairingError):
                            checker.compare_order_transcripts(before, b" ".join(stale), "alpha", "beta")

    def test_open_report_requires_zero_fee_open_trade_and_printed_layout(self):
        for mixed in (False, True):
            before, rebuilt = self.snapshots(mixed)
            start = 19 + (14 if mixed else 0)
            for index, value in ((start + 10, 0x8000000000000000), (start + 10, 0x3ff0000000000000),
                                 (start + 13, 0), (2, 3), (-10, 1)):
                with self.subTest(mixed=mixed, word=index, value=value):
                    left, right = before.split(), rebuilt.split()
                    left[index] = right[index] = f"{value:016x}".encode()
                    with self.assertRaises(PairingError):
                        checker.compare_order_transcripts(b" ".join(left), b" ".join(right),
                                                          "alpha", "beta")

    def test_same_identity_refuses_open_report_change_even_with_identical_hashes(self):
        for mixed in (False, True):
            with self.subTest(mixed=mixed):
                before, rebuilt = self.snapshots(mixed)
                same_hashes = b" ".join(rebuilt.split()[:-2] + before.split()[-2:]) + b"\n"
                with self.assertRaises(checker.OrderReportBytesChanged):
                    checker.compare_order_transcripts(before, same_hashes, "alpha", "alpha")

    def test_same_identity_accepts_identical_bytes(self):
        raw = self.row("entry", 8, 2, 20, 21)
        self.assertEqual(checker.compare_order_transcripts(raw, raw, "alpha", "alpha"),
                         "order rebuild: full compare (identity alpha)")

    def test_same_identity_refuses_one_changed_word(self):
        before = self.row("entry", 8, 2, 20, 21)
        rebuilt = self.row("entry", 8, 2, 20, 22)
        with self.assertRaisesRegex(PairingError, "rebuilt module changed trade/report bytes"):
            checker.compare_order_transcripts(before, rebuilt, "alpha", "alpha")

    def test_new_identity_accepts_all_hash_words_changing(self):
        before = self.row("entry", 3, 2, 20, 21) + self.row("exit", 8, 1, 22)
        rebuilt = self.row("entry", 3, 2, 30, 31) + self.row("exit", 8, 1, 32)
        self.assertEqual(checker.compare_order_transcripts(before, rebuilt, "alpha", "beta"),
                         "order rebuild: identity alpha -> beta: 2 lines, "
                         "open lot explained a difference in 0 rows, other non-hash words equal, "
                         "broker-state hash words differ on every line that carries them (2 of 2)")

    def test_new_identity_refuses_one_equal_hash_word(self):
        before = self.row("entry", 8, 1, 20) + self.row("exit", 8, 2, 21, 22)
        rebuilt = self.row("entry", 8, 1, 30) + self.row("exit", 8, 2, 31, 22)
        with self.assertRaisesRegex(PairingError, "line 2: .*hash word .*equal"):
            checker.compare_order_transcripts(before, rebuilt, "alpha", "beta")

    def test_new_identity_refuses_changed_non_hash_word(self):
        before = self.row("entry", 8, 2, 20, 21)
        rebuilt = self.row("entry", 9, 2, 30, 31)
        with self.assertRaisesRegex(PairingError, "line 1: .*non-hash word"):
            checker.compare_order_transcripts(before, rebuilt, "alpha", "beta")

    def timeframe_pair(self, before, rebuilt, *, before_script=300, rebuilt_script=300):
        def line(input_seconds, script_seconds, hashes):
            report = [0] * 10 + [input_seconds, script_seconds] + [0] * 6
            return self.row("sample", *report, len(hashes), *hashes)

        return line(before, before_script, (20, 21)), line(rebuilt, rebuilt_script, (30, 31))

    def test_new_identity_accepts_input_timeframe_from_script(self):
        before, rebuilt = self.timeframe_pair(0, 300)
        checker.compare_order_transcripts(before, rebuilt, "alpha", "beta")

    def test_new_identity_takes_input_timeframe_from_the_configured_input(self):
        # The report fixture configures a five-minute input. With both script words at
        # zero, only the configured input can give word 11 its 300 seconds.
        before, rebuilt = self.timeframe_pair(0, 300, before_script=0, rebuilt_script=0)
        checker.compare_order_transcripts(before, rebuilt, "alpha", "beta")

    def test_new_identity_refuses_wrong_input_timeframe(self):
        before, rebuilt = self.timeframe_pair(0, 60)
        with self.assertRaisesRegex(PairingError, "non-hash word 11 violates the input timeframe rule"):
            checker.compare_order_transcripts(before, rebuilt, "alpha", "beta")

    def test_new_identity_refuses_replacing_nonzero_input_timeframe(self):
        before, rebuilt = self.timeframe_pair(5, 300)
        with self.assertRaisesRegex(PairingError, "non-hash word 11 violates the input timeframe rule"):
            checker.compare_order_transcripts(before, rebuilt, "alpha", "beta")

    def test_new_identity_refuses_input_timeframe_when_script_timeframe_changes(self):
        before, rebuilt = self.timeframe_pair(0, 300, rebuilt_script=60)
        with self.assertRaisesRegex(PairingError, "non-hash word 11 violates the input timeframe rule"):
            checker.compare_order_transcripts(before, rebuilt, "alpha", "beta")

    def test_new_identity_accepts_equal_input_timeframes(self):
        before, rebuilt = self.timeframe_pair(5, 5)
        checker.compare_order_transcripts(before, rebuilt, "alpha", "beta")

    def test_new_identity_refuses_changed_hash_length(self):
        before = self.row("entry", 8, 2, 20, 21)
        rebuilt = self.row("entry", 8, 1, 30, 31)
        with self.assertRaisesRegex(PairingError, "line 1: .*hash length"):
            checker.compare_order_transcripts(before, rebuilt, "alpha", "beta")

    def test_new_identity_refuses_different_word_counts(self):
        before = self.row("entry", 8, 2, 20, 21)
        rebuilt = self.row("entry", 8, 2, 30)
        with self.assertRaisesRegex(PairingError, "line 1: .*word count"):
            checker.compare_order_transcripts(before, rebuilt, "alpha", "beta")

    def test_new_identity_accepts_identical_line_without_hash_suffix(self):
        before = self.row("entry", 3, 2, 20, 21) + self.row("total", 9, 9)
        rebuilt = self.row("entry", 3, 2, 30, 31) + self.row("total", 9, 9)
        self.assertEqual(checker.compare_order_transcripts(before, rebuilt, "alpha", "beta"),
                         "order rebuild: identity alpha -> beta: 2 lines, "
                         "open lot explained a difference in 0 rows, other non-hash words equal, "
                         "broker-state hash words differ on every line that carries them (1 of 2)")

    def test_new_identity_refuses_changed_line_without_hash_suffix(self):
        before = self.row("entry", 3, 2, 20, 21) + self.row("total", 9, 9)
        rebuilt = self.row("entry", 3, 2, 30, 31) + self.row("total", 9, 8)
        with self.assertRaisesRegex(PairingError, "line 2: .*line differs"):
            checker.compare_order_transcripts(before, rebuilt, "alpha", "beta")

    def test_new_identity_refuses_no_hash_bearing_line(self):
        raw = self.row("total", 9, 9)
        with self.assertRaisesRegex(PairingError, "no line carries a broker-state hash suffix"):
            checker.compare_order_transcripts(raw, raw, "alpha", "beta")

    def test_new_identity_requires_zero_bars_for_empty_groups(self):
        nan = float("nan")

        def stats(wins, losses, empty):
            result = self.empty_group(empty)
            result[:4] = [wins + losses, wins, losses, 0]
            if wins + losses:
                result[27] = 2.
            if wins:
                result[14], result[28] = 3., 2.
            if losses:
                result[16], result[29] = 4., 2.
                result[18] = 0.75 if wins else empty
            return result

        def line(sides, empty, hashes):
            words = [w for side in sides for w in stats(*side, empty)]
            return self.row("sample", 2, 2, *([0] * (16 + 2 * 14)), *words, *([0] * 15),
                            1, 0, 10000., 0, 2, *hashes)

        first = 1 + 18 + 2 * 14
        for sides in (((2, 0), (2, 0), (0, 0)), ((0, 2), (0, 2), (0, 0)), ((1, 1), (1, 0), (0, 1))):
            before, rebuilt = line(sides, nan, (20, 21)), line(sides, 0., (30, 31))
            checker.compare_order_transcripts(before, rebuilt, "alpha", "beta")
            old, new = before.split(), rebuilt.split()
            changed = [i for i in range(first, first + 90) if old[i] != new[i]]
            wanted = [first + 30 * block + offset for block, (wins, losses) in enumerate(sides)
                      for offset, empty in ((18, losses and not wins), (27, not wins + losses),
                                            (28, not wins), (29, not losses)) if empty]
            self.assertEqual(changed, wanted)
            for index in wanted:
                for left, right in ((old[index], old[index]), (new[index], new[index]),
                                    (old[index], b"3ff0000000000000")):
                    with self.subTest(sides=sides, word=index, before=left, rebuilt=right):
                        a, b = old.copy(), new.copy()
                        a[index], b[index] = left, right
                        with self.assertRaisesRegex(PairingError, f"non-hash word {index} "):
                            checker.compare_order_transcripts(b" ".join(a), b" ".join(b), "alpha", "beta")

    def test_new_identity_accepts_path_equity_words(self):
        trades = 2
        prefix = [trades, trades] + [0] * (16 + trades * 14)
        old_stats, new_stats = (self.empty_group(bars) * 3 for bars in (float("nan"), 0.))
        equity = [0] * 15
        curve = [1, 0, 10000., 0]
        before = self.row("sample", *prefix, *old_stats, *equity, *curve, 2, 20, 21)
        for offset in (0, 1, 2, 3, 11, 12):
            equity[offset] ^= 1
        rebuilt = self.row("sample", *prefix, *new_stats, *equity, *curve, 2, 30, 31)
        result = checker.compare_order_transcripts(before, rebuilt, "alpha", "beta")
        self.assertIn("open lot explained a difference in 0 rows", result)

    def test_new_identity_requires_the_buy_and_hold_of_whole_size_steps(self):
        def line(start, returns, hashes):
            trade = [1, 3, start, 103., 2., 2. / 101. * 100., 1, 0, 0, 1., 0, 1, 3, 0]
            # The same closed trade on both sides, with no empty group to explain.
            stats = [2, 1, 1, 0, *([0] * 12), 0, 0, 0, *([0] * 8), 2., 2., 2.]
            equity = [0] * 4 + [*returns] + [0] * 9
            return self.row("sample", 2, 2, *([0] * 16), *trade, *trade, *(stats * 3), *equity,
                            1, 0, 10000., 0, 2, *hashes)

        # 100 to 105 with all the money: 10000 * 0.05, in double arithmetic.
        move = 105. / 100. - 1.
        frozen = 10000. * move, move * 100.
        # 10000 / 101 = 99.00990099 whole steps of 1e-8, each 105 - 101 = 4 up.
        gain = 396.03960396
        rebuilt = gain, gain / 10000. * 100.
        hashes = (20, 21), (30, 31)
        before, after = line(101., frozen, hashes[0]), line(101., rebuilt, hashes[1])
        checker.compare_order_transcripts(before, after, "alpha", "beta")
        self.assertEqual([i for i, (a, b) in enumerate(zip(before.split(), after.split()))
                          if a != b], [141, 142, 157, 158])
        up = math.nextafter
        for left, right in ((frozen, frozen), (rebuilt, rebuilt), (rebuilt, frozen),
                            (frozen, (up(gain, 0.), rebuilt[1])),
                            (frozen, (gain, up(rebuilt[1], 9.))),
                            (frozen, (10000. / 101. * 4., rebuilt[1])),
                            ((up(frozen[0], 0.), frozen[1]), rebuilt)):
            with self.subTest(before=left, rebuilt=right):
                a, b = line(101., left, hashes[0]), line(101., right, hashes[1])
                if left == right == rebuilt:
                    # Not the frozen figures: the plain comparison, bit for bit.
                    checker.compare_order_transcripts(a, b, "alpha", "beta")
                    continue
                with self.assertRaisesRegex(PairingError, "non-hash word 14[12] "):
                    checker.compare_order_transcripts(a, b, "alpha", "beta")
        # Another entry price needs other figures.
        with self.assertRaisesRegex(PairingError, "non-hash word 141 "):
            checker.compare_order_transcripts(line(102., frozen, hashes[0]),
                                              line(102., rebuilt, hashes[1]), "alpha", "beta")

    def test_new_identity_values_the_entry_bar_at_its_last_fill(self):
        start, minute = 1704067200000, 60000

        def line(curve, ratios, hashes, *, exit_bar=3):
            # Two lots bought at 101 in bar 1 and sold at 103 in bar 3.
            trade = [1, 3, 101., 103., 2., 2. / 101. * 100., 1, 0, 0, 1., 0, 1, exit_bar, 0]
            stats = [2, 1, 1, 0, *([0] * 12), 0, 0, 0, *([0] * 8), 2., 2., 2.]
            points = [word for bar, (equity, earned) in enumerate(curve)
                      for word in (start + bar * 5 * minute, equity, earned)]
            return self.row("sample", 2, 2, *([0] * 16), *trade, *trade, *(stats * 3),
                            *([0] * 8), *ratios, *([0] * 5), len(curve), *points, 2, *hashes)

        # Bar 1 closes at 102, one point above both lots; bar 2 at 103, two points.
        frozen = [(10000., 0.), (10002., 2.), (10004., 4.), (10004., 0.), (10004., 0.)]
        # Right after the fill at 101 the two lots have earned nothing.
        rebuilt = [(10000., 0.), (10000., 0.), *frozen[2:]]
        times = [start + bar * 5 * minute for bar in range(5)]
        old = checker._bar_ratios(times, [equity for equity, _ in frozen])
        new = checker._bar_ratios(times, [equity for equity, _ in rebuilt])
        # By hand. A year of 365.25 days has 105192 bars of 5 minutes, so the ratio
        # is scaled by 324.3331 and the free return is 0.02 / 105192 = 1.9013e-7 a bar.
        # Rebuilt returns 0, 4e-4, 0, 0: mean 1e-4, squares 3 * 1e-8 + 9e-8 = 12e-8,
        # deviation sqrt(12e-8 / 3) = 2e-4. (1e-4 - 1.9013e-7) / 2e-4 * 324.3331 = 161.8583.
        self.assertAlmostEqual(new[0], 161.8583, places=3)
        # Frozen returns 2e-4, 2 / 10002, 0, 0: mean 9.9990e-5, deviation 1.15459e-4.
        # (9.9990e-5 - 1.9013e-7) / 1.15459e-4 * 324.3331 = 280.347.
        self.assertAlmostEqual(old[0], 280.347, delta=0.01)
        # Below the free return lie 3 of 4 bars now and 2 of 4 before, each by 1.9013e-7.
        # 9.98099e-5 / (1.9013e-7 * sqrt(3 / 4)) * 324.3331 = 196600; before,
        # 9.97999e-5 / (1.9013e-7 * sqrt(2 / 4)) * 324.3331 = 240760.
        self.assertAlmostEqual(new[1], 196600., delta=30.)
        self.assertAlmostEqual(old[1], 240760., delta=30.)

        hashes = (20, 21), (30, 31)
        before, after = line(frozen, old, hashes[0]), line(rebuilt, new, hashes[1])
        checker.compare_order_transcripts(before, after, "alpha", "beta")
        self.assertEqual([i for i, (a, b) in enumerate(zip(before.split(), after.split()))
                          if a != b], [145, 146, 157, 158, 169, 170])
        up = math.nextafter
        wrong = [(10000., 0.), (up(10000., 9e9), 0.), *frozen[2:]]
        for word, curve, ratios in ((145, rebuilt, old), (145, frozen, old),
                                    (145, rebuilt, (up(new[0], 0.), new[1])),
                                    (146, rebuilt, (new[0], up(new[1], 0.))),
                                    (157, wrong, new), (157, frozen, new),
                                    (158, [rebuilt[0], (10000., 2.), *frozen[2:]], new)):
            with self.subTest(word=word), self.assertRaisesRegex(
                    PairingError, f"non-hash word {word} violates the last fill rule"):
                checker.compare_order_transcripts(before, line(curve, ratios, hashes[1]),
                                                  "alpha", "beta")
        # Another bar keeps the plain comparison.
        moved = [*rebuilt[:2], (10005., 4.), *frozen[3:]]
        with self.assertRaisesRegex(PairingError, "non-hash word 160 differs"):
            checker.compare_order_transcripts(before, line(moved, new, hashes[1]), "alpha", "beta")
        # So does a row that closes in the bar it opened in.
        with self.assertRaisesRegex(PairingError, "non-hash word 145 differs"):
            checker.compare_order_transcripts(
                line(frozen, old, hashes[0], exit_bar=1),
                line(rebuilt, new, hashes[1], exit_bar=1), "alpha", "beta")

    def test_new_identity_refuses_sharpe_bar_change_with_path_equity_words(self):
        trades = 2
        prefix = [trades, trades] + [0] * (16 + trades * 14)
        old_stats, new_stats = (self.empty_group(bars) * 3 for bars in (float("nan"), 0.))
        equity = [0] * 15
        curve = [1, 0, 10000., 0]
        before = self.row("sample", *prefix, *old_stats, *equity, *curve, 2, 20, 21)
        sharpe_bar = 8
        for offset in (0, 1, 2, 3, 11, 12, sharpe_bar):
            equity[offset] ^= 1
        rebuilt = self.row("sample", *prefix, *new_stats, *equity, *curve, 2, 30, 31)
        with self.assertRaisesRegex(PairingError, f"non-hash word {1 + len(prefix) + 90 + sharpe_bar} "):
            checker.compare_order_transcripts(before, rebuilt, "alpha", "beta")


if __name__ == "__main__":
    absent = [path for path in PRIVATE_FIXTURE_MANIFESTS if not path.exists()]
    if absent:
        print(PRIVATE_FIXTURE_SKIP_LITERAL + str(absent[0].relative_to(ROOT)))
    unittest.main()
