#!/usr/bin/env python3
"""Focused runner proof for the optional auxiliary request.security feed."""

from __future__ import annotations

import tempfile
import unittest
from pathlib import Path
from unittest import mock

import run_strategy as rs

from run_strategy import (
    Strategy,
    build_fingerprint,
    build_runtime_provenance,
    inputs_run_kwargs,
)


def _write_bars(path: Path, closes: list[float],
                step_ms: int = 60_000) -> None:
    rows = ["timestamp,open,high,low,close,volume"]
    for index, close in enumerate(closes):
        timestamp = 1_704_205_800_000 + index * step_ms
        rows.append(
            f"{timestamp},{close},{close + 1},{close - 1},{close},10")
    path.write_text("\n".join(rows) + "\n", encoding="utf-8")


class _FakeLibrary:
    def __init__(self, *, aux_result: int | None = 0,
                 finer_result: int = 0) -> None:
        self.events = []
        self.aux_result = aux_result
        self.finer_result = finer_result

    def strategy_create(self, _params):
        self.events.append(("create",))
        return 7

    def run_backtest_full(self, _state, bars, count, *_rest):
        self.events.append((
            "run", count,
            [float(bars[index].close) for index in range(count)],
        ))

    def strategy_get_last_error(self, _state):
        if self.finer_result != 0:
            return b"rejected second auxiliary feed"
        return (b"rejected auxiliary feed"
                if self.aux_result not in (None, 0) else b"")

    def report_free(self, _report):
        pass

    def strategy_free(self, _state):
        pass

    def strategy_set_aux_security_feed(self, _state, bars, count, input_tf):
        if self.aux_result is None:
            raise AssertionError("setter must not be called")
        self.events.append((
            "aux", count, input_tf.decode(),
            [float(bars[index].close) for index in range(count)],
        ))
        return self.aux_result

    def strategy_set_aux_security_finer_feed(self, _state, bars, count,
                                             input_tf):
        self.events.append((
            "finer", count, input_tf.decode(),
            [float(bars[index].close) for index in range(count)],
        ))
        return self.finer_result


class _LendingLibrary(_FakeLibrary):
    """A library that can read the first feed where the caller holds it."""

    def strategy_set_aux_security_feed(self, *_args):
        raise AssertionError("the bars must be lent, not copied")

    def strategy_set_aux_security_feed_borrowed_v1(self, state, bars, count,
                                                   input_tf):
        return super().strategy_set_aux_security_feed(state, bars, count, input_tf)


class _FeatureAbsentLibrary(_FakeLibrary):
    strategy_set_aux_security_feed = None

    def __getattribute__(self, name):
        if name == "strategy_set_aux_security_feed":
            raise AttributeError(name)
        return super().__getattribute__(name)


class _FinerFeatureAbsentLibrary(_FakeLibrary):
    """A library built before the second auxiliary feed existed."""
    strategy_set_aux_security_finer_feed = None

    def __getattribute__(self, name):
        if name == "strategy_set_aux_security_finer_feed":
            raise AttributeError(name)
        return super().__getattribute__(name)


def _strategy(fake) -> Strategy:
    strategy = Strategy.__new__(Strategy)
    strategy.lib = fake
    return strategy


