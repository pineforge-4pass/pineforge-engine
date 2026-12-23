"""Compatibility checks for parity feed and lot selection."""

import json
import unittest
from pathlib import Path

import run_strategy as runner


class ParityDefaultsTests(unittest.TestCase):
    """A proposed catalog in the environment must not change the run."""

    def setUp(self):
        self.chart = Path("other.csv").resolve()
        self.catalog = {
            "feeds": {str(self.chart): {"tickerid": "EX:UNIT", "minutes": "source.csv"}},
            "mincontracts": {"EX:UNIT": 0.125, "EX:OTHER": 0.25},
        }

    def environment(self):
        return {"PINEFORGE_CORPUS_PARITY": "1",
                "PINEFORGE_CORPUS_DEFAULTS": json.dumps(self.catalog)}

    def minimum(self, path, **overrides):
        _, kwargs = runner.inputs_run_kwargs(
            {"runtime_overrides": overrides}, path.parent, path, env=self.environment())
        return (kwargs["syminfo_metadata"] or {}).get("mincontract")

    def test_bare_ticker_does_not_inherit_a_catalog_minimum(self):
        self.assertIsNone(self.minimum(self.chart, ticker="UNIT"))
        self.assertIsNone(self.minimum(self.chart, ticker="OTHER"))

    def test_arbitrary_chart_has_no_inferred_instrument(self):
        self.assertIsNone(self.minimum(self.chart))

    def test_source_has_no_implicit_minimum(self):
        self.catalog = {}
        self.assertIsNone(self.minimum(runner._derive_corpus_feeds.SOURCE_1M.resolve()))

    def test_catalog_cannot_reassign_the_chart_instrument(self):
        self.catalog["feeds"][str(self.chart)]["tickerid"] = "EX:OTHER"
        self.assertIsNone(self.minimum(self.chart))

    def test_unknown_qualified_symbol_has_no_implicit_minimum(self):
        self.assertIsNone(self.minimum(self.chart, tickerid="EX:OTHER"))

    def test_no_chart_file_brings_finer_bars_by_itself(self):
        for chart in (self.chart, runner.DERIVED_15M, runner.DERIVED_15M_WINDOW):
            with self.subTest(chart=chart.name):
                plan = runner._declared_magnifier_plan(
                    {"script_tf": "15"}, chart, {}, self.environment())
                self.assertEqual((plan.status, plan.detail),
                                 ("declared-not-run",
                                  f"no magnifier feed ({runner.MAGNIFIER_FEED_ENV} unset)"))

    def test_default_chart_uses_only_a_declared_minimum(self):
        self.catalog = {}
        chart = runner.DERIVED_15M.resolve()
        self.assertIsNone(self.minimum(chart))
        self.assertEqual(self.minimum(chart, mincontract=0.375), 0.375)


if __name__ == "__main__":
    unittest.main()
