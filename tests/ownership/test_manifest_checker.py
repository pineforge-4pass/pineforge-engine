#!/usr/bin/env python3
"""EN-132 negative controls and an independent D4 reconstruction; no engine.

Run with Python 3.10+ (including -I). Mutations touch temporary copies only.
The positive tree check deliberately requires the integrated producers, rather
than accepting a recorded count or treating existing integration findings as a
successful check. The supervisor runs this suite on the completed tree.

Use --shard I/N (1-based) for a deterministic, structurally balanced partition
of loader-discovered ManifestCheckerTests, plus the cheap guards in every shard.
Without --shard, the usual unittest discovery and CLI selectors apply.
"""
from __future__ import annotations

import argparse
import ast
import copy
import ctypes
import importlib.util
import json
import math
import re
import shutil
import subprocess
import sys
import tempfile
import unittest
from datetime import datetime, timezone
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]
CHECKER = ROOT / "scripts/check_selected_window_ownership.py"
MANIFEST = ROOT / "tests/ownership/manifest.v1.json"
SPEC = importlib.util.spec_from_file_location("selected_window_ownership", CHECKER)
ownership = importlib.util.module_from_spec(SPEC)
sys.modules[SPEC.name] = ownership
SPEC.loader.exec_module(ownership)


def emitted_schema(root: Path) -> dict:
    """D4 route two: evaluate the actual Python builders, not checker helpers.

    Only ctypes classes, the record iterable and pure report functions are
    compiled from the AST. No imports, CLI, CDLL, native library or main block
    is executed. One trade and one mark make both array element schemas
    observable even on an empty normal report. A second evaluation with
    defined absences derives nullable columns from _num / _stats_dict instead
    of borrowing the manifest's flags.
    """
    tree = ast.parse((root / "docker/run_json.py").read_text(encoding="utf-8"))
    classes = {"TradeC", "TradeStatsC", "EquityStatsC", "MetricsC", "EquityPointC",
               "_JSONRecordArray"}
    functions = {"_num", "_extreme", "_stats_dict", "fmt_utc", "build_report_dict",
                 "_annualization_diagnostics", "_annualization_block"}
    assigned = {"EQUITY_REPORT_KEYS", "MIN_ANNUALIZATION_SPAN_MS"}
    selected = [ast.ImportFrom(module="__future__", names=[ast.alias(name="annotations")], level=0)]
    found = set()
    for node in tree.body:
        if isinstance(node, ast.ClassDef) and node.name in classes:
            selected.append(node)
            found.add(node.name)
        elif isinstance(node, ast.FunctionDef) and node.name in functions:
            selected.append(node)
            found.add(node.name)
        elif isinstance(node, ast.Assign):
            names = {t.id for t in node.targets if isinstance(t, ast.Name)} & assigned
            if names:
                selected.append(node)
                found |= names
    if found != classes | functions | assigned:
        raise AssertionError(f"independent D4 builder extraction is incomplete: {sorted(found)}")
    namespace = {"ctypes": ctypes, "math": math, "Path": Path,
                 "datetime": datetime, "timezone": timezone}
    module = ast.fix_missing_locations(ast.Module(body=selected, type_ignores=[]))
    exec(compile(module, str(root / "docker/run_json.py"), "exec"), namespace)

    # Independently compare the live ctypes members with the C POD closure.
    header = (root / "include/pineforge/pineforge.h").read_text(encoding="utf-8")
    header = re.sub(r"/\*.*?\*/|//[^\n]*", "", header, flags=re.DOTALL)
    for cls, pod in (("TradeC", "pf_trade"), ("TradeStatsC", "pf_trade_stats"),
                     ("EquityStatsC", "pf_equity_stats"), ("EquityPointC", "pf_equity_point")):
        body = re.search(r"typedef\s+struct\s+" + pod + r"_s\s*\{(.*?)\}\s*" + pod + r"_t", header, re.S)
        if body is None:
            raise AssertionError(f"missing C descriptor {pod}")
        fields = re.findall(r"\b(double|int|int32_t|int64_t)\s+(\w+)\s*;", body[1])
        types = {"double": ctypes.c_double, "int": ctypes.c_int,
                 "int32_t": ctypes.c_int32, "int64_t": ctypes.c_int64}
        actual = namespace[cls]._fields_
        if [(name, types[kind]) for kind, name in fields] != actual:
            raise AssertionError(f"independent ctypes/C descriptor divergence: {cls}")

    class Report:
        trades_len = 1
        net_profit = 2.0
        input_bars_processed = 1
        script_bars_processed = 1
        magnifier_sub_bars_total = 0
        magnifier_sample_ticks_total = 0
        bar_magnifier_enabled = 0
        equity_curve_len = 1

    report = Report()
    report.trades = (namespace["TradeC"] * 1)()
    report.equity_curve = (namespace["EquityPointC"] * 1)()
    report.metrics = namespace["MetricsC"]()
    for name, kind in namespace["TradeC"]._fields_:
        setattr(report.trades[0], name, 1.0 if kind is ctypes.c_double else 1)
    report.trades[0].open_at_end = 0  # only a closed trade gives a best and a worst one
    for name, kind in namespace["EquityPointC"]._fields_:
        setattr(report.equity_curve[0], name, 1.0 if kind is ctypes.c_double else 1)
    for block, kind in namespace["MetricsC"]._fields_:
        for name, ctype in kind._fields_:
            setattr(getattr(report.metrics, block), name, 1.0 if ctype is ctypes.c_double else 1)

    def build():
        out = namespace["build_report_dict"](
            report, Path("feed.csv"), 1, 1, 1, 0.0, {}, {}, {}, [1])
        # Snapshot the bounded iterables before changing the PODs for the
        # opposite-side and nullable evaluations. Retaining their factories
        # would make all three observations read the last mutated report.
        for key in ("trades", "equity_curve"):
            if isinstance(out[key], namespace["_JSONRecordArray"]):
                if len(out[key]) != 1:
                    raise AssertionError(f"independent D4 needs one observable element at {key}")
                out[key] = list(out[key])
        # D4's version leaf comes from the real selected-window wire version;
        # this is a reconstruction, not a claim that a digest is implemented.
        window = ast.parse((root / "docker/selected_window_report.py").read_text(encoding="utf-8"))
        versions = [ast.literal_eval(n.value) for n in window.body if isinstance(n, ast.Assign)
                    and any(isinstance(t, ast.Name) and t.id == "WIRE_VERSION" for t in n.targets)]
        if len(versions) != 1 or type(versions[0]) is not int:
            raise AssertionError("independent D4 version source is ambiguous")
        return {"version": versions[0], **{key: out[key] for key in
                ("summary", "metrics", "trades", "equity_curve")}}

    finite = build()
    report.trades[0].is_long = 0
    opposite = build()
    sides = sorted({finite["trades"][0]["side"], opposite["trades"][0]["side"]})
    for block, kind in namespace["MetricsC"]._fields_:
        for name, ctype in kind._fields_:
            if ctype is ctypes.c_double:
                setattr(getattr(report.metrics, block), name, float("nan"))
    report.equity_curve[0].equity = float("nan")
    report.equity_curve[0].open_profit = float("nan")
    # moved: an overflow carries on and prints absent
    report.net_profit = float("nan")
    for name, kind in namespace["TradeC"]._fields_:
        if kind is ctypes.c_double:
            setattr(report.trades[0], name, float("nan"))
    absent = build()
    leaves, containers = {}, {}

    def walk(value, undefined, path):
        if isinstance(value, dict):
            containers[path] = "object"
            for key, item in value.items():
                walk(item, undefined[key], key if path == "$" else f"{path}.{key}")
        elif isinstance(value, (list, namespace["_JSONRecordArray"])):
            containers[path] = "array"
            if len(value) != 1:
                raise AssertionError(f"independent D4 needs one observable element at {path}")
            walk(value[0], undefined[0], path + "[*]")
        else:
            kind = {int: "integer", float: "number", bool: "boolean", str: "string"}.get(type(value))
            if kind is None:
                raise AssertionError(f"independent D4 unknown scalar {path}: {type(value)}")
            leaves[path] = {"kind": kind, "null_allowed": undefined is None}

    walk(finite, absent, "$")
    leaves["trades[*].side"]["values"] = sides
    return {"leaves": leaves, "containers": containers, "version": finite["version"]}


