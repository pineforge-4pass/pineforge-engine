#!/usr/bin/env python3
"""Mutation controls for real C++ ABI acceptance/rejection pair handling."""
from __future__ import annotations

import json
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
                self.assertIn("virtual void on_native_margin_call(", text)
                path.write_text(text.replace("virtual void on_native_margin_call(",
                                             "virtual void on_margin_call(", 1))
                with self.assertRaisesRegex(RuntimeError, "required hook: on_native_margin_call"):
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

    def test_new_identity_compares_every_report_word(self):
        # The printed layout with two trades: 18 report words, 14 words a trade,
        # three blocks of 30 statistics, 15 equity figures, one curve point.
        report = [2, 2] + [0] * 16 + [1] * 28 + [2] * 90 + [3] * 15 + [1, 0, 10000., 0]
        before = self.row("sample", *report, 2, 20, 21)
        checker.compare_order_transcripts(
            before, self.row("sample", *report, 2, 30, 31), "alpha", "beta")
        for index in range(len(report)):
            changed = report.copy()
            changed[index] = 7
            with self.subTest(word=index + 1), self.assertRaisesRegex(
                    PairingError, f"non-hash word {index + 1} "):
                checker.compare_order_transcripts(
                    before, self.row("sample", *changed, 2, 30, 31), "alpha", "beta")

    def test_same_identity_refuses_a_changed_report_word_with_equal_hashes(self):
        before = self.row("entry", 8, 2, 20, 21)
        rebuilt = self.row("entry", 9, 2, 20, 21)
        with self.assertRaises(checker.OrderReportBytesChanged):
            checker.compare_order_transcripts(before, rebuilt, "alpha", "alpha")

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
                         "non-hash words equal, broker-state hash words differ on every line "
                         "that carries them (2 of 2)")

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
                         "non-hash words equal, broker-state hash words differ on every line "
                         "that carries them (1 of 2)")

    def test_new_identity_refuses_changed_line_without_hash_suffix(self):
        before = self.row("entry", 3, 2, 20, 21) + self.row("total", 9, 9)
        rebuilt = self.row("entry", 3, 2, 30, 31) + self.row("total", 9, 8)
        with self.assertRaisesRegex(PairingError, "line 2: .*line differs"):
            checker.compare_order_transcripts(before, rebuilt, "alpha", "beta")

    def test_new_identity_refuses_no_hash_bearing_line(self):
        raw = self.row("total", 9, 9)
        with self.assertRaisesRegex(PairingError, "no line carries a broker-state hash suffix"):
            checker.compare_order_transcripts(raw, raw, "alpha", "beta")


if __name__ == "__main__":
    absent = [path for path in PRIVATE_FIXTURE_MANIFESTS if not path.exists()]
    if absent:
        print(PRIVATE_FIXTURE_SKIP_LITERAL + str(absent[0].relative_to(ROOT)))
    unittest.main()