class AuxSecurityRunnerTests(unittest.TestCase):
    def test_metadata_pair_resolves_relative_export(self) -> None:
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            chart = root / "chart.csv"
            aux = root / "aux.csv"
            _write_bars(chart, [100.0])
            _write_bars(aux, [10.0])
            _, kwargs = inputs_run_kwargs({
                "aux_security_ohlcv_csv": "aux.csv",
                "aux_security_input_tf": "1",
            }, root, chart)
            self.assertEqual(kwargs["aux_security_ohlcv_csv"], aux.resolve())
            self.assertEqual(kwargs["aux_security_input_tf"], "1")
            self.assertEqual(
                len(kwargs["aux_security_source_file_sha256"]), 64)

            _, legacy = inputs_run_kwargs({}, root, chart)
            self.assertNotIn("aux_security_ohlcv_csv", legacy)
            self.assertNotIn("aux_security_input_tf", legacy)

    def test_aux_path_timeframe_and_content_mutate_runtime_provenance(self) -> None:
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            chart = root / "chart.csv"
            aux_a = root / "aux-a.csv"
            aux_b = root / "aux-b.csv"
            _write_bars(chart, [100.0])
            _write_bars(aux_a, [10.0, 11.0])
            _write_bars(aux_b, [10.0, 11.0])

            _, kwargs_a = inputs_run_kwargs({
                "aux_security_ohlcv_csv": "aux-a.csv",
                "aux_security_input_tf": "1",
            }, root, chart)
            _, kwargs_path = inputs_run_kwargs({
                "aux_security_ohlcv_csv": "aux-b.csv",
                "aux_security_input_tf": "1",
            }, root, chart)
            _, kwargs_tf = inputs_run_kwargs({
                "aux_security_ohlcv_csv": "aux-a.csv",
                "aux_security_input_tf": "5",
            }, root, chart)
            provenance_a = build_runtime_provenance(kwargs_a, None)
            digest_a = build_fingerprint({"runtime": provenance_a})["digest"]
            self.assertNotEqual(
                provenance_a, build_runtime_provenance(kwargs_path, None))
            self.assertNotEqual(
                provenance_a, build_runtime_provenance(kwargs_tf, None))
            self.assertNotEqual(
                digest_a,
                build_fingerprint({
                    "runtime": build_runtime_provenance(kwargs_path, None),
                })["digest"])
            self.assertNotEqual(
                digest_a,
                build_fingerprint({
                    "runtime": build_runtime_provenance(kwargs_tf, None),
                })["digest"])

            _write_bars(aux_a, [10.0, 12.0])
            _, kwargs_content = inputs_run_kwargs({
                "aux_security_ohlcv_csv": "aux-a.csv",
                "aux_security_input_tf": "1",
            }, root, chart)
            self.assertNotEqual(
                provenance_a, build_runtime_provenance(kwargs_content, None))
            self.assertNotEqual(
                digest_a,
                build_fingerprint({
                    "runtime": build_runtime_provenance(
                        kwargs_content, None),
                })["digest"])

    def test_runner_loads_aux_bars_and_installs_them_before_chart_run(self) -> None:
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            chart = root / "chart.csv"
            aux = root / "aux.csv"
            _write_bars(chart, [100.0, 200.0])
            _write_bars(aux, [10.0, 11.0, 12.0])

            for fake in (_FakeLibrary(), _LendingLibrary()):
                with self.subTest(library=type(fake).__name__):
                    report = _strategy(fake).run(
                        chart, input_tf="1D", script_tf="1D",
                        aux_security_ohlcv_csv=aux,
                        aux_security_input_tf="1")

                    self.assertEqual(fake.events[1],
                                     ("aux", 3, "1", [10.0, 11.0, 12.0]))
                    self.assertEqual(fake.events[2],
                                     ("run", 2, [100.0, 200.0]))
                    self.assertEqual(report["aux_security_input_tf"], "1")
                    self.assertEqual(report["aux_security_ohlcv_csv"],
                                     str(aux.resolve()))
                    self.assertEqual(
                        len(report["aux_security_source_file_sha256"]), 64)
                    self.assertEqual(
                        len(report["aux_security_source_feed_sha256"]), 64)

    def test_requested_aux_feed_requires_export_and_runtime_symbol(self) -> None:
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            chart = root / "chart.csv"
            aux = root / "aux.csv"
            _write_bars(chart, [100.0])
            _write_bars(aux, [10.0])

            with self.assertRaisesRegex(RuntimeError, "lacks auxiliary"):
                _strategy(_FeatureAbsentLibrary()).run(
                    chart, aux_security_ohlcv_csv=aux,
                    aux_security_input_tf="1")

            with self.assertRaisesRegex(RuntimeError,
                                        "rejected auxiliary feed"):
                _strategy(_FakeLibrary(aux_result=-1)).run(
                    chart, aux_security_ohlcv_csv=aux,
                    aux_security_input_tf="1")

            with self.assertRaisesRegex(FileNotFoundError,
                                        "export not found"):
                inputs_run_kwargs({
                    "aux_security_ohlcv_csv": "missing.csv",
                    "aux_security_input_tf": "1",
                }, root, chart)


    def test_hash_then_replace_adversary_cannot_change_loaded_snapshot(self) -> None:
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            chart = root / "chart.csv"
            aux = root / "aux.csv"
            _write_bars(chart, [100.0])
            _write_bars(aux, [10.0])
            real_hash = rs._sha256_file

            def hash_then_replace(path):
                digest = real_hash(path)
                _write_bars(Path(path), [99.0])
                return digest

            # Reproduce the old vulnerability: replacement occurs immediately
            # after the attested raw hash is returned. The run's one-read byte
            # snapshot sees 99 and must reject the stale hash for 10.
            with mock.patch.object(
                    rs, "_sha256_file", side_effect=hash_then_replace):
                _, resolved = inputs_run_kwargs({
                    "aux_security_ohlcv_csv": "aux.csv",
                    "aux_security_input_tf": "1",
                }, root, chart)
            with self.assertRaisesRegex(RuntimeError,
                                        "changed after metadata resolution"):
                _strategy(_FakeLibrary()).run(chart, **resolved)

    def test_feature_absent_without_aux_request_keeps_legacy_run(self) -> None:
        with tempfile.TemporaryDirectory() as tmp:
            chart = Path(tmp) / "chart.csv"
            _write_bars(chart, [100.0])
            fake = _FeatureAbsentLibrary()
            _strategy(fake).run(chart)
            self.assertEqual(fake.events,
                             [("create",), ("run", 1, [100.0])])