def manifest_schema(doc: dict) -> dict:
    # Route one is an explicit contract list, not a call to either derivation.
    schema = doc["canonical_schema"]
    leaves = {row["path"]: {"kind": row["kind"], "null_allowed": row["null_allowed"]}
              for row in schema["leaves"]}
    for row in schema["leaves"]:
        if "values" in row:
            leaves[row["path"]]["values"] = row["values"]
    containers = {row["path"]: row["kind"] for row in schema["containers"]}
    if len(leaves) != len(schema["leaves"]) or len(containers) != len(schema["containers"]):
        raise AssertionError("D4 manifest contains duplicate paths")
    return {"leaves": leaves, "containers": containers, "version": schema["version"]}


class ManifestCheckerTests(unittest.TestCase):
    def setUp(self):
        self.temp = tempfile.TemporaryDirectory(prefix="pineforge-ownership-")
        self.addCleanup(self.temp.cleanup)
        self.root = Path(self.temp.name)
        self.doc = json.loads(MANIFEST.read_text(encoding="utf-8"))

    def run_checker(self, *, copied_tree=False):
        manifest = self.root / "manifest.json"
        manifest.write_text(json.dumps(self.doc, indent=2) + "\n", encoding="utf-8")
        return subprocess.run(
            [sys.executable, "-I", "-B", str(CHECKER), "--root",
             str(self.root if copied_tree else ROOT), "--manifest", str(manifest)],
            cwd=self.root, capture_output=True, text=True)

    def copy_tree(self):
        for directory in ("src", "include", "docker"):
            shutil.copytree(ROOT / directory, self.root / directory,
                            ignore=shutil.ignore_patterns("__pycache__", "*.pyc"))
        shutil.copytree(ROOT / "tests/ownership/probes", self.root / "tests/ownership/probes")

    def reject(self, check, detail, *, copied_tree=False):
        result = self.run_checker(copied_tree=copied_tree)
        self.assertNotEqual(result.returncode, 0, result.stdout + result.stderr)
        self.assertEqual(result.stderr, "", result.stderr)
        self.assertIn(f"ownership[{check}]: {detail}", result.stdout.splitlines(), result.stdout)

    def sink(self, name):
        return next(row for row in self.doc["sinks"] if row["id"] == name)

    def test_integrated_tree_is_green(self):
        result = self.run_checker()
        self.assertEqual(result.returncode, 0, result.stdout + result.stderr)
        self.assertEqual(result.stdout, "")
        self.assertEqual(result.stderr, "")

    def test_typed_failure_sink_requires_manifest_row(self):
        # Mutation: remove _Failure keyword discovery in python_producers.
        # The real raise then goes unreported when this row is absent.
        self.copy_tree()
        identifier = "report.docker/pineforge_sink_finalize.py._check_equity"
        source = (self.root / "docker/pineforge_sink_finalize.py").read_text(encoding="utf-8")
        self.assertIn('failure_code="report_result_invalid"', source)
        self.doc["sinks"] = [row for row in self.doc["sinks"] if row["id"] != identifier]
        self.reject("sink-set", "missing " + identifier, copied_tree=True)
        self.doc["sinks"].append({
            "id": identifier, "file": "docker/pineforge_sink_finalize.py",
            "anchor": "_check_equity", "producer": "report_result_invalid", "stage": None,
            "fields": [
                {"field": "equity_curve.equity", "reasons": ["nonfinite"]},
                {"field": "equity_curve.open_profit", "reasons": ["nonfinite"]},
            ],
        })
        result = self.run_checker(copied_tree=True)
        self.assertEqual(result.returncode, 0, result.stdout + result.stderr)
        self.assertEqual(result.stdout, "")
        self.assertEqual(result.stderr, "")

    def test_typed_failure_field_and_reason_drift_are_rejected(self):
        self.copy_tree()
        path = self.root / "docker/pineforge_sink_finalize.py"
        text = path.read_text(encoding="utf-8")
        for before, after, detail in (
                ('"equity_curve." + name', '"unowned_curve." + name',
                 "report_result_invalid: unknown field unowned_curve.equity"),
                ('"reason": "nonfinite"', '"reason": "unowned_reason"',
                 "report_result_invalid: unknown reason unowned_reason")):
            with self.subTest(after=after):
                self.assertEqual(text.count(before), 1)
                path.write_text(text.replace(before, after, 1), encoding="utf-8")
                self.reject("vocabulary", detail, copied_tree=True)

    def test_typed_failure_fields_follow_reader_descriptor(self):
        self.copy_tree()
        path = self.root / "docker/pf_sink.py"
        text = path.read_text(encoding="utf-8")
        column = '("equity", "f64?", "account_ccy")'
        self.assertEqual(text.count(column), 1)
        path.write_text(text.replace(column, '("unowned_equity", "f64?", "account_ccy")', 1),
                        encoding="utf-8")
        self.reject("vocabulary", "report_result_invalid: unknown field equity_curve.unowned_equity",
                    copied_tree=True)

    def test_typed_failure_unknown_syntax_fails_closed(self):
        self.copy_tree()
        path = self.root / "docker/pineforge_sink_finalize.py"
        text = path.read_text(encoding="utf-8")
        for before, after, detail in (
                ('failure_code="report_result_invalid"', 'failure_code=choose_code()',
                 "unresolved _Failure producer code"),
                ('failure_args={"field": field, "reason": "nonfinite"}',
                 'failure_args=choose_payload()', "unrecognized Python object producer"),
                ('failure_args={"field": field, "reason": "nonfinite"}',
                 'failure_args={"field": choose_field(), "reason": "nonfinite"}',
                 "unresolved Python producer argument"),
                ('zip(record.fields[1:], record.values[1:])',
                 'zip(record.fields[2:], record.values[2:])',
                 "unrecognized sink equity guard; update the independent reconstruction")):
            with self.subTest(after=after):
                self.assertEqual(text.count(before), 1)
                path.write_text(text.replace(before, after, 1), encoding="utf-8")
                result = self.run_checker(copied_tree=True)
                self.assertEqual(result.returncode, 2, result.stdout + result.stderr)
                self.assertEqual(result.stdout, f"ownership[input]: {detail}\n")
                self.assertEqual(result.stderr, "")

    def test_report_probe_pin_removed_is_rejected(self):
        self.doc["probes"] = []
        self.reject("probe-pins", "unregistered report/buy_hold_return_overflow")

    def test_report_probe_file_hash_changed_is_rejected(self):
        self.copy_tree()
        path = self.root / "tests/ownership/probes/report/buy_hold_return_overflow/bars.csv"
        path.write_bytes(path.read_bytes().replace(b"250000000", b"250000001", 1))
        self.reject("probe-pins", "report/buy_hold_return_overflow: bars.csv sha256 differs",
                    copied_tree=True)

    def test_report_probe_file_pin_missing_is_rejected(self):
        del self.doc["probes"][0]["sha256"]["run.json"]
        self.reject("probe-pins", "report/buy_hold_return_overflow: pinned file set differs")

    def test_report_probe_duplicate_is_rejected(self):
        self.doc["probes"].append(copy.deepcopy(self.doc["probes"][0]))
        self.reject("duplicate-probe", "report/buy_hold_return_overflow")

    def test_report_metric_field_binding_changed_is_rejected(self):
        self.copy_tree()
        path = self.root / "docker/run_json.py"
        text = path.read_text(encoding="utf-8")
        original = 'metric_field = f"metrics.{block}.{name}"'
        self.assertEqual(text.count(original), 1)
        path.write_text(text.replace(original, 'metric_field = f"metrics.{name}.{block}"'),
                        encoding="utf-8")
        self.reject("input", "unrecognized metric result guard; update the independent reconstruction",
                    copied_tree=True)

    def test_kept_branch_anchor_removed_is_rejected(self):
        self.copy_tree()
        cases = (
            ("engine.src/engine_execution.cpp.fee", "src/engine_execution.cpp",
             "double BacktestEngine::execution_ticket(",
             "execution_ticket", "order_ticket", "other_ticket"),
            ("engine.src/engine_report.cpp.risk", "src/engine_report.cpp",
             "pf_equity_point_t BacktestEngine::sample_equity_point(",
             "sample_equity_point", "set_curve_marks", "forget_marks"),
            ("engine.src/engine_execution.cpp.settlement", "src/engine_execution.cpp",
             "execution::Status BacktestEngine::prepare_native_settlement_commit(",
             "prepare_native_settlement_commit", "build_native_settlement_close_rows", "skip_rows"),
            ("engine.src/engine_orders.cpp.settlement", "src/engine_orders.cpp",
             "void BacktestEngine::append_closed_trade(",
             "append_closed_trade", "add_closed_profit", "skip_profit"),
            ("engine.src/native_order.cpp.relative_price", "src/native_order.cpp",
             "Preparation<PreparedMutation> WorkingRequestCore::prepare_owner_applied(",
             "prepare_owner_applied", "NonrepresentableQuantity", "InvalidCause"),
        )
        for name, file, signature, function, literal, replacement in cases:
            with self.subTest(branch=name):
                path = self.root / file
                text = path.read_text(encoding="utf-8")
                start = text.index(signature)
                end = text.index("\n}", start)
                # Neither an unrelated function nor a comment may satisfy the anchor.
                other = f"\nstatic bool unrelated(bool {literal}) {{ return {literal}; }}\n"
                body, changed = re.subn(r"\b" + re.escape(literal) + r"\b",
                                        replacement, text[start:end])
                self.assertGreater(changed, 0)
                body += f"\n    // Previous KEEP anchor: {literal}\n"
                path.write_text(text[:start] + body + text[end:] + other, encoding="utf-8")
                try:
                    self.reject("kept-branch-anchor",
                                f"{name}: anchor {literal} absent in {function}", copied_tree=True)
                finally:
                    path.write_text(text, encoding="utf-8")

    def test_kept_branch_gains_a_producer_is_rejected(self):
        self.copy_tree()
        cases = (
            ("src/engine_execution.cpp", "double BacktestEngine::execution_ticket(",
             "fee", "fee.commission"),
            ("src/engine_report.cpp", "pf_equity_point_t BacktestEngine::sample_equity_point(",
             "risk", "risk.equity"),
            ("src/engine_execution.cpp", "execution::Status BacktestEngine::prepare_native_settlement_commit(",
             "settlement", "settlement.row"),
            ("src/engine_execution.cpp", "execution::Status BacktestEngine::prepare_native_settlement_commit(",
             "settlement", "fee.commission"),
            ("src/engine_execution.cpp", "execution::Status BacktestEngine::prepare_native_settlement_commit(",
             "fee", "settlement.row"),
            ("src/engine_orders.cpp", "Trade BacktestEngine::build_close_trade_with_costs(",
             "settlement", "settlement.row"),
            ("src/engine_orders.cpp", "Trade BacktestEngine::build_close_trade_with_costs(",
             "settlement", "fee.commission"),
            ("src/engine_orders.cpp", "Trade BacktestEngine::build_close_trade_with_costs(",
             "fee", "settlement.row"),
            ("src/native_order.cpp", "Preparation<PreparedMutation> WorkingRequestCore::prepare_owner_applied(",
             "relative_price", "relative_price.level"),
            ("src/native_order.cpp", "Preparation<PreparedMutation> WorkingRequestCore::prepare_owner_applied(",
             "sizing", "relative_price.level"),
        )
        for file, signature, stage, field in cases:
            with self.subTest(file=file, stage=stage, field=field):
                path = self.root / file
                text = path.read_text(encoding="utf-8")
                opening = text.index("{", text.index(signature)) + 1
                call = (f'\n    pineforge::engine_command_value_invalid_or_count("{field}",\n'
                        f"        pineforge::EngineValueStage::{stage},\n"
                        "        pineforge::EngineValueReason::nonfinite);\n")
                path.write_text('#include "engine_value_invalid.hpp"\n'
                                + text[:opening] + call + text[opening:], encoding="utf-8")
                try:
                    self.reject("kept-branch-producer",
                                f"{file}: engine_command_value_invalid_or_count stage {stage} "
                                f"field {field} contradicts D6", copied_tree=True)
                finally:
                    path.write_text(text, encoding="utf-8")

    def test_omitted_kept_branch_is_rejected(self):
        rows = self.doc["kept_branches"]
        rows.remove(next(row for row in rows if row["id"] == "engine.src/native_order.cpp.relative_price"))
        self.reject("kept-branch-set", "missing engine.src/native_order.cpp.relative_price")

    def test_duplicate_kept_branch_is_rejected(self):
        row = next(row for row in self.doc["kept_branches"]
                   if row["id"] == "engine.src/native_order.cpp.relative_price")
        self.doc["kept_branches"].append(copy.deepcopy(row))
        self.reject("duplicate-kept-branch", "engine.src/native_order.cpp.relative_price")

    def test_kept_branch_outcome_changed_is_rejected(self):
        row = next(row for row in self.doc["kept_branches"]
                   if row["id"] == "engine.src/engine_execution.cpp.settlement")
        row["outcome"] = "engine_invariant"
        self.reject("kept-branch-decision",
                    "engine.src/engine_execution.cpp.settlement: outcome differs from D6 decision")

    def test_continuing_branch_requires_the_overflow_reason(self):
        row = next(r for r in self.doc["kept_branches"] if r["d6_row"] == 11)
        row["reason"] = "not the decision"
        self.reject("kept-branch-decision", f"{row['id']}: missing one-line D6 reason")

    def test_live_fee_producer_mapping_matches_contract(self):
        self.assertTrue({"fee.commission", "risk.equity"}.isdisjoint(
            self.doc["vocabulary"]["engine_command_value_invalid"]["fields"]))
        self.assertEqual({r["d6_row"] for r in self.doc["kept_branches"]
                          if r["outcome"] == "continue; print non-finite values as absent"},
                         {11, 19, 21, 22})
        result = self.run_checker()
        self.assertNotEqual(result.returncode, 2, result.stdout + result.stderr)
        self.assertFalse(any(line.startswith("ownership[vocabulary]: engine_command_value_invalid: unknown field fee.")
                             or line.startswith("ownership[sink-mapping]: engine.src/engine_execution.cpp.fee:")
                             for line in result.stdout.splitlines()), result.stdout)

    def test_live_selected_sink_inventory_matches_contract(self):
        result = self.run_checker()
        self.assertNotEqual(result.returncode, 2, result.stdout + result.stderr)
        self.assertFalse(any(line.startswith("ownership[sink-set]: missing source.")
                             for line in result.stdout.splitlines()), result.stdout)

    def test_renamed_manifest_field_is_rejected(self):
        self.sink("source.admit_strategy_entry")["fields"][0]["field"] = "entry.renamed_id"
        self.reject("sink-mapping", "source.admit_strategy_entry: fields/reasons differ from code")

    def test_omitted_sink_is_rejected(self):
        self.doc["sinks"].remove(self.sink("source.admit_strategy_entry"))
        self.reject("sink-set", "missing source.admit_strategy_entry")

    def test_duplicate_sink_is_rejected(self):
        self.doc["sinks"].append(copy.deepcopy(self.sink("source.admit_strategy_entry")))
        self.reject("duplicate-sink", "source.admit_strategy_entry")

    def test_stale_producer_anchor_is_rejected(self):
        self.sink("source.admit_strategy_entry")["anchor"] = "admit_strategy_entry_removed"
        self.reject("producer-anchor", "source.admit_strategy_entry: anchor admit_strategy_entry_removed absent")

    def test_same_count_mapping_swap_is_rejected(self):
        entry, order = self.sink("source.admit_strategy_entry"), self.sink("source.admit_strategy_order")
        before = len(self.doc["sinks"])
        entry["fields"][0], order["fields"][0] = order["fields"][0], entry["fields"][0]
        self.assertEqual(before, len(self.doc["sinks"]))
        self.reject("sink-mapping", "source.admit_strategy_entry: fields/reasons differ from code")

    def test_catalog_code_missing_from_manifest_is_rejected(self):
        rows = self.doc["catalog"]["codes"]
        for code in ("outputs_limit", "scratch_capacity_exceeded", "scratch_io_failed",
                     "run_descriptor_limit_exceeded", "run_quota_configuration_invalid",
                     "run_resource_quota_exceeded"):
            with self.subTest(code=code):
                self.doc["catalog"]["codes"] = [row for row in rows if row["code"] != code]
                self.reject("catalog-set", f"missing {code}")

    def test_catalog_registry_missing_code_is_rejected(self):
        self.copy_tree()
        path = self.root / "src/run_failure_registry.inc"
        text = path.read_text(encoding="utf-8")
        for code in ("outputs_limit", "scratch_capacity_exceeded", "scratch_io_failed",
                     "run_descriptor_limit_exceeded", "run_quota_configuration_invalid",
                     "run_resource_quota_exceeded"):
            with self.subTest(code=code):
                changed_text, changed = re.subn(
                    r'^\s*\{"' + re.escape(code) + r'",[^\n]*\n', "", text, flags=re.M)
                self.assertEqual(changed, 1)
                path.write_text(changed_text, encoding="utf-8")
                self.reject("registry-set", f"stale {code}", copied_tree=True)

    def test_unknown_producer_field_is_rejected_by_vocabulary(self):
        # Killer for vocabulary-check-disabled, even if another check also fails.
        self.copy_tree()
        path = self.root / "src/native_order_link.cpp"
        text = path.read_text(encoding="utf-8")
        self.assertIn('engine_command_value_invalid_or_count("sizing.basis"', text)
        path.write_text(text.replace('engine_command_value_invalid_or_count("sizing.basis"',
                                    'engine_command_value_invalid_or_count("sizing.unknown"', 1), encoding="utf-8")
        self.reject("vocabulary", "engine_command_value_invalid: unknown field sizing.unknown", copied_tree=True)

    def test_unknown_stage_is_rejected_by_vocabulary(self):
        self.copy_tree()
        path = self.root / "src/native_order_link.cpp"
        text = path.read_text(encoding="utf-8")
        self.assertIn("EngineValueStage::sizing", text)
        path.write_text(text.replace("EngineValueStage::sizing", "EngineValueStage::unknown", 1), encoding="utf-8")
        self.reject("vocabulary", "engine_command_value_invalid: unknown stage unknown", copied_tree=True)

    def test_unknown_reason_is_rejected_by_vocabulary(self):
        self.copy_tree()
        path = self.root / "src/source/pine_value_admit_decl.hpp"
        text = path.read_text(encoding="utf-8")
        self.assertIn("StrategyValueReason::nonfinite", text)
        path.write_text(text.replace("StrategyValueReason::nonfinite", "StrategyValueReason::unknown", 1), encoding="utf-8")
        self.reject("vocabulary", "strategy_value_invalid: unknown reason unknown", copied_tree=True)

    def test_propagated_constant_literal_is_rejected_by_vocabulary(self):
        self.copy_tree()
        path = self.root / "src/source/pine_value_admission.hpp"
        text = path.read_text(encoding="utf-8")
        self.assertIn('entry_id = "entry.id"', text)
        path.write_text(text.replace('entry_id = "entry.id"', 'entry_id = "entry.unknown"', 1), encoding="utf-8")
        self.reject("vocabulary", "strategy_value_invalid: unknown field entry.unknown", copied_tree=True)

    def test_stale_code_producer_is_rejected(self):
        self.copy_tree()
        path = self.root / "src/source/pine_value_admission.cpp"
        text = path.read_text(encoding="utf-8")
        self.assertIn("admit_text(id, value_field::entry_id);", text)
        path.write_text(text.replace("admit_text(id, value_field::entry_id);", "", 1), encoding="utf-8")
        self.reject("sink-mapping", "source.admit_strategy_entry: fields/reasons differ from code", copied_tree=True)

    def test_same_count_code_operand_swap_is_rejected(self):
        self.copy_tree()
        path = self.root / "src/source/pine_value_admission.cpp"
        text = path.read_text(encoding="utf-8")
        first = "admit_text(id, value_field::entry_id);"
        second = "admit_comment(comment, value_field::entry_comment);"
        self.assertEqual(text.count(first), 1)
        self.assertEqual(text.count(second), 1)
        changed = text.replace(first, "admit_text(id, value_field::entry_comment);", 1)
        changed = changed.replace(second, "admit_comment(comment, value_field::entry_id);", 1)
        path.write_text(changed, encoding="utf-8")
        self.reject("producer-binding", "admit_strategy_entry: id is labelled entry.comment", copied_tree=True)

    def test_disconnected_selected_door_is_rejected(self):
        self.copy_tree()
        path = self.root / "src/source/pine_strategy_commands.cpp"
        text = path.read_text(encoding="utf-8")
        call = ("    admit_strategy_entry(id, is_long, limit_price, stop_price, qty, comment, oca_name,\n"
                "                         oca_type, qty_type);\n")
        self.assertEqual(text.count(call), 1)
        path.write_text(text.replace(call, "", 1), encoding="utf-8")
        self.reject("admission-route", "src/source/pine_strategy_commands.cpp:strategy_entry/9: helper calls differ from manifest", copied_tree=True)

    def reject_route_edit(self, file, before, after, finding):
        # Start each mutation from the original, including within a subtest.
        text = (ROOT / file).read_text(encoding="utf-8")
        self.assertEqual(text.count(before), 1)
        (self.root / file).write_text(text.replace(before, after, 1), encoding="utf-8")
        result = self.run_checker(copied_tree=True)
        self.assertEqual(result.returncode, 1, result.stdout + result.stderr)
        self.assertEqual(result.stderr, "")
        self.assertEqual(result.stdout.splitlines(), [finding])

    # The live routes own admission and risk settings (derived, not measured).
    def test_cancel_without_admission_is_rejected(self):
        self.copy_tree()
        self.reject_route_edit(
            "src/source/pine_strategy_commands.cpp", "admit_strategy_cancel(id);", "",
            "ownership[admission-route]: src/source/pine_strategy_commands.cpp:"
            "strategy_cancel/1: helper calls differ from manifest")

    def test_live_risk_without_link_setter_is_rejected(self):
        self.copy_tree()
        self.reject_route_edit(
            "src/source/pine_strategy_host.cpp", "link_.most_drawdown(value, percent);", "",
            "ownership[admission-route]: src/source/pine_strategy_host.cpp:"
            "set_pine_risk_max_drawdown/2: helper calls differ from manifest")

    def test_unlisted_risk_overload_is_rejected(self):
        self.copy_tree()
        setter = "void source::PineStrategyHost::set_pine_risk_direction(int direction)"
        self.reject_route_edit(
            "src/source/pine_strategy_host.cpp", setter,
            "void source::PineStrategyHost::set_pine_risk_direction() {}\n" + setter,
            "ownership[admission-route-set]: missing src/source/pine_strategy_host.cpp:"
            "set_pine_risk_direction/0")

    def test_missing_live_risk_admission_is_rejected(self):
        self.copy_tree()
        self.reject_route_edit(
            "src/source/pine_strategy_host.cpp", "admit_pine_risk_max_drawdown(value, percent);", "",
            "ownership[admission-route]: src/source/pine_strategy_host.cpp:"
            "set_pine_risk_max_drawdown/2: helper calls differ from manifest")

    def test_run_applies_risk_after_starting_the_link(self):
        self.copy_tree()
        apply = "apply_link_risk(link_, adapter_.capture_replay_risk_config());"
        for before, after, route in (
                (apply, "", "on_native_run_begin/0"),
                ("link_.begin();\n    " + apply, apply + "\n    link_.begin();", "on_native_run_begin/0"),
                ("link.most_units(risk.max_position_size);", "", "apply_link_risk/2"),
                ("link.most_losing_days(", "link.most_fills_per_day(", "apply_link_risk/2")):
            with self.subTest(before=before, after=after):
                self.reject_route_edit(
                    "src/source/pine_strategy_host.cpp", before, after,
                    "ownership[admission-route]: src/source/pine_strategy_host.cpp:"
                    f"{route}: helper calls differ from manifest")

    def test_source_helper_code_removal_is_rejected(self):
        self.copy_tree()
        path = self.root / "src/source/pine_value_admission.hpp"
        text = path.read_text(encoding="utf-8")
        self.assertIn("RunFailureCode::strategy_value_invalid,", text)
        path.write_text(text.replace("RunFailureCode::strategy_value_invalid,", "RunFailureCode::engine_invariant,", 1), encoding="utf-8")
        self.reject("producer-helper", "throw_strategy_value_invalid: coded producer/payload differs from contract", copied_tree=True)

    def test_engine_helper_keeps_its_code_and_payload(self):
        self.copy_tree()
        file = "src/engine_value_invalid.hpp"
        finding = ("ownership[producer-helper]: throw_engine_command_value_invalid: "
                   "coded producer/payload differs from contract")
        for part, changed in (
                ("RunFailureCode::engine_command_value_invalid", "RunFailureCode::engine_invariant"),
                ('RunFailureArgs{{"field", field}', 'RunFailureArgs{{"name", field}'),
                ('{"stage", engine_value_stage_name(stage)}', '{"stage", "sizing"}'),
                ('{"reason", engine_value_reason_name(reason)}', '{"reason", "nonfinite"}')):
            with self.subTest(part=part):
                self.reject_route_edit(file, part, changed, finding)

    def test_chosen_exception_type_is_for_the_engine_helper_only(self):
        self.copy_tree()
        path = self.root / "src/source/pine_value_admission.hpp"
        text = path.read_text(encoding="utf-8")
        start = text.index("throw_strategy_value_invalid(")
        before = "throw coded<std::invalid_argument>("
        self.assertIn(before, text[start:])
        path.write_text(text[:start] + text[start:].replace(before, "throw Failure("), encoding="utf-8")
        self.reject("producer-helper", "throw_strategy_value_invalid: coded producer/payload differs from contract", copied_tree=True)

    def test_new_public_field_has_no_implicit_owner(self):
        self.copy_tree()
        path = self.root / "include/pineforge/source/pine_adapter.hpp"
        text = path.read_text(encoding="utf-8")
        self.assertIn("struct PineStrategyConfig {", text)
        path.write_text(text.replace("struct PineStrategyConfig {", "struct PineStrategyConfig {\n    double new_value = 0.0;", 1), encoding="utf-8")
        self.reject("descriptor-fields", "PineStrategyConfig: declaration fields differ from manifest", copied_tree=True)

    def native_order_descriptor_fixture(self, order_source):
        sources = {
            "include/pineforge/source/pine_adapter.hpp": (
                "struct PineStrategyConfig {}; struct StrategyOverrides {}; "
                "struct PineReplayRiskConfig {};"),
            "include/pineforge/native_run_spec.hpp":
                "enum class NativeRunSpecField { None };",
            "include/pineforge/native_order.hpp": order_source,
            "src/source/pine_value_admit_doors.hpp": "",
            "include/pineforge/source/pine_strategy_host.hpp": "",
            "include/pineforge/checked_settings.hpp": "struct Setting {};",
            "include/pineforge/engine.hpp": "",
            "include/pineforge/order_action.hpp":
                "struct Transact { double signed_units; };",
            "include/pineforge/execution.hpp": "struct Flatten {};",
            "include/pineforge/detail/read_through_cache.hpp": (
                "struct ReadThroughCacheStats { unsigned fixture_reads; "
                "unsigned fixture_bytes; };"),
            "include/pineforge/detail/cache_capacity.hpp":
                "struct CacheCapacity { unsigned fixture_budget; };",
            "include/pineforge/unmapped.hpp":
                "struct UnmappedDescriptor { unsigned value; };",
        }
        return {file: ownership.Cpp(source, file) for file, source in sources.items()}

    def test_native_order_descriptors_use_explicit_providers(self):
        cpp_files = self.native_order_descriptor_fixture(
            "struct ReadThroughCacheStats; struct CacheCapacity; "
            "struct LocalDescriptor { double local_value; }; "
            "struct Request { ReadThroughCacheStats* stats; CacheCapacity* capacity; "
            "LocalDescriptor local; };")
        actual = ownership.discover_descriptors(cpp_files)
        for name, file, fields in (
                ("ReadThroughCacheStats", "include/pineforge/detail/read_through_cache.hpp",
                 ["fixture_reads", "fixture_bytes"]),
                ("CacheCapacity", "include/pineforge/detail/cache_capacity.hpp",
                 ["fixture_budget"]),
                ("LocalDescriptor", "include/pineforge/native_order.hpp", ["local_value"]),
                ("Request", "include/pineforge/native_order.hpp", ["stats", "capacity", "local"])):
            with self.subTest(descriptor=name):
                self.assertEqual(actual["native_order." + name],
                                 {"file": file, "anchor": name, "fields": fields})

    def test_field_declared_with_nested_type_uses_member_name(self):
        cpp_files = self.native_order_descriptor_fixture(
            "struct Request { struct Ordering { unsigned rank{}; } priority{}; };")
        actual = ownership.discover_descriptors(cpp_files)
        self.assertEqual(actual["native_order.Request"]["fields"], ["priority"])

    def test_native_order_forward_declaration_is_not_a_descriptor(self):
        cpp_files = self.native_order_descriptor_fixture(
            "struct ForwardOnly; struct LocalDescriptor { double local_value; }; "
            "struct Request { LocalDescriptor local; };")
        actual = ownership.discover_descriptors(cpp_files)
        self.assertNotIn("native_order.ForwardOnly", actual)
        self.assertEqual(actual["native_order.LocalDescriptor"],
                         {"file": "include/pineforge/native_order.hpp",
                          "anchor": "LocalDescriptor", "fields": ["local_value"]})

    def test_native_order_descriptor_without_provider_is_rejected(self):
        # expectation corrected: `struct UnmappedDescriptor;` raised -> it is skipped,
        # because a forward declaration only names a type defined elsewhere; the
        # same error now comes from a struct with no definition and no provider.
        cpp_files = self.native_order_descriptor_fixture(
            "struct Request { struct UnmappedDescriptor* unmapped; };")
        with self.assertRaises(ownership.InputError) as raised:
            ownership.discover_descriptors(cpp_files)
        self.assertEqual(str(raised.exception),
                         "missing struct descriptor UnmappedDescriptor")

    def admit_door_findings(self, parameters, fields):
        cpp_files = self.native_order_descriptor_fixture("struct Request {};")
        # Only the unrelated descriptors come from the fixture; the door's
        # expected fields are supplied independently of its declaration.
        descriptors = [{"id": name, **row, "owner": "source", "policy": "fixture"}
                       for name, row in ownership.discover_descriptors(cpp_files).items()]
        name = "admit_strategy_exit"
        path = "src/source/pine_value_admit_doors.hpp"
        cpp_files[path] = ownership.Cpp(f"void {name}({parameters});", path)
        descriptors.append({"id": name, "file": path, "anchor": name, "fields": fields,
                            "owner": "source", "policy": "fixture"})
        findings = ownership.Findings()
        ownership.check_descriptors({"descriptors": descriptors}, cpp_files, findings)
        return findings.lines

    def test_admit_door_shared_default_keeps_distinct_names(self):
        findings = self.admit_door_findings(
            "const std::optional<std::string>& comment_profit = std::nullopt, "
            "const std::optional<std::string>& comment_loss = std::nullopt, "
            "const std::optional<std::string>& comment_trailing = std::nullopt",
            ["comment_profit", "comment_loss", "comment_trailing"])
        self.assertEqual(findings, set())

    def test_admit_door_duplicate_parameter_name_is_rejected(self):
        findings = self.admit_door_findings(
            "double profit_ticks, double profit_ticks", ["profit_ticks", "loss_ticks"])
        self.assertIn("ownership[descriptor-fields]: admit_strategy_exit: duplicate fields", findings)

    def test_d4_independent_reconstruction_matches_manifest(self):
        self.assertEqual(manifest_schema(self.doc), emitted_schema(ROOT))

    def test_d4_record_array_factories_are_accepted(self):
        # The real builder contains both factories, alongside the separate
        # sink builder. Discover the schema from its actual source and PODs.
        findings = ownership.Findings()
        actual = ownership.reconstruct_schema(ROOT, findings)
        self.assertEqual(findings.lines, set())
        self.assertEqual(actual, manifest_schema(self.doc))
        self.assertEqual(actual, emitted_schema(ROOT))

    def test_d4_second_record_array_assignment_is_rejected(self):
        self.copy_tree()
        path = self.root / "docker/run_json.py"
        text = path.read_text(encoding="utf-8")
        assignments = (
            ("trades", "    trades = _JSONRecordArray(lambda: (trade_at(i) for i in range(n)), n, trade_at)\n"),
            ("equity_curve", "    equity_curve = _JSONRecordArray(\n"
                             "        lambda: (point_at(i) for i in range(points)), points, point_at)\n"),
        )
        for block, assignment in assignments:
            with self.subTest(block=block):
                self.assertEqual(text.count(assignment), 1)
                path.write_text(text.replace(assignment, assignment + assignment, 1), encoding="utf-8")
                result = self.run_checker(copied_tree=True)
                self.assertEqual(result.returncode, 2, result.stdout + result.stderr)
                self.assertEqual(result.stdout, f"ownership[input]: ambiguous array element producer {block}\n")
                self.assertEqual(result.stderr, "")

    def test_d4_record_array_callable_with_unknown_source_is_rejected(self):
        self.copy_tree()
        path = self.root / "docker/run_json.py"
        text = path.read_text(encoding="utf-8")
        # Summary scalar reconstruction resolves p before the array proof;
        # the unknown point source therefore fails there first. The trade
        # row t reaches the factory's exact POD-binding check.
        for block, row, diagnostic in (
                ("trades", "t", "unrecognized array POD binding trades"),
                ("equity_curve", "p",
                 "unrecognized scalar producer expression: report.unknown[i]")):
            binding = f"        {row} = report.{block}[i]\n"
            with self.subTest(block=block):
                self.assertEqual(text.count(binding), 1)
                path.write_text(text.replace(binding, f"        {row} = report.unknown[i]\n", 1),
                                encoding="utf-8")
                result = self.run_checker(copied_tree=True)
                self.assertEqual(result.returncode, 2, result.stdout + result.stderr)
                self.assertEqual(result.stdout, f"ownership[input]: {diagnostic}\n")
                self.assertEqual(result.stderr, "")

    def scalar_fixture(self, source):
        assignment, = ast.parse(source).body
        self.assertIsInstance(assignment, ast.Assign)
        target, = assignment.targets
        self.assertIsInstance(target, ast.Name)
        self.assertEqual(target.id, "p")
        return ownership.scalar_type(ast.Name(id="p", ctx=ast.Load()), {"p": assignment.value})

    def test_d4_report_array_scalar_index_is_accepted(self):
        for source in ("p = report.equity_curve[i]", "p = report.equity_curve[0]",
                       "p = report.trades[i]", "p = report.trades[0]"):
            with self.subTest(source=source):
                self.assertEqual(self.scalar_fixture(source), {"kind": "number", "null_allowed": False})

    def test_d4_unrecognized_report_array_index_is_rejected(self):
        self.assertEqual(self.scalar_fixture("p = report.equity_curve[i]"),
                         {"kind": "number", "null_allowed": False})
        for expression in ("report.unknown[i]", "other.equity_curve[i]",
                           "report.other.equity_curve[i]", "report.equity_curve.values[i]"):
            with self.subTest(expression=expression):
                with self.assertRaises(ownership.InputError) as raised:
                    self.scalar_fixture("p = " + expression)
                self.assertEqual(str(raised.exception),
                                 "unrecognized scalar producer expression: " + expression)

    def test_d4_report_array_slice_is_rejected(self):
        self.assertEqual(self.scalar_fixture("p = report.equity_curve[i]"),
                         {"kind": "number", "null_allowed": False})
        for expression in ("report.equity_curve[i:j]", "report.equity_curve[:]",
                           "report.equity_curve[True]", "report.equity_curve[1.0]",
                           "report.equity_curve[i + 1]", "report.equity_curve[index()]",
                           "report.equity_curve[i, j]"):
            with self.subTest(expression=expression):
                with self.assertRaises(ownership.InputError) as raised:
                    self.scalar_fixture("p = " + expression)
                self.assertEqual(str(raised.exception),
                                 "unrecognized scalar producer expression: " + expression)

    def test_d4_manifest_leaf_removed_is_rejected(self):
        # Killer for D4-comparison-disabled; checks this specific diagnostic.
        rows = self.doc["canonical_schema"]["leaves"]
        rows.remove(next(row for row in rows if row["path"] == "summary.net_pnl"))
        self.assertNotEqual(manifest_schema(self.doc), emitted_schema(ROOT))
        self.reject("schema-leaves", "missing summary.net_pnl")

    def test_d4_same_count_code_alias_change_is_rejected(self):
        self.copy_tree()
        path = self.root / "docker/run_json.py"
        text = path.read_text(encoding="utf-8")
        self.assertIn('"sharpe_monthly": "sharpe_tv"', text)
        path.write_text(text.replace('"sharpe_monthly": "sharpe_tv"', '"sharpe_monthly": "sharpe_changed"', 1), encoding="utf-8")
        self.assertNotEqual(manifest_schema(self.doc), emitted_schema(self.root))
        self.reject("schema-leaves", "missing metrics.equity.sharpe_changed", copied_tree=True)

    def test_d4_code_leaf_removed_is_rejected(self):
        self.copy_tree()
        path = self.root / "docker/run_json.py"
        text = path.read_text(encoding="utf-8")
        line = '            "net_pnl":        _num(report.net_profit),\n'  # moved: an overflow carries on and prints absent
        self.assertEqual(text.count(line), 1)
        path.write_text(text.replace(line, "", 1), encoding="utf-8")
        self.assertNotEqual(manifest_schema(self.doc), emitted_schema(self.root))
        self.reject("schema-leaves", "stale summary.net_pnl", copied_tree=True)

    def test_d4_container_removed_is_rejected(self):
        rows = self.doc["canonical_schema"]["containers"]
        rows.remove(next(row for row in rows if row["path"] == "trades[*]"))
        self.reject("schema-containers", "missing trades[*]")

    def test_d4_code_enum_changed_is_rejected(self):
        self.copy_tree()
        path = self.root / "docker/run_json.py"
        text = path.read_text(encoding="utf-8")
        line = '"side":         "long" if t.is_long else "short"'
        self.assertEqual(text.count(line), 1)
        path.write_text(text.replace(line, '"side":         "long_changed" if t.is_long else "short"', 1), encoding="utf-8")
        self.assertNotEqual(manifest_schema(self.doc), emitted_schema(self.root))
        self.reject("schema-leaf-type", "trades[*].side: kind/null/enum policy differs from code", copied_tree=True)

    def test_duplicate_json_key_is_rejected(self):
        path = self.root / "bad.json"
        path.write_text('{"format":"one","format":"two"}', encoding="utf-8")
        result = subprocess.run([sys.executable, "-I", "-B", str(CHECKER), "--manifest", str(path)],
                                capture_output=True, text=True)
        self.assertNotEqual(result.returncode, 0)
        self.assertIn("ownership[input]: duplicate JSON key format", result.stdout.splitlines())


