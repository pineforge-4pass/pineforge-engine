#!/usr/bin/env python3
"""Mutation controls for the all-field pending-intent projection checker."""
from __future__ import annotations

from pathlib import Path
import tempfile
import unittest

import source_clone
import test_pending_intent_view as checker


ROOT = Path(__file__).resolve().parents[1]
CREATED_BAR = "out->created_bar = out->birth_bar = out->birth_cursor_index = -1;"
BIRTH = "out->birth_bar = out->birth_cursor_index = -1;"


class ProjectionCoverage(unittest.TestCase):
    def check(self, mutations=()):
        temporary = tempfile.TemporaryDirectory(prefix="pf-intent-view-")
        self.addCleanup(temporary.cleanup)
        root = Path(temporary.name) / "repo"
        # source_clone.py excludes volatile bytecode and pytest cache names.
        source_clone.clone_source_tree(ROOT, root, extra_ignore=(
            ".git", "build*", "corpus", "benchmarks", "*.a", "*.so", ".native-fx-introduced-*", ".ccache"))
        for relative, before, after in mutations:
            path = root / relative
            text = path.read_text()
            self.assertIn(before, text)
            path.write_text(text.replace(before, after, 1))
        try:
            result = checker.check(root)
            return result, ""
        except ValueError as error:
            return None, str(error)

    def test_current_tree_passes_with_exact_named_debt(self):
        result, diagnostic = self.check()
        self.assertIsNotNone(result, diagnostic)
        self.assertEqual(result["mirror"], 406)
        # expectation corrected: 404 -> 85 and 2 -> 321, because the link
        # no longer projects placement and lifecycle receipts. The checker
        # counts the leading writes of chained assignments as dynamic.
        # Derived from the rule; the old value had no TradingView reading.
        self.assertEqual(result["dynamic"], 85)
        # expectation corrected: 321 -> 319, because the cap rule accounts
        # for two constant fields that were counted as missing facts.
        self.assertEqual(result["debt"], 319)
        self.assertEqual(result["rule_constants"], 2)

    def test_arbitrary_field_cannot_be_folded_to_zero(self):
        result, diagnostic = self.check(((
            "src/source/pine_adapter.cpp",
            CREATED_BAR, BIRTH + "\n    out->created_bar = 0U;"),))
        self.assertIsNone(result)
        self.assertIn("created_bar", diagnostic)

    def test_named_constant_fold_is_rejected(self):
        result, diagnostic = self.check(((
            "src/source/pine_adapter.cpp",
            "constexpr double kNaN = std::numeric_limits<double>::quiet_NaN();",
            "constexpr double kNaN = std::numeric_limits<double>::quiet_NaN();\n"
            "constexpr std::uint32_t kZero = 0U;"),
            ("src/source/pine_adapter.cpp",
             CREATED_BAR, BIRTH + "\n    out->created_bar = kZero;"),))
        self.assertIsNone(result)
        self.assertIn("created_bar", diagnostic)

    def test_dead_branch_does_not_count_as_a_projection(self):
        result, diagnostic = self.check(((
            "src/source/pine_adapter.cpp",
            CREATED_BAR, BIRTH + "\n    if (false) { out->created_bar = out->birth_bar; }"),))
        self.assertIsNone(result)
        self.assertIn("created_bar", diagnostic)

    def test_memset_only_debt_cannot_grow(self):
        # The zero fill already supplies created_seq. Leave it unlisted.
        result, diagnostic = self.check(((
            "scripts/pending_intent_constant_debt.txt",
            "\ncreated_seq\n", "\n"),))
        self.assertIsNone(result)
        self.assertIn("created_seq", diagnostic)

    def test_stale_debt_row_is_rejected_after_live_projection_lands(self):
        # Give the listed field a live write without removing its record.
        result, diagnostic = self.check(((
            "src/source/pine_adapter.cpp",
            "out->is_long = row.buy;",
            "out->is_long = row.buy;\n    out->legs_last_bind_owner = row.buy;"),))
        self.assertIsNone(result)
        self.assertIn("legs_last_bind_owner", diagnostic)

    def test_rule_constant_rejects_a_live_projection(self):
        result, diagnostic = self.check(((
            "src/source/pine_adapter.cpp",
            "out->is_long = row.buy;",
            "out->is_long = row.buy;\n    out->sbmt_kept_over_cap = row.buy;"),))
        self.assertIsNone(result)
        self.assertIn("live_rule_constants=['sbmt_kept_over_cap']", diagnostic)

    def test_nonexistent_schema_provenance_is_rejected(self):
        position_side = (
            '"member": "created_position_side",\n'
            '      "cpp_type": "PositionSide",\n'
            '      "kind": "derived",\n'
            '      "source": "source::PendingIntentView::')
        result, diagnostic = self.check(((
            "scripts/pending_intent_view.json",
            position_side + "copy_v1",
            position_side + "NonexistentProjectionFact"),))
        self.assertIsNone(result)
        self.assertIn("NonexistentProjectionFact", diagnostic)


if __name__ == "__main__":
    unittest.main()