_FIRST_PAIR = {
    "aux_security_ohlcv_csv": "aux.csv",
    "aux_security_input_tf": "1",
}
_SECOND_PAIR = {
    "aux_security_finer_ohlcv_csv": "finer.csv",
    "aux_security_finer_input_tf": "5S",
}


class SecondAuxSecurityRunnerTests(unittest.TestCase):
    """The keys of the second, finer auxiliary feed (#1339): a one-minute
    first feed and a five-second second feed of the same symbol."""

    def setUp(self) -> None:
        tmp = tempfile.TemporaryDirectory()
        self.addCleanup(tmp.cleanup)
        self.root = Path(tmp.name)
        self.chart = self.root / "chart.csv"
        self.aux = self.root / "aux.csv"
        self.finer = self.root / "finer.csv"
        _write_bars(self.chart, [100.0, 200.0])
        _write_bars(self.aux, [10.0, 11.0, 12.0])
        _write_bars(self.finer, [1.0, 2.0], step_ms=5_000)

    def _both(self) -> dict:
        return dict(aux_security_ohlcv_csv=self.aux,
                    aux_security_input_tf="1",
                    aux_security_finer_ohlcv_csv=self.finer,
                    aux_security_finer_input_tf="5S")

    def test_second_pair_resolves_beside_the_first(self) -> None:
        _, kwargs = inputs_run_kwargs(
            {**_FIRST_PAIR, **_SECOND_PAIR}, self.root, self.chart)
        self.assertEqual(kwargs["aux_security_finer_ohlcv_csv"],
                         self.finer.resolve())
        self.assertEqual(kwargs["aux_security_finer_input_tf"], "5S")
        self.assertEqual(
            len(kwargs["aux_security_finer_source_file_sha256"]), 64)
        self.assertEqual(kwargs["aux_security_ohlcv_csv"], self.aux.resolve())
        self.assertEqual(kwargs["aux_security_input_tf"], "1")

        _, first_only = inputs_run_kwargs(
            dict(_FIRST_PAIR), self.root, self.chart)
        self.assertEqual(
            [key for key in first_only
             if key.startswith("aux_security_finer_")], [])

    def test_second_pair_is_set_together_and_only_beside_the_first(self) -> None:
        for name in _SECOND_PAIR:
            half = {name: _SECOND_PAIR[name]}
            with self.subTest(only=name):
                with self.assertRaisesRegex(
                        ValueError,
                        "aux_security_finer_input_tf must be set together"):
                    inputs_run_kwargs(
                        {**_FIRST_PAIR, **half}, self.root, self.chart)
        with self.assertRaisesRegex(ValueError,
                                    "needs aux_security_ohlcv_csv"):
            inputs_run_kwargs(dict(_SECOND_PAIR), self.root, self.chart)
        with self.assertRaisesRegex(
                FileNotFoundError,
                "second auxiliary request.security OHLCV export not found"):
            inputs_run_kwargs({
                **_FIRST_PAIR,
                "aux_security_finer_ohlcv_csv": "missing.csv",
                "aux_security_finer_input_tf": "5S",
            }, self.root, self.chart)

        with self.assertRaisesRegex(
                ValueError,
                "aux_security_finer_input_tf must be set together"):
            _strategy(_FakeLibrary()).run(
                self.chart, aux_security_ohlcv_csv=self.aux,
                aux_security_input_tf="1",
                aux_security_finer_ohlcv_csv=self.finer)
        with self.assertRaisesRegex(ValueError,
                                    "needs aux_security_ohlcv_csv"):
            _strategy(_FakeLibrary()).run(
                self.chart, aux_security_finer_ohlcv_csv=self.finer,
                aux_security_finer_input_tf="5S")

    def test_runner_installs_second_feed_after_the_first_and_reports_it(self) -> None:
        fake = _FakeLibrary()

        report = _strategy(fake).run(
            self.chart, input_tf="1D", script_tf="1D", **self._both())

        self.assertEqual(fake.events[1],
                         ("aux", 3, "1", [10.0, 11.0, 12.0]))
        self.assertEqual(fake.events[2], ("finer", 2, "5S", [1.0, 2.0]))
        self.assertEqual(fake.events[3], ("run", 2, [100.0, 200.0]))
        self.assertEqual(report["aux_security_finer_input_tf"], "5S")
        self.assertEqual(report["aux_security_finer_ohlcv_csv"],
                         str(self.finer.resolve()))
        self.assertEqual(
            len(report["aux_security_finer_source_file_sha256"]), 64)
        self.assertEqual(
            len(report["aux_security_finer_source_feed_sha256"]), 64)
        self.assertEqual(report["aux_security_input_tf"], "1")
        self.assertEqual(report["aux_security_ohlcv_csv"],
                         str(self.aux.resolve()))
        self.assertNotEqual(
            report["aux_security_finer_source_file_sha256"],
            report["aux_security_source_file_sha256"])

    def test_second_feed_needs_its_runtime_symbol_only_when_requested(self) -> None:
        with self.assertRaisesRegex(RuntimeError, "lacks second auxiliary"):
            _strategy(_FinerFeatureAbsentLibrary()).run(
                self.chart, **self._both())

        legacy = _FinerFeatureAbsentLibrary()
        report = _strategy(legacy).run(
            self.chart, input_tf="1D", script_tf="1D",
            aux_security_ohlcv_csv=self.aux, aux_security_input_tf="1")
        self.assertEqual([event[0] for event in legacy.events],
                         ["create", "aux", "run"])
        self.assertEqual(
            [key for key in report if key.startswith("aux_security_finer_")],
            [])

    def test_engine_refusal_of_the_second_feed_is_reported(self) -> None:
        fake = _FakeLibrary(finer_result=-1)
        with self.assertRaisesRegex(
                RuntimeError,
                "engine rejected second auxiliary request.security feed: "
                "rejected second auxiliary feed"):
            _strategy(fake).run(self.chart, **self._both())
        self.assertEqual([event[0] for event in fake.events],
                         ["create", "aux", "finer"])

    def test_second_feed_enters_runtime_provenance_and_fingerprint(self) -> None:
        _write_bars(self.root / "finer-b.csv", [1.0, 3.0], step_ms=5_000)

        def provenance(**second) -> dict:
            _, kwargs = inputs_run_kwargs(
                {**_FIRST_PAIR, **second}, self.root, self.chart)
            return build_runtime_provenance(kwargs, None)

        without = provenance()
        self.assertNotIn("aux_security_finer_feed", without)
        with_second = provenance(**_SECOND_PAIR)
        entry = with_second["aux_security_finer_feed"]
        self.assertEqual(entry["input_tf"], "5S")
        self.assertEqual(entry["source_path"], str(self.finer.resolve()))
        self.assertEqual(len(entry["source_file_sha256"]), 64)
        self.assertEqual(with_second["aux_security_feed"],
                         without["aux_security_feed"])
        digests = {
            build_fingerprint({"runtime": item})["digest"]
            for item in (
                without,
                with_second,
                provenance(aux_security_finer_ohlcv_csv="finer-b.csv",
                           aux_security_finer_input_tf="5S"),
                provenance(aux_security_finer_ohlcv_csv="finer.csv",
                           aux_security_finer_input_tf="10S"),
            )
        }
        self.assertEqual(len(digests), 4)

    def test_second_file_replaced_after_hashing_is_refused(self) -> None:
        real_hash = rs._sha256_file

        def hash_then_replace(path):
            digest = real_hash(path)
            if Path(path).name == "finer.csv":
                _write_bars(Path(path), [99.0], step_ms=5_000)
            return digest

        with mock.patch.object(
                rs, "_sha256_file", side_effect=hash_then_replace):
            _, resolved = inputs_run_kwargs(
                {**_FIRST_PAIR, **_SECOND_PAIR}, self.root, self.chart)
        with self.assertRaisesRegex(
                RuntimeError,
                "second auxiliary request.security OHLCV export changed "
                "after metadata resolution"):
            _strategy(_FakeLibrary()).run(self.chart, **resolved)

    def test_second_pair_is_metadata_not_a_script_input(self) -> None:
        params = {**_FIRST_PAIR, **_SECOND_PAIR, "length": 3}
        self.assertEqual(
            rs.corpus_input_values(params, declared_input_names=("length",)),
            {"length": "3"})


class CorpusFeedMetadataTests(unittest.TestCase):
    def test_ohlcv_end_ms_is_corpus_metadata(self) -> None:
        self.assertTrue(rs._is_corpus_metadata_key("ohlcv_end_ms"))

    def test_undeclared_feed_bounds_stay_out_of_script_inputs(self) -> None:
        params = {"ohlcv_end_ms": 1777578300000, "ohlcv_start_ms": 1, "input_tf": "5"}
        self.assertEqual(rs.corpus_input_values(params, declared_input_names=()), {})


if __name__ == "__main__":
    unittest.main()