def checker_run_count(name: str, methods: dict, active=()) -> int:
    """Count subprocess launches through self helpers and literal for loops.

    This reads ASTs only. Unknown loop sizes carrying checker work fail closed
    rather than silently underweighting a new control. Branches are summed as
    a conservative structural estimate; no measured timings enter the split.
    """
    if name in active:
        raise ValueError(f"recursive checker helper: {name}")
    active = (*active, name)

    def walk(nodes, bindings):
        total = 0
        for node in nodes:
            if isinstance(node, ast.Assign):
                for target in node.targets:
                    if isinstance(target, ast.Name):
                        bindings[target.id] = node.value
            if isinstance(node, ast.For):
                repeated = walk(node.body, dict(bindings))
                if repeated:
                    iterable = bindings.get(node.iter.id) if isinstance(node.iter, ast.Name) else node.iter
                    if not isinstance(iterable, (ast.Tuple, ast.List)):
                        raise ValueError(f"{name}: checker work requires a literal loop")
                    total += len(iterable.elts) * repeated
                total += walk([node.iter, *node.orelse], dict(bindings))
                continue
            if isinstance(node, ast.Call) and isinstance(node.func, ast.Attribute):
                owner = node.func.value
                if isinstance(owner, ast.Name):
                    if owner.id == "subprocess" and node.func.attr == "run":
                        total += 1
                    elif owner.id == "self" and node.func.attr in methods:
                        total += checker_run_count(node.func.attr, methods, active)
            nested = walk(ast.iter_child_nodes(node), bindings)
            if nested and isinstance(node, (ast.While, ast.AsyncFor, ast.ListComp,
                                            ast.SetComp, ast.DictComp, ast.GeneratorExp)):
                raise ValueError(f"{name}: checker work requires a literal loop")
            total += nested
        return total

    return walk(methods[name].body, {})


