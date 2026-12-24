#!/usr/bin/env python3
"""The runner fingerprints the settings of the strategy it ran."""

from __future__ import annotations

import contextlib
import io
import json
import sys
import tempfile
import unittest
from pathlib import Path
from unittest import mock

import run_strategy


# The record takes the digest of this file and no setting from its text.
_CPP = """\
GeneratedStrategy() {
    pineforge::source::PineStrategyConfig cfg{};
    cfg.initial_capital = 43210.0;
    cfg.default_qty_type = static_cast<int>(QtyType::CASH);
    cfg.default_qty_value = 27.5;
    cfg.pyramiding = 3;
    cfg.commission_type = static_cast<int>(CommissionType::CASH_PER_ORDER);
    cfg.commission_value = 0.25;
    cfg.slippage = 2;
    cfg.process_orders_on_close = true;
    cfg.close_entries_rule_any = true;
    configure_pine_strategy(cfg);
}
void init() { get_input_int("Length", 20); }
"""


def _setting(name, kind, value, *options):
    return {
        "name": name, "type": kind, "kind": kind,
        "default": value, "effective_value": value, "supported": True,
        "options": options, "option_values": [],
        "min": 0 if kind in ("float", "int") else None, "max": None, "step": None,
    }


class _FakeLibrary:
    def __init__(self, *, receipt=True, omitted=None, inputs=()):
        self.omitted = omitted
        self.inputs = inputs
        self.strategy_set_input = mock.Mock()
        self.strategy_settings_api_version = mock.Mock(return_value=1)
        if receipt:
            self.strategy_get_effective_settings = mock.Mock(side_effect=self._read)

    def strategy_create(self, _params):
        return {}

    def strategy_set_override(self, state, name, value):
        state[name.decode()] = value.decode()

    def _read(self, state, buffer, capacity, required, error, error_capacity):
        rows = [
            _setting("initial_capital", "float", "43210"),
            _setting("commission_value", "float", "0.25"),
            _setting("default_qty_value", "float", "27.5"),
            _setting("pyramiding", "int", "3"),
            _setting("slippage", "int", "2"),
            _setting("process_orders_on_close", "bool", "true"),
            _setting("calc_on_order_fills", "bool", "false"),
            _setting("close_entries_rule", "string", "ANY", "FIFO", "ANY"),
            _setting("default_qty_type", "string", "cash",
                     "fixed", "percent_of_equity", "cash"),
            _setting("commission_type", "string", "cash_per_order",
                     "percent", "cash_per_order", "cash_per_contract"),
        ]
        rows = [row for row in rows if row["name"] != self.omitted]
        for row in rows:
            if row["name"] in state:
                row["effective_value"] = state[row["name"]]
        data = json.dumps({"version": 1, "inputs": self.inputs, "overrides": rows}).encode()
        required._obj.value = len(data) + 1
        if capacity < len(data) + 1:
            return 4
        buffer.value = data
        return 0

    def run_backtest_full(self, _state, _bars, count, *_rest):
        report = _rest[-1]._obj
        report.input_bars_processed = report.script_bars_processed = count

    def report_free(self, _report):
        pass

    def strategy_free(self, state):
        state.clear()


