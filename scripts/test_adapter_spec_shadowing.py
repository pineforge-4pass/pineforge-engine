#!/usr/bin/env python3
"""Mutation self-test for check_adapter_spec_shadowing.py: the check must fail
on the shapes it exists to catch and pass on the repository's adapter."""
from __future__ import annotations

import unittest

from check_adapter_spec_shadowing import ADAPTER, ShapeError, check

PROJECT_ANCHOR = "    spec.report_policy = NativeReportPolicy::KernelRecordedAtHostMarks;\n"
PROJECT = "NativeRunSpec PineExecutionAdapter::project() const {\n" + PROJECT_ANCHOR + "}\n"
UNITS_HOOK = ("std::optional<double> PineExecutionAdapter::resolve_margin_call_units"
              "(const NativeMarginCallView& view) const {\nBODY\n}\n")


class SpecShadowing(unittest.TestCase):
    def setUp(self):
        self.text = ADAPTER.read_text()
        self.assertEqual(self.text.count(PROJECT_ANCHOR), 1, "project() anchor drifted")

    def test_repository_adapter_is_clean(self):
        self.assertEqual(check(self.text), [])

    def test_declaring_a_shadowed_sizing_knob_fails(self):
        for line in ("    margin.sizing = NativeLiquidationSizing::ShortfallMultiple;\n",
                     "    margin.margin_call_multiple = 4.0;\n",
                     "    margin.liquidation_min_units = 1.0;\n"):
            mutated = PROJECT.replace(PROJECT_ANCHOR, PROJECT_ANCHOR + line)
            mutated += UNITS_HOOK.replace("BODY", "return view.position.signed_units;")
            findings = check(mutated)
            self.assertEqual(len(findings), 1, line)
            self.assertIn("resolve_margin_call_units() always answers", findings[0])

    def test_a_yielding_hook_makes_the_knob_live(self):
        # The same declaration is legitimate once the hook can return nullopt.
        declared = PROJECT.replace(PROJECT_ANCHOR, PROJECT_ANCHOR
                                     + "    margin.margin_call_multiple = 4.0;\n")
        yielding = declared + UNITS_HOOK.replace(
            "BODY", "if (view.mark < 0.0) return std::nullopt;\nreturn view.position.signed_units;")
        self.assertEqual(check(yielding), [])

    def test_a_comment_is_not_an_assignment(self):
        commented = self.text.replace(PROJECT_ANCHOR, PROJECT_ANCHOR
                                      + "    // spec.report_open_position_at_end = true;\n")
        self.assertEqual(check(commented), [])

    def test_gated_report_field_under_the_wrong_policy_fails(self):
        mutated = self.text.replace(PROJECT_ANCHOR, PROJECT_ANCHOR
                                    + "    spec.report_open_position_at_end = true;\n")
        findings = check(mutated)
        self.assertEqual(len(findings), 1)
        self.assertIn("report_open_position_at_end", findings[0])

    def test_missing_project_is_a_shape_error(self):
        with self.assertRaises(ShapeError):
            check(self.text.replace("PineExecutionAdapter::project(", "PineExecutionAdapter::projected("))


if __name__ == "__main__":
    unittest.main()