def case_weights() -> dict[str, int]:
    tree = ast.parse(Path(__file__).read_text(encoding="utf-8"))
    case_class = next(node for node in tree.body
                      if isinstance(node, ast.ClassDef) and node.name == ManifestCheckerTests.__name__)
    methods = {node.name: node for node in case_class.body if isinstance(node, ast.FunctionDef)}
    # Even scalar/schema-only cases have setup and assertions to run.
    return {name: max(1, checker_run_count(name, methods))
            for name in methods if name.startswith("test_")}


def partition_case_ids(ids: list[str], weights: dict[str, int], count: int) -> list[list[str]]:
    shards = [[] for _ in range(count)]
    loads = [0] * count
    # Largest work first; stable ids, then case count and index break ties.
    for test_id in sorted(ids, key=lambda value: (-weights[value.rsplit(".", 1)[-1]], value)):
        index = min(range(count), key=lambda slot: (loads[slot], len(shards[slot]), slot))
        shards[index].append(test_id)
        loads[index] += weights[test_id.rsplit(".", 1)[-1]]
    return [sorted(shard) for shard in shards]


def shard_case_ids(index: int, count: int) -> list[str]:
    ids = [test.id() for test in
           unittest.TestLoader().loadTestsFromTestCase(ManifestCheckerTests)]
    return partition_case_ids(ids, case_weights(), count)[index - 1]


