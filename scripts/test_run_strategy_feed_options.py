"""Compatibility checks for parity feed and lot selection."""

import json
import os
import unittest
from pathlib import Path
from unittest.mock import patch

import run_strategy as runner


class FeedTests(unittest.TestCase):
    def test_sampler_prefix_suppresses_implicit_minutes(self):
        feed = runner._corpus_parity_magnifier_feed(
            runner.DERIVED_15M, {"magnifier_note": "annotation"},
            {"PINEFORGE_CORPUS_PARITY": "1"})
        self.assertEqual(feed, "")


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

    def minimum(self, path, **strings):
        kwargs = {"syminfo_metadata": None, "syminfo_strings": strings}
        with patch.dict(os.environ, self.environment()):
            runner._declare_corpus_mincontract(path, kwargs)
        return (kwargs["syminfo_metadata"] or {}).get("mincontract")

    def test_bare_ticker_does_not_inherit_a_catalog_minimum(self):
        self.assertIsNone(self.minimum(self.chart, ticker="UNIT"))
        self.assertIsNone(self.minimum(self.chart, ticker="OTHER"))

    def test_arbitrary_chart_has_no_inferred_instrument(self):
        self.assertIsNone(self.minimum(self.chart))

    def test_empty_catalog_keeps_the_source_minimum(self):
        self.catalog = {}
        self.assertEqual(self.minimum(runner._derive_corpus_feeds.SOURCE_1M.resolve()), 0.0001)

    def test_catalog_cannot_reassign_the_chart_instrument(self):
        self.catalog["feeds"][str(self.chart)]["tickerid"] = "EX:OTHER"
        self.assertIsNone(self.minimum(self.chart))

    def test_unknown_qualified_symbol_has_no_implicit_minimum(self):
        self.assertIsNone(self.minimum(self.chart, tickerid="EX:OTHER"))

    def test_arbitrary_chart_cannot_inherit_catalog_minutes(self):
        source = runner._corpus_parity_magnifier_feed(self.chart, {}, self.environment())
        self.assertEqual(source, "")

    def test_unlisted_full_chart_keeps_the_committed_minutes(self):
        source = runner._corpus_parity_magnifier_feed(runner.DERIVED_15M, {}, self.environment())
        self.assertEqual(source, str(runner._derive_corpus_feeds.SOURCE_1M))

    def test_window_keeps_the_committed_minute_source(self):
        window = runner.DERIVED_15M_WINDOW.resolve()
        self.catalog["feeds"][str(window)] = {"minutes": "window-minutes.csv"}
        source = runner._corpus_parity_magnifier_feed(window, {}, self.environment())
        self.assertEqual(source, str(runner._derive_corpus_feeds.SOURCE_1M))

    def test_empty_catalog_keeps_the_default_chart_minimum(self):
        self.catalog = {}
        self.assertEqual(self.minimum(runner.DERIVED_15M.resolve()), 0.0001)


if __name__ == "__main__":
    unittest.main()
