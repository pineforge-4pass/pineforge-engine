#!/usr/bin/env python3
"""Subprocess tests for the release ABI inventory, including must-fail inputs."""

from __future__ import annotations

import ast
import hashlib
from pathlib import Path
import shutil
import subprocess
import sys
import tempfile
import unittest


ROOT = Path(__file__).resolve().parents[1]
COLUMNS = "symbol\tdeclared_in\timplemented_in_c_abi_cpp"
NATIVE_SECTION = (
    "# native C API: independent; implementations in src/native_c_host.cpp"
)


def source_symbols(path: Path) -> list[str]:
    """Read declaration/definition names with token splitting, not the checker."""
    names = []
    for line in path.read_text(encoding="utf-8").splitlines():
        prefix, opening, _ = line.partition("(")
        tokens = prefix.split()
        if opening and tokens and tokens[0] == "PF_API":
            names.append(tokens[-1].lstrip("*"))
    return names


class ExportListTests(unittest.TestCase):
    def run_emitter(
        self, *args: str, root: Path = ROOT,
    ) -> subprocess.CompletedProcess[bytes]:
        # Deliberately omit -B here: the emitter must suppress checker bytecode.
        return subprocess.run(
            [sys.executable, str(root / "scripts" / "emit_abi_export_list.py"), *args],
            cwd=root, capture_output=True, check=False, timeout=30,
        )

    def successful_output(self, *, root: Path = ROOT) -> bytes:
        result = self.run_emitter(root=root)
        self.assertEqual(result.returncode, 0, result.stderr.decode())
        self.assertEqual(result.stderr, b"")
        return result.stdout

    def rows(self, output: bytes) -> tuple[list[list[str]], list[list[str]]]:
        lines = output.decode("utf-8").splitlines()
        self.assertEqual(lines[0], COLUMNS)
        boundary = lines.index(NATIVE_SECTION)
        self.assertEqual(lines[boundary + 1], COLUMNS)
        runtime = [line.split("\t") for line in lines[1:boundary]]
        native = [
            line.split("\t") for line in lines[boundary + 2:]
            if not line.startswith("#")
        ]
        for row in runtime + native:
            self.assertEqual(len(row), 3, row)
        return runtime, native

    def copy_inputs(self) -> Path:
        directory = tempfile.TemporaryDirectory()
        self.addCleanup(directory.cleanup)
        root = Path(directory.name)
        shutil.copytree(ROOT / "include", root / "include")
        (root / "src").mkdir()
        for name in ("c_abi.cpp", "native_c_host.cpp"):
            shutil.copyfile(ROOT / "src" / name, root / "src" / name)
        (root / "scripts").mkdir()
        for name in ("emit_abi_export_list.py", "check_c_abi_runtime.py"):
            shutil.copyfile(ROOT / "scripts" / name, root / "scripts" / name)
        # Prove the copied tree is complete before a mutation can earn a failure.
        self.assertEqual(self.successful_output(root=root), self.successful_output())
        self.assertFalse((root / "scripts" / "__pycache__").exists())
        return root

    def assert_declaration_rejected(self, root: Path) -> None:
        result = self.run_emitter(root=root)
        self.assertEqual(result.returncode, 1, result.stderr.decode())
        self.assertEqual(result.stdout, b"")
        self.assertIn(b"check_c_abi_runtime:", result.stderr)
        self.assertIn(b"PF_API declaration count", result.stderr)

        # Validation must precede even a forced replacement of an existing file.
        output = root / "inventory.tsv"
        sentinel = b"keep this artifact\x00\r\n"
        output.write_bytes(sentinel)
        result = self.run_emitter("--output", str(output), "--force", root=root)
        self.assertEqual(result.returncode, 1, result.stderr.decode())
        self.assertEqual(result.stdout, b"")
        self.assertIn(b"check_c_abi_runtime:", result.stderr)
        self.assertEqual(output.read_bytes(), sentinel)

    def test_rows_and_measured_counts_match_sources(self) -> None:
        output = self.successful_output()
        runtime, native = self.rows(output)
        include_dir = ROOT / "include" / "pineforge"
        implemented_names = source_symbols(ROOT / "src" / "c_abi.cpp")
        implemented = set(implemented_names)
        # This is the release contract; no checker/emitter constants are imported.
        expected_runtime = []
        for header in (
            "pineforge.h", "execution_observer.h", "selected_window.h", "report_sink.h",
            "memory_plan.h", "bar_csv.h",
        ):
            expected_runtime.extend(
                [symbol, header, "yes" if symbol in implemented else "no"]
                for symbol in source_symbols(include_dir / header)
            )
        self.assertEqual(runtime, sorted(expected_runtime))
        # PF_API: 118 + 3 + 3 + 5 declared; c_abi.cpp defines 109; 20 are generated.
        # Prior: 125 -> 126 and 105 -> 106 (strategy_set_account_currency_fx_scalar).
        # Then: 126 -> 127 and 106 -> 107 (strategy_release_run_results_v1).
        # expectation corrected: 127 -> 128 and 107 -> 108, because the runtime
        # adds the export strategy_set_scratch_live_order_ids_limit_v1.
        # expectation corrected: 128 -> 129 and 108 -> 109, because the runtime
        # also exports pf_ta_lookback_limit_set_checked.
        # expectation corrected: 129 -> 130 and 109 -> 110, because the runtime
        # also exports strategy_set_syminfo_tick_table (#1189).
        # expectation corrected: 130 -> 131 and 110 -> 111, because the runtime
        # also exports strategy_closed_trade_entry_comment (#1207).
        # expectation corrected: 131 -> 132 and 111 -> 112, because the runtime
        # also exports strategy_set_aux_security_finer_feed (#1339).
        # "If it stays, its three inventories and the header text stay with it."
        # The session correction and session holiday setters add two more
        # declarations to pineforge.h and two more definitions to c_abi.cpp.
        # expectation corrected: 136 -> 137 and 116 -> 117, because memory_plan.h
        # declares strategy_memory_plan_v1: "The runtime supplies the definition."
        # expectation corrected: 137 -> 138 and 117 -> 118, because pineforge.h
        # declares strategy_write_run_warnings_v1: "Hands the text of
        # #strategy_get_run_warnings to write in pieces of any size".
        # expectation corrected: 138 -> 140 and 118 -> 120, because pineforge.h
        # declares two more setters beside the one of maps: "Set this module's
        # array-element creation policy" and "Set this module's matrix-element
        # creation policy".
        # expectation corrected: 140 -> 141 and 120 -> 121, because pineforge.h
        # declares strategy_set_aux_security_feed_borrowed_v1: "Install the feed of
        # #strategy_set_aux_security_feed without copying it."
        # expectation corrected: 141 -> 142 and 121 -> 122, because bar_csv.h
        # declares pf_bar_csv_read_v1: "The runtime supplies the definition."
        # expectation corrected: 142 -> 143 and 122 -> 123, because report_sink.h
        # declares pf_report_rows_take_v1: "Lines of a report file, and their rows as JSON text."
        # expectation corrected: 143 -> 144 and 123 -> 124, because pineforge.h
        # declares strategy_set_currency_rate_series: "Install the rates of one
        # pair of currencies".
        # expectation corrected: 144 -> 145 and 124 -> 125, because pineforge.h
        # declares strategy_set_chart_bars: "Copy the chart's own bars for a run
        # whose input is finer than the chart."
        # expectation corrected: 145 -> 147 and 125 -> 127, because memory_plan.h
        # declares pf_heap_files_v1 and pf_heap_files_own_limit_v1: "its heap can
        # go into files and the run goes on".
        self.assertEqual(len(runtime), 147)
        self.assertEqual(len(implemented_names), 127)
        self.assertIn(["pf_heap_files_v1", "memory_plan.h", "yes"], runtime)
        self.assertIn(["pf_heap_files_own_limit_v1", "memory_plan.h", "yes"], runtime)
        self.assertIn(["pf_bar_csv_read_v1", "bar_csv.h", "yes"], runtime)
        self.assertIn(["pf_report_rows_take_v1", "report_sink.h", "yes"], runtime)
        self.assertIn(["pf_array_elements_limit_set_checked", "pineforge.h", "yes"], runtime)
        self.assertIn(["pf_matrix_elements_limit_set_checked", "pineforge.h", "yes"], runtime)
        self.assertIn(["strategy_memory_plan_v1", "memory_plan.h", "yes"], runtime)
        self.assertIn(["strategy_set_trade_totals_fd_v1", "pineforge.h", "yes"], runtime)
        self.assertIn(["strategy_stream_push_calculation", "pineforge.h", "yes"], runtime)
        self.assertIn(
            ["strategy_add_syminfo_session_correction", "pineforge.h", "yes"], runtime)
        self.assertIn(["strategy_add_syminfo_session_holiday", "pineforge.h", "yes"], runtime)
        self.assertIn(
            ["strategy_stream_engine_layout_version", "pineforge.h", "yes"],
            runtime,
        )
        self.assertIn(["pf_report_cache_stats", "pineforge.h", "yes"], runtime)
        self.assertIn(["strategy_set_cache_policy_v1", "pineforge.h", "yes"], runtime)
        self.assertIn(["pf_output_series_limit_set_checked", "pineforge.h", "yes"], runtime)
        self.assertIn(["pf_output_series_limit_failure", "pineforge.h", "yes"], runtime)
        self.assertIn(["strategy_get_run_warnings", "pineforge.h", "yes"], runtime)
        self.assertIn(["strategy_write_run_warnings_v1", "pineforge.h", "yes"], runtime)
        self.assertIn(
            ["strategy_set_aux_security_feed_borrowed_v1", "pineforge.h", "yes"], runtime)
        self.assertIn(["strategy_set_chart_bars", "pineforge.h", "yes"], runtime)
        self.assertIn(
            ["strategy_set_account_currency_fx_scalar", "pineforge.h", "yes"], runtime)
        self.assertIn(["strategy_set_currency_rate_series", "pineforge.h", "yes"], runtime)
        self.assertIn(["strategy_release_run_results_v1", "pineforge.h", "yes"], runtime)
        self.assertIn(
            ["strategy_set_scratch_live_order_ids_limit_v1", "pineforge.h", "yes"], runtime)
        self.assertIn(["pf_ta_lookback_limit_set_checked", "pineforge.h", "yes"], runtime)
        self.assertIn(["strategy_set_syminfo_tick_table", "pineforge.h", "yes"], runtime)
        self.assertIn(
            ["strategy_closed_trade_entry_comment", "pineforge.h", "yes"], runtime)
        yes_count = sum(row[2] == "yes" for row in runtime)
        # expectation corrected: 111 -> 112, because c_abi.cpp implements
        # strategy_set_aux_security_finer_feed (#1339).
        # expectation corrected: 116 -> 117, because the runtime also defines
        # strategy_memory_plan_v1 (memory_plan.h: "The runtime supplies the definition.").
        # expectation corrected: 117 -> 118, because the runtime also defines
        # strategy_write_run_warnings_v1, declared in pineforge.h.
        # expectation corrected: 118 -> 120, because c_abi.cpp implements the
        # setters of the bounds of arrays and matrices.
        # expectation corrected: 120 -> 121, because the runtime also defines
        # strategy_set_aux_security_feed_borrowed_v1, declared in pineforge.h.
        # expectation corrected: 121 -> 122, because the runtime also defines
        # pf_bar_csv_read_v1 (bar_csv.h: "The runtime supplies the definition.").
        # expectation corrected: 122 -> 123, because the runtime also defines
        # pf_report_rows_take_v1, declared in report_sink.h.
        # expectation corrected: 123 -> 124, because the runtime also defines
        # strategy_set_currency_rate_series, declared in pineforge.h.
        # expectation corrected: 124 -> 125, because the runtime also defines
        # strategy_set_chart_bars, declared in pineforge.h.
        # expectation corrected: 125 -> 127, because the runtime also defines
        # pf_heap_files_v1 and pf_heap_files_own_limit_v1, declared in memory_plan.h.
        # Each runtime definition gets one yes row.
        self.assertEqual(yes_count, 127)
        self.assertEqual(yes_count, len(implemented_names))
        for symbol, header, _ in runtime + native:
            with self.subTest(symbol=symbol, header=header):
                self.assertIn(symbol, (include_dir / header).read_text(encoding="utf-8"))

        native_names = source_symbols(include_dir / "native_c_api.h")
        native_implementations = source_symbols(ROOT / "src" / "native_c_host.cpp")
        # expectation corrected: 43 -> 44 (both counts), because
        # strategy_native_mark_report_point_v1 joins them
        # (docs/pages/abi-stability.md:232).
        # expectation corrected: 44 -> 45 (both counts), because
        # strategy_native_reprice_v1 joins them (the same place).
        # expectation corrected: 45 -> 46 (both counts), because
        # strategy_native_margin_call_v1 is back, as in 1.16.0.
        self.assertEqual(len(native_names), 46)
        self.assertEqual(len(native_implementations), 46)
        self.assertEqual(set(native_names), set(native_implementations))
        self.assertTrue(set(native_names).isdisjoint(implemented))
        self.assertEqual(native, sorted(
            [symbol, "native_c_api.h", "yes" if symbol in implemented else "no"]
            for symbol in native_names
        ))
        self.assertEqual(len(native), len(native_names))
        lines = output.decode("utf-8").splitlines()
        self.assertIn(
            f"# native_c_api_declarations={len(native)} "
            f"native_c_api_implementations={len(native_implementations)}",
            lines,
        )
        self.assertEqual(
            lines[-2],
            f"# runtime_declarations={len(runtime)} runtime_implementations={yes_count} "
            f"native_c_api_declarations={len(native)}",
        )

    def test_two_runs_are_byte_identical(self) -> None:
        self.assertEqual(self.successful_output(), self.successful_output())

    def test_sha256_covers_every_preceding_byte(self) -> None:
        output = self.successful_output()
        body, marker, digest = output.rpartition(b"# sha256=")
        self.assertEqual(marker, b"# sha256=")
        self.assertEqual(output.count(marker), 1)
        self.assertEqual(digest, hashlib.sha256(body).hexdigest().encode("ascii") + b"\n")

    def test_report_modes_comment_matches_the_program(self) -> None:
        source = (ROOT / "docker" / "run_json.py").read_text(encoding="utf-8")
        options = {
            node.args[0].value for node in ast.walk(ast.parse(source))
            if isinstance(node, ast.Call)
            and isinstance(node.func, ast.Attribute)
            and node.func.attr == "add_argument"
            and node.args
            and isinstance(node.args[0], ast.Constant)
        }
        self.assertIn("--metrics-only", options)
        # The program has no option that asks for another report mode.
        self.assertNotIn("--report-mode", options)
        self.assertIn(
            "# report modes: FULL only through the C ABI/CLI",
            self.successful_output().decode("utf-8").splitlines(),
        )

    def test_report_mode_is_not_an_emitter_option(self) -> None:
        result = self.run_emitter("--report-mode", "FULL")
        self.assertEqual(result.returncode, 2)
        self.assertEqual(result.stdout, b"")
        self.assertIn(b"unrecognized arguments", result.stderr)

    def test_output_file_and_forced_replacement_match_stdout(self) -> None:
        expected = self.successful_output()
        with tempfile.TemporaryDirectory() as directory:
            output = Path(directory) / "inventory.tsv"
            result = self.run_emitter("--output", str(output))
            self.assertEqual(result.returncode, 0, result.stderr.decode())
            self.assertEqual(result.stdout, b"")
            self.assertEqual(output.read_bytes(), expected)
            self.assertEqual(set(Path(directory).iterdir()), {output})

            output.write_bytes(b"old inventory")
            result = self.run_emitter("--output", str(output), "--force")
            self.assertEqual(result.returncode, 0, result.stderr.decode())
            self.assertEqual(result.stdout, b"")
            self.assertEqual(output.read_bytes(), expected)
            self.assertEqual(set(Path(directory).iterdir()), {output})

    def test_existing_output_is_unchanged_without_force(self) -> None:
        with tempfile.TemporaryDirectory() as directory:
            output = Path(directory) / "inventory.tsv"
            sentinel = b"preexisting artifact\x00\r\n"
            output.write_bytes(sentinel)
            result = self.run_emitter("--output", str(output))
            self.assertEqual(result.returncode, 1)
            self.assertEqual(result.stdout, b"")
            self.assertIn(b"--force", result.stderr)
            self.assertEqual(output.read_bytes(), sentinel)
            self.assertEqual(set(Path(directory).iterdir()), {output})

    def test_removed_declaration_emits_nothing(self) -> None:
        root = self.copy_inputs()
        header = root / "include" / "pineforge" / "pineforge.h"
        before = source_symbols(header)
        text = header.read_text(encoding="utf-8")
        declaration = "PF_API int pf_abi_version(void);\n"
        self.assertEqual(text.count(declaration), 1)
        header.write_text(text.replace(declaration, "", 1), encoding="utf-8")
        self.assertEqual(len(source_symbols(header)), len(before) - 1)
        self.assert_declaration_rejected(root)

    def test_extra_declaration_emits_nothing(self) -> None:
        root = self.copy_inputs()
        header = root / "include" / "pineforge" / "pineforge.h"
        before = source_symbols(header)
        header.write_text(
            header.read_text(encoding="utf-8")
            + "\nPF_API int export_list_unexpected_declaration(void);\n",
            encoding="utf-8",
        )
        self.assertEqual(len(source_symbols(header)), len(before) + 1)
        self.assert_declaration_rejected(root)

    def test_missing_input_preserves_checker_exit_code(self) -> None:
        root = self.copy_inputs()
        (root / "src" / "c_abi.cpp").unlink()
        result = self.run_emitter(root=root)
        self.assertEqual(result.returncode, 2, result.stderr.decode())
        self.assertEqual(result.stdout, b"")
        self.assertIn(b"check_c_abi_runtime: missing", result.stderr)


if __name__ == "__main__":
    unittest.main(verbosity=2)