class ManifestCheckerShardingTests(unittest.TestCase):
    def test_shards_partition_every_case_exactly_once(self):
        # Discover coverage independently, then check the actual CLI selector
        # against the weighted partition for several input orders.
        ids = sorted(test.id() for test in
                     unittest.TestLoader().loadTestsFromTestCase(ManifestCheckerTests))
        weights = case_weights()
        self.assertGreaterEqual(len(ids), 30)
        for count in range(1, 9):
            with self.subTest(shards=count):
                expected = partition_case_ids(ids, weights, count)
                self.assertEqual(expected, partition_case_ids(ids, weights, count))
                self.assertEqual(expected, partition_case_ids(list(reversed(ids)), weights, count))
                self.assertEqual(expected, partition_case_ids(ids[::2] + ids[1::2], weights, count))
                seen = set()
                total = 0
                for index in range(1, count + 1):
                    shard = shard_case_ids(index, count)
                    self.assertEqual(shard, expected[index - 1])
                    self.assertEqual(len(shard), len(set(shard)))
                    self.assertTrue(seen.isdisjoint(shard))
                    seen.update(shard)
                    total += len(shard)
                self.assertEqual(seen, set(ids))
                self.assertEqual(total, len(ids))

    def test_four_shards_balance_checker_work(self):
        weights = case_weights()
        loads = [sum(weights[test_id.rsplit(".", 1)[-1]]
                     for test_id in shard_case_ids(index, 4))
                 for index in range(1, 5)]
        self.assertGreater(min(loads), 0)
        # max/min <= 5/4 allows 25% structural imbalance (four units at the
        # current lightest load of 16), above single-unit rounding noise.
        # The old modulo split's 22/15/14/15 violates it: 4*22 > 5*14.
        self.assertLessEqual(4 * max(loads), 5 * min(loads), loads)

    def test_checker_weights_follow_source_loops_and_helpers(self):
        # Parse fixtures only: these subprocess calls are never executed.
        for mutations in (("field", "reason"), ("a", "b", "c", "d", "e")):
            with self.subTest(mutations=mutations):
                tree = ast.parse(f"""
def control(self):
    mutations = {mutations!r}
    for mutation in mutations:
        self.reject()
    self.run_checker()
def reject(self):
    self.run_checker()
def run_checker(self):
    return subprocess.run(["checker"])
""")
                methods = {node.name: node for node in tree.body}
                self.assertEqual(checker_run_count("control", methods), len(mutations) + 1)
        tree = ast.parse("""
def control(self):
    for mutation in discover_mutations():
        subprocess.run(["checker"])
""")
        with self.assertRaisesRegex(ValueError, "literal loop"):
            checker_run_count("control", {node.name: node for node in tree.body})


