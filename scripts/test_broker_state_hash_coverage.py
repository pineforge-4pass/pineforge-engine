#!/usr/bin/env python3
"""Mutation controls for generic and source-adapter hash coverage."""
from __future__ import annotations

from contextlib import redirect_stderr, redirect_stdout
from io import StringIO
from pathlib import Path
import tempfile
import unittest

import check_broker_state_hash_coverage as checker
import source_clone

ROOT = Path(__file__).resolve().parents[1]


class Coverage(unittest.TestCase):
    def check(self, mutations=()):
        with tempfile.TemporaryDirectory(prefix="pf-hash-coverage-") as directory:
            root = Path(directory) / "repo"
            # source_clone.py excludes volatile bytecode and pytest cache names.
            source_clone.clone_source_tree(ROOT, root, extra_ignore=(
                "build*", ".git", "corpus", "*.so", "*.a",
                # The ABI checker creates this short-lived root sentinel
                # while CTest runs guards in parallel. It is not source
                # input to this isolated mutation clone.
                ".native-fx-introduced-*"))
            for relative, before, after in mutations:
                path = root / relative
                text = path.read_text()
                self.assertIn(before, text)
                path.write_text(text.replace(before, after, 1))
            output = StringIO()
            with redirect_stdout(output), redirect_stderr(output):
                result = checker.main(root)
            return result, output.getvalue()

    def test_current_tree_passes(self):
        self.assertEqual(self.check()[0], 0)

    def test_native_request_state_folds_are_pinned(self):
        # R5 L7b: the anchor rounding and the arm visibility are request
        # state folded (only when set) into the continuation the generic
        # broker-state hash consumes; losing either fold fails closed.
        for before, after in (
            ("if (anchor->rounding != native_order::NativeAnchorRounding::Raw) {",
             "if (false) {"),
            ("f.u(static_cast<uint64_t>(anchor->rounding));", ""),
            ("if (value.visibility != native_order::NativeArmVisibility::Working) {",
             "if (false) {"),
            ("f.u(static_cast<uint64_t>(value.visibility));", ""),
            # R5 N13: likewise the first-match rule and the arm scope.
            ("if (value.first_match != native_order::NativeArmFirstMatch::AtArmPrint) {",
             "if (false) {"),
            ("f.u(static_cast<uint64_t>(value.first_match));", ""),
            ("if (value.scope != native_order::NativeArmScope::OwnerLot) {", "if (false) {"),
            ("f.u(static_cast<uint64_t>(value.scope));", ""),
        ):
            with self.subTest(before=before):
                result, output = self.check((
                    ("src/native_execution_consumer.cpp", before, after),))
                self.assertEqual(result, 1, output)

    def test_position_peaks_follow_each_lot_insertion(self):
        path = "src/engine_orders.cpp"
        source = (ROOT / path).read_text()
        number = "    lot.closes_before_entry = trades_.size();\n"
        push = "    pyramid_entries_.push_back(std::move(lot));\n"
        read = "    count_filled_position();\n"
        # The line in front distinguishes the two otherwise identical sites.
        for opener, line in (
            ("open_quoted_position", "    pyramid_entries_.clear();\n"),
            ("append_quoted_lot", "    ++position_entry_count_;\n"),
        ):
            front = line + number
            before = front + push + read
            self.assertEqual(source.count(before), 1, opener)
            for case, replacement in (
                ("missing", push),
                ("early", read + push),
                ("conditional", push + "    if (false) count_filled_position();\n"),
            ):
                with self.subTest(opener=opener, case=case):
                    result, output = self.check(((path, before, front + replacement),))
                    self.assertEqual(result, 1, output)
                    self.assertIn(opener, output)

    def test_kernel_recorded_hash_row_is_pinned(self):
        # R5 N5 (RP9): the KernelRecorded recorder appends the per-bar
        # broker-state hash behind the recording switch, exactly once. A
        # dropped, dead, unconditional or relocated append fails closed.
        append = "engine.broker_state_hashes_.push_back(engine.broker_state_hash());"
        counted = "    if (counts) engine.record_closing_point(report_ts, close);\n"
        point = "    else engine.record_equity_point(report_ts, close);\n"
        for before, after in (
            (append, ""),
            ("if (engine.broker_state_hash_recording_) {", "if (false) {"),
            ("if (engine.broker_state_hash_recording_) {", "{"),
            (point, point + "    " + append + "\n"),
            (counted, "    engine.update_equity_extremes();\n" + counted),
        ):
            with self.subTest(before=before, after=after):
                result, output = self.check((
                    ("src/native_execution_consumer.cpp", before, after),))
                self.assertEqual(result, 1, output)

    def test_generic_host_seam_is_pinned(self):
        # R5 N5 (RP10): the fold ends in hash_host_extension, its default
        # reaches the established marker through the deprecated spelling, and
        # the source host uses the generic hook.
        for relative, before, after in (
            ("src/engine_state_hash.cpp", "    hash_host_extension(f);\n", ""),
            ("src/engine_state_hash.cpp", "    hash_host_extension(f);\n",
             "    if (false) { hash_host_extension(f); }\n"),
            ("src/engine_state_hash.cpp", "    hash_host_extension(f);\n",
             "    hash_source_extension(f);\n"),
            ("src/engine_state_hash.cpp", "    hash_source_extension(sink);\n", ""),
            ("src/engine_state_hash.cpp", 'sink.s("source:none");', 'sink.s("");'),
            ("src/source/pine_state_hash.cpp",
             "void source::PineStrategyHost::hash_host_extension(",
             "void source::PineStrategyHost::hash_source_extension("),
        ):
            with self.subTest(relative=relative, before=before, after=after):
                result, output = self.check(((relative, before, after),))
                self.assertEqual(result, 1, output)

    def test_generic_domain_is_pinned(self):
        result, output = self.check((
            ("src/engine_state_hash.cpp", "pineforge-broker-state/v22",
             "pineforge-broker-state/v0"),))
        self.assertEqual(result, 1, output)

    def test_source_domain_is_pinned(self):
        result, output = self.check((
            ("include/pineforge/source/pine_adapter.hpp",
             "pineforge-source-adapter/v6", "pineforge-source-adapter/v0"),))
        self.assertEqual(result, 1, output)

    def test_security_domain_is_pinned(self):
        result, output = self.check((
            ("include/pineforge/source/pine_strategy_host.hpp",
             "pineforge-source-security/v9", "pineforge-source-security/v0"),))
        self.assertEqual(result, 1, output)

    def test_security_site_field_is_enumerated(self):
        result, output = self.check(((
            "src/source/pine_state_hash.cpp", "f.b(pine.lookahead_on);",
            "f.b(false);"),))
        self.assertEqual(result, 1, output)
        self.assertIn("lookahead_on", output)

    def test_adapter_fold_is_required(self):
        result, output = self.check((
            ("src/source/pine_state_hash.cpp", "adapter_.hash_state(f);",
             "adapter_.missing_hash(f);"),))
        self.assertEqual(result, 1, output)

    def test_unknown_waiver_is_rejected(self):
        result, output = self.check((
            ("scripts/broker_state_hash_waivers.txt",
             "trade_start_time_ # Configured execution-window boundary; native admission receives the projected boundary before requests exist.",
             "trade_start_time_ # Configured execution-window boundary; native admission receives the projected boundary before requests exist.\nunknown_state_ # invalid"),))
        self.assertEqual(result, 1, output)

    def test_void_cast_cannot_fake_a_fold(self):
        result, output = self.check(((
            "src/source/pine_state_hash.cpp", "f.b(stream_mode_);",
            "(void)stream_mode_;"),))
        self.assertEqual(result, 1, output)
        self.assertIn("stream_mode_", output)

    def test_constant_cannot_replace_a_fold(self):
        result, output = self.check(((
            "src/source/pine_state_hash.cpp", "f.b(stream_mode_);",
            "f.b(false);"),))
        self.assertEqual(result, 1, output)
        self.assertIn("stream_mode_", output)

    def test_dead_branch_cannot_fake_a_fold(self):
        result, output = self.check(((
            "src/source/pine_state_hash.cpp", "f.b(stream_mode_);",
            "if (false) { f.b(stream_mode_); }"),))
        self.assertEqual(result, 1, output)
        self.assertIn("stream_mode_", output)

    def test_member_above_marker_is_still_covered(self):
        result, output = self.check(((
            "include/pineforge/source/pine_adapter.hpp",
            "    // @source-state begin",
            "    std::uint64_t injected_unhashed_state_ = 0;\n"
            "    // @source-state begin"),))
        self.assertEqual(result, 1, output)
        self.assertIn("injected_unhashed_state_", output)

    def test_nested_struct_field_is_enumerated(self):
        result, output = self.check(((
            "src/source/pine_state_hash.cpp",
            "f.u(feed.columns);",
            "f.u(0);"),))
        self.assertEqual(result, 1, output)
        self.assertIn("columns", output)

    def test_nested_type_definition_is_not_a_member(self):
        # A nested class's own `depth_ = 0` is not a member of the class around
        # it: the statement is cut at its first `=`, which sits inside the braces.
        # A declarator after the closing brace is a member and is still read.
        body = (
            "class Inner { int depth_ = 0; };\n"
            "enum class Kind : unsigned { first_ = 1 };\n"
            "union { int shared_ = 0; double other_; };\n"
            "int kept_ = 0;\n"
            "struct S { int a; } named_;\n")
        self.assertEqual(checker._data_fields(body, trailing_underscore=True),
                         {"kept_", "named_"})

if __name__ == "__main__":
    unittest.main()
