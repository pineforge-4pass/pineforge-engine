"""Compatibility checks for parity feed and lot selection."""

import json
import tempfile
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


class ChartDataFileTests(unittest.TestCase):
    """TradingView's own file ("Download chart data") is read like the same rows in our form."""

    SECONDS = [1704205800 + 900 * row for row in range(4)]
    PRICES = ["100.5,101.25,99.75,100", "100,100,98,98.5", "98.5,99,98.5,99", "99,103,99,102.75"]
    VOLUMES = ["10", "0", "", "12.5"]

    def setUp(self):
        folder = tempfile.TemporaryDirectory()
        self.addCleanup(folder.cleanup)
        self.folder = Path(folder.name)

    def written(self, name, header, cells):
        path = self.folder / name
        path.write_text("\n".join([header, *cells]) + "\n", encoding="utf-8")
        return path

    def ours(self, volumes):
        return self.written("ours.csv", "timestamp,open,high,low,close,volume", [
            f"{at}000,{prices},{volume}"
            for at, prices, volume in zip(self.SECONDS, self.PRICES, volumes, strict=True)])

    def forms(self):
        """Each kind of its files with the volumes that it holds."""
        rows = list(zip(self.SECONDS, self.PRICES, self.VOLUMES, strict=True))
        yield "seconds", self.VOLUMES, "time,open,high,low,close,Volume", [
            f"{at},{prices},{volume}" for at, prices, volume in rows]
        yield "dates behind a byte order mark", self.VOLUMES, "\ufefftime,open,high,low,close,Volume", [
            f"2024-01-02T09:{30 + 15 * row:02d}:00-05:00,{prices},{volume}" if row < 2 else
            f"2024-01-02T10:{15 * (row - 2):02d}:00-05:00,{prices},{volume}"
            for row, (_, prices, volume) in enumerate(rows)]
        yield "no volume on the chart", [""] * 4, "time,open,high,low,close", [
            f"{at},{prices}" for at, prices, _ in rows]
        yield "plots named like prices", self.VOLUMES, "time,open,high,low,close,Close,OPEN,Volume", [
            f"{at},{prices},1,2,{volume}" for at, prices, volume in rows]
        yield "capitals and quotes", self.VOLUMES, 'time,"Open",High,LOW,Close,"VOLUME"', [
            f'"{at}",{prices},"{volume}"' for at, prices, volume in rows]

    def read(self, path):
        """What each reader of a price file makes of this one."""
        first, last = self.SECONDS[1] * 1000, self.SECONDS[2] * 1000
        stamps = [at * 1000 for at in self.SECONDS]
        bars, count, digest = runner._load_bars(path)
        inside, held, whole = runner._load_bars(path, ohlcv_start_ms=first, ohlcv_end_ms=last)
        cut = runner._trim_ohlcv_csv(path, first, last)
        self.addCleanup(cut.unlink)
        copied, rows, _ = runner._load_bars(cut)
        beside, others, *_ = runner._load_aux_bars_snapshot(path)
        return {
            "bars": (bytes(bars), count, digest), "bounded": (bytes(inside), held, whole),
            "cut": (bytes(copied), rows), "beside the chart": (bytes(beside), others),
            "times": runner._feed_timestamps(path, ohlcv_start_ms=first),
            "ends": runner._load_window_ms(path), "interval": runner._infer_bar_interval_ms(path),
            "covered": runner._magnifier_coverage(path, stamps, stamps[-1]),
        }

    def test_every_reader_takes_the_file_as_it_is(self):
        for name, volumes, header, cells in self.forms():
            with self.subTest(form=name):
                wanted = self.read(self.ours(volumes))
                self.assertEqual(wanted["bars"][1], 4)
                self.assertEqual(self.read(self.written("chart data.csv", header, cells)), wanted)

    def test_a_time_that_says_no_moment_is_named_by_its_line(self):
        path = self.written("days.csv", "time,open,high,low,close", [
            f"{day},{prices}" for day, prices in zip(("2024-01-02", "2024-01-03"), self.PRICES)])
        with self.assertRaisesRegex(ValueError, "days.csv line 2: time is a date without a time"):
            runner._load_bars(path)

    def test_an_open_quotation_mark_is_named_by_its_line_in_the_file(self):
        rows = [f"{at},{prices},seen" for at, prices in zip(self.SECONDS, self.PRICES, strict=True)]
        rows[1] = rows[1].replace("seen", '"never closed')
        path = self.written("notes.csv", "time,open,high,low,close,Note", ["", *rows])  # a blank line above
        for read in (runner._load_bars, runner._feed_timestamps, runner._load_window_ms):
            with self.subTest(reader=read.__name__), self.assertRaisesRegex(
                    ValueError, "notes.csv line 4, column .*: a quotation mark is opened here and never closed"):
                read(path)


if __name__ == "__main__":
    unittest.main()