def parse_shard(value: str) -> tuple[int, int]:
    message = "--shard must be I/N with integers satisfying 1 <= I <= N"
    if re.fullmatch(r"[1-9][0-9]*/[1-9][0-9]*", value) is None:
        raise argparse.ArgumentTypeError(message)
    index, count = map(int, value.split("/"))
    if index > count:
        raise argparse.ArgumentTypeError(message)
    return index, count


if __name__ == "__main__":
    if any(arg == "--shard" or arg.startswith("--shard=") for arg in sys.argv[1:]):
        parser = argparse.ArgumentParser(allow_abbrev=False)
        parser.add_argument("--shard", type=parse_shard, metavar="I/N",
                            required=True, action="append")
        args = parser.parse_args()
        if len(args.shard) != 1:
            parser.error("specify --shard exactly once")
        index, count = args.shard[0]
        guards = [test.id() for test in unittest.TestLoader().loadTestsFromTestCase(
            ManifestCheckerShardingTests)]
        selected = shard_case_ids(index, count) + guards
        if len(selected) == len(guards):
            parser.error("shard %d/%d selects no case" % (index, count))
        # The ids go in argv: with module=None unittest ignores defaultTest and
        # would fall back to discovery (zero tests, exit 0 before Python 3.12).
        program = unittest.main(module=None, argv=[sys.argv[0], *selected], exit=False)
        # A shard that ran a different number of tests than it selected fails,
        # whatever unittest's own exit status says.
        if program.result.testsRun != len(selected) or not program.result.wasSuccessful():
            print("shard %d/%d: ran %d tests, selected %d" % (
                index, count, program.result.testsRun, len(selected)), file=sys.stderr)
            sys.exit(1)
        print("shard %d/%d: ran %d tests as selected" % (index, count, len(selected)))
    else:
        unittest.main()