class FingerprintSettingsTests(unittest.TestCase):
    def setUp(self):
        directory = tempfile.TemporaryDirectory()
        self.addCleanup(directory.cleanup)
        self.root = Path(directory.name).resolve()
        self.cpp = self.root / "generated.cpp"
        self.output = self.root / "fingerprint.json"
        self.feed = self.root / "bars.csv"
        self.feed.write_text("timestamp,open,high,low,close,volume\n"
                             "60000,10,11,9,10,1\n120000,10,12,9,11,2\n",
                             encoding="utf-8")

    def _fingerprint(self, lib):
        strategy = run_strategy.Strategy.__new__(run_strategy.Strategy)
        strategy.lib = lib
        argv = ["run_strategy.py", str(self.root), "--ohlcv", str(self.feed),
                "--no-trim-output", "--fingerprint-json", str(self.output)]
        with mock.patch.dict(run_strategy.os.environ, {}, clear=True), \
                mock.patch.object(run_strategy, "Strategy", return_value=strategy), \
                mock.patch.object(sys, "argv", argv), \
                contextlib.redirect_stdout(io.StringIO()):
            self.assertEqual(run_strategy.main(), 0)
        return json.loads(self.output.read_text(encoding="utf-8"))

    def test_inputs_are_those_that_the_library_tells(self):
        self.cpp.write_text(_CPP, encoding="utf-8")
        (self.root / "inputs.json").write_text(json.dumps({"Length": 5}), encoding="utf-8")
        lib = _FakeLibrary(inputs=[
            dict(_setting("Length", "int", "10"), effective_value="5"),
            _setting("Factor", "float", "2"), _setting("Armed", "bool", "true"),
            _setting("Text", "string", "14"),
            dict(_setting("Source", "string", "close"), kind="source")])
        told = self._fingerprint(lib)["provenance"]
        self.assertEqual(told["inputs"], {
            "Length": {"type": "int", "default": 10, "value": 5},
            "Factor": {"type": "float", "default": 2.0, "value": 2.0},
            "Armed": {"type": "bool", "default": True, "value": True},
            "Text": {"type": "string", "default": "14", "value": "14"},
            "Source": {"type": "source", "default": "close", "value": "close"},
        })

    def test_a_library_without_the_settings_interface_tells_no_setting(self):
        self.cpp.write_text(_CPP, encoding="utf-8")
        (self.root / "inputs.json").write_text(json.dumps({"Length": 5}), encoding="utf-8")
        lib = _FakeLibrary(receipt=False)
        del lib.strategy_settings_api_version
        told = self._fingerprint(lib)["provenance"]
        # docker/README.md, "Backtest fingerprint": null with the reason, and what the run gave.
        untold = {"status": "unresolved", "reason": "foreign_unverified_source", "raw_default": None}
        self.assertEqual(told["inputs"], {"Length": {
            "type": "unknown", "default": None, "value": None, "resolution": untold}})
        self.assertEqual(told["strategy"], dict.fromkeys(run_strategy.STRATEGY_SEED))
        self.assertEqual(told["strategy_resolution"],
                         dict.fromkeys(run_strategy.STRATEGY_SEED, untold))
        self.assertEqual(told["applied"], {"inputs": {"Length": "5"}, "overrides": {}})

    def test_missing_cpp_uses_receipt(self):
        strategy = self._fingerprint(_FakeLibrary())["provenance"]["strategy"]
        self.assertEqual(strategy, {
            "initial_capital": 43210.0, "process_orders_on_close": True,
            "default_qty_type": "cash", "default_qty_value": 27.5,
            "pyramiding": 3, "commission_type": "cash_per_order",
            "commission_value": 0.25, "slippage": 2, "close_entries_rule": "ANY",
        })

    def test_settings_that_the_library_should_tell_are_named_when_missing(self):
        self.cpp.write_text(_CPP, encoding="utf-8")
        for lib, name in ((_FakeLibrary(receipt=False), "initial_capital"),
                          (_FakeLibrary(omitted="slippage"), "slippage")):
            with self.subTest(name=name), \
                    self.assertRaisesRegex(RuntimeError, "fingerprint.*" + name):
                self._fingerprint(lib)
            self.assertFalse(self.output.exists())

    def test_current_config_keeps_digest(self):
        self.cpp.write_text(_CPP, encoding="utf-8")
        overrides = {"pyramiding": "5"}
        (self.root / "inputs.json").write_text(
            json.dumps({"strategy_overrides": overrides}), encoding="utf-8")
        lib = _FakeLibrary()
        expected = run_strategy.build_provenance(
            run_strategy.engine_version(lib), self.cpp, False, {}, overrides,
            run_strategy.build_runtime_provenance({}, None),
            source_feed_sha256=run_strategy._load_bars(self.feed)[2],
        )
        # The values of the receipt, and the override as the run spelled it.
        expected["strategy"] = {
            "initial_capital": 43210.0, "process_orders_on_close": True,
            "default_qty_type": "cash", "default_qty_value": 27.5,
            "pyramiding": "5", "commission_type": "cash_per_order",
            "commission_value": 0.25, "slippage": 2, "close_entries_rule": "ANY",
        }
        expected = run_strategy.build_fingerprint(expected)
        actual = self._fingerprint(lib)
        self.assertEqual(actual["digest"], expected["digest"])
        self.assertEqual(actual["provenance"], expected["provenance"])

    def test_account_rate_is_the_curve_the_engine_was_handed(self):
        # The run begins a minute after midnight on 1 January 1970. The pair's first
        # whole day is the 2nd, and its close counts from the end of that day on.
        (self.root / "rates.json").write_text(
            json.dumps({"1969-12-31": 1.1, "1970-01-01": 1.2, "1970-01-02": 1.3}), encoding="utf-8")
        (self.root / "inputs.json").write_text(json.dumps({"runtime_overrides": {
            "account_currency_fx_daily_close_json": "rates.json"}}), encoding="utf-8")
        lib = _FakeLibrary()
        lib.strategy_set_account_currency_fx_series = mock.Mock(return_value=0)
        curve = self._fingerprint(lib)["provenance"]["runtime"]["account_currency_fx_series"]
        self.assertEqual((curve["points"], curve["first_effective_ms"]), (1, 2 * 24 * 3_600_000))


if __name__ == "__main__":
    unittest.main()
