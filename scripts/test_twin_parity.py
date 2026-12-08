#!/usr/bin/env python3
"""Mutation controls for the repo-local, literal-aware A29 parity guard."""
from __future__ import annotations

from pathlib import Path
import contextlib
import io
import os
import subprocess
import sys
import tempfile
import unittest
from unittest import mock

import check_twin_parity as checker


BASE = '''#define CHECK(x) do {} while (0)
void test() {
    CHECK(alpha(1));
    CHECK_NEAR(beta(2), 3, 0.1);
}
'''


class TwinParity(unittest.TestCase):
    def fixture(self, twin: str, ledger_rows: str,
                base: str = BASE) -> tuple[Path, Path, Path]:
        temporary = tempfile.TemporaryDirectory(prefix="pf-twin-parity-")
        self.addCleanup(temporary.cleanup)
        root = Path(temporary.name) / "repo"
        tests = root / "tests"
        tests.mkdir(parents=True)
        (tests / "test_case_l4d.cpp").write_text(twin)
        inventory = tests / "inventory.json"
        inventory.write_text(
            '{"base":"' + checker.BASE + '","removed":["test_case"],'
            '"families":{"fixture":["test_case"]}}\n')
        ledger = tests / "ledger.md"
        ledger.write_text(
            checker.APPENDIX_HEADING + "\n\n" + checker.TABLE_HEADING + "\n"
            + "| --- | --- | --- | --- |\n" + ledger_rows)
        return root, inventory, ledger

    def check(self, twin: str, ledger_rows: str = "", base: str = BASE):
        root, inventory, ledger = self.fixture(twin, ledger_rows, base)
        return checker.check_inventory(
            root=root, inventory=inventory, ledger=ledger,
            base_reader=lambda _: base, names=["test_case"])

    def test_pinned_family_can_skip_only_without_the_overlay(self):
        root, inventory, ledger = self.fixture(BASE, "")
        twin = root / "tests/test_case_l4d.cpp"
        base = root / "tests/test_case.cpp"
        (root / "tests/private_fixture_rows.txt").write_text("test_case_l4d\n")
        pin = "d1" * 20

        def compare():
            return checker.check_inventory(root=root, inventory=inventory, ledger=ledger,
                                           base_reader=lambda _: BASE, names=["test_case"])

        for missing in (base, twin):
            with self.subTest(missing=missing.name):
                if missing == twin:
                    twin.unlink()
                    base.write_text(BASE)
                with mock.patch.dict(os.environ, {"PINEFORGE_PRIVATE_FIXTURES": ""}):
                    self.assertEqual(compare()["skipped"], 1)
                with mock.patch.dict(os.environ, {"PINEFORGE_PRIVATE_FIXTURES": pin}):
                    with self.assertRaises(checker.ParityError) as caught:
                        compare()
                    self.assertIn(pin, str(caught.exception))
                    self.assertIn("tests/" + missing.name, str(caught.exception))
        twin.write_text(BASE)
        with mock.patch.dict(os.environ, {"PINEFORGE_PRIVATE_FIXTURES": pin}):
            self.assertEqual(compare()["matched"], 2)

    def test_pinned_family_missing_local_include_skips_without_overlay(self) -> None:
        twin_src = (
            '#include "missing_fixture.hpp"\n'
            'void test() { CHECK(alpha(1)); CHECK_NEAR(beta(2), 3, 0.1); }\n'
        )
        root, inventory, ledger = self.fixture(twin_src, "")
        (root / "tests/test_case.cpp").write_text(BASE)
        for pinned_row in ("test_case_l4d", "test_case"):
            with self.subTest(pinned_row=pinned_row):
                (root / "tests/private_fixture_rows.txt").write_text(pinned_row + "\n")
                stderr = io.StringIO()
                with mock.patch.dict(os.environ, {"PINEFORGE_PRIVATE_FIXTURES": ""}), \
                        contextlib.redirect_stderr(stderr):
                    result = checker.check_inventory(
                        root=root, inventory=inventory, ledger=ledger,
                        base_reader=lambda _: BASE, names=["test_case"])
                self.assertEqual(result["skipped"], 1)
                self.assertIn(
                    "private fixtures not present: tests/missing_fixture.hpp "
                    "(family test_case)",
                    stderr.getvalue(),
                )

    def test_unpinned_family_missing_local_include_raises(self) -> None:
        twin_src = (
            '#include "missing_fixture.hpp"\n'
            'void test() { CHECK(alpha(1)); CHECK_NEAR(beta(2), 3, 0.1); }\n'
        )
        root, inventory, ledger = self.fixture(twin_src, "")
        (root / "tests/test_case.cpp").write_text(BASE)
        for pin_contents in (None, "other_family_l4d\n"):
            with self.subTest(pin_contents=pin_contents):
                if pin_contents is not None:
                    (root / "tests/private_fixture_rows.txt").write_text(pin_contents)
                with mock.patch.dict(os.environ, {"PINEFORGE_PRIVATE_FIXTURES": ""}):
                    with self.assertRaises(checker.ParityError) as caught:
                        checker.check_inventory(
                            root=root, inventory=inventory, ledger=ledger,
                            base_reader=lambda _: BASE, names=["test_case"])
                message = str(caught.exception)
                self.assertIn("tests/test_case_l4d.cpp", message)
                self.assertIn("missing_fixture.hpp", message)

    def test_pinned_family_missing_local_include_raises_with_overlay(self) -> None:
        twin_src = (
            '#include "missing_fixture.hpp"\n'
            'void test() { CHECK(alpha(1)); CHECK_NEAR(beta(2), 3, 0.1); }\n'
        )
        root, inventory, ledger = self.fixture(twin_src, "")
        (root / "tests/test_case.cpp").write_text(BASE)
        (root / "tests/private_fixture_rows.txt").write_text("test_case_l4d\n")
        pin = "d1" * 20
        with mock.patch.dict(os.environ, {"PINEFORGE_PRIVATE_FIXTURES": pin}):
            with self.assertRaises(checker.ParityError) as caught:
                checker.check_inventory(
                    root=root, inventory=inventory, ledger=ledger,
                    base_reader=lambda _: BASE, names=["test_case"])
        message = str(caught.exception)
        self.assertIn(pin, message)
        self.assertIn("tests/missing_fixture.hpp", message)
        (root / "tests/missing_fixture.hpp").write_text("// overlay header\n")
        with mock.patch.dict(os.environ, {"PINEFORGE_PRIVATE_FIXTURES": pin}):
            result = checker.check_inventory(
                root=root, inventory=inventory, ledger=ledger,
                base_reader=lambda _: BASE, names=["test_case"])
        self.assertEqual(result["skipped"], 0)
        self.assertEqual(result["matched"], 2)

    def test_literal_twin_and_exact_ledger_cover_base(self) -> None:
        result = self.check(
            '#define CHECK(x) do {} while (0)\n'
            'void test() { CHECK(alpha(1)); CHECK(extra_public_fact()); }\n',
            '| tests/test_case.cpp:4 | CHECK_NEAR(beta(2), 3, 0.1) | '
            'owner-private fixture | tests/test_case_l4d.cpp:2 public beta receipt |\n')
        self.assertEqual(result, {
            "tests": 1, "skipped": 0, "base": 2, "matched": 1, "ledgered": 1,
            "rewritten": 0, "extra": 1})

    def test_same_count_check_true_mutation_is_rejected(self) -> None:
        with self.assertRaisesRegex(checker.ParityError,
                                    r"tautological.*CHECK\(true\)"):
            self.check(
                '#define CHECK(x) do {} while (0)\n'
                'void test() { CHECK(true); CHECK_NEAR(beta(2), 3, 0.1); }\n')

    def test_require_and_assert_are_obligations(self) -> None:
        base = '''#include <cassert>
#define REQUIRE(x) do {} while (0)
void test() { REQUIRE(identity == 41); assert(created_seq == 7); }
'''
        result = self.check(
            '#include <cassert>\n#define REQUIRE(x) do {} while (0)\n'
            'void test() { REQUIRE(identity == 41); assert(created_seq == 7); }\n',
            base=base)
        self.assertEqual(result["base"], 2)
        self.assertEqual(result["matched"], 2)

    def test_dropped_require_is_rejected(self) -> None:
        base = '#define REQUIRE(x) do {} while (0)\nvoid test() { REQUIRE(identity == 41); }\n'
        with self.assertRaisesRegex(checker.ParityError,
                                    r"REQUIRE\(identity == 41\)"):
            self.check('#define REQUIRE(x) do {} while (0)\nvoid test() {}\n', base=base)

    def test_counted_owner_range_accounts_only_unmatched_rows(self) -> None:
        base = '''#define CHECK(x) do {} while (0)
void test() {
    CHECK(owner_private_a());
    CHECK(owner_private_b());
    CHECK(public_result());
}
'''
        result = self.check(
            '#define CHECK(x) do {} while (0)\n'
            'void test() { CHECK(public_result()); }\n',
            '| tests/test_case.cpp:3-4 | 2 CHECKs | retired owner helper | '
            'no public projection | tests/test_case_l4d.cpp:2 public result |\n',
            base=base)
        self.assertEqual(result, {
            "tests": 1, "skipped": 0, "base": 3, "matched": 1, "ledgered": 2,
            "rewritten": 0, "extra": 0})

    def test_range_count_cannot_exceed_source_rows(self) -> None:
        with self.assertRaisesRegex(checker.ParityError,
                                    "requires 3 unmatched.*found only 1"):
            self.check(
                '#define CHECK(x) do {} while (0)\n'
                'void test() { CHECK(alpha(1)); }\n',
                '| tests/test_case.cpp:3-4 | 3 CHECKs | retired owner helper | '
                'no public projection | tests/test_case_l4d.cpp:2 public result |\n')

    def test_scanner_ignores_strings_and_cpp_digit_separators(self) -> None:
        source = '''void test() {
            const char* message = "this is not CHECK(fake)";
            CHECK(value == 60'000LL);
            REQUIRE_EQ("CHECK(inside argument)", value);
        }\n'''
        assertions = checker.extract_assertions(source, "tests/test_case.cpp")
        self.assertEqual([item.text for item in assertions], [
            "CHECK(value == 60'000LL)",
            'REQUIRE_EQ("CHECK(inside argument)", value)',
        ])

    def test_macro_definitions_are_not_assertions(self) -> None:
        assertions = checker.extract_assertions(
            '#define CHECK(x) do { if (!(x)) abort(); } while (0)\n',
            "tests/test_case.cpp")
        self.assertEqual(assertions, [])

    def test_missing_covering_line_is_rejected(self) -> None:
        with self.assertRaisesRegex(checker.ParityError, "covering line has no assertion"):
            self.check(
                '#define CHECK(x) do {} while (0)\nvoid test() { CHECK(alpha(1)); }\n',
                '| tests/test_case.cpp:4 | CHECK_NEAR(beta(2), 3, 0.1) | '
                'owner-private | tests/test_case_l4d.cpp:99 public row |\n')

    def test_obvious_tautology_is_rejected_even_when_extra(self) -> None:
        with self.assertRaisesRegex(checker.ParityError, "tautological"):
            self.check(
                '#define CHECK(x) do {} while (0)\n'
                'void test() { CHECK(alpha(1)); CHECK_NEAR(beta(2), 3, 0.1); '
                'CHECK(value == value); }\n')

    def test_default_checker_runs_outside_repository_cwd(self) -> None:
        script = Path(__file__).with_name("check_twin_parity.py")
        with tempfile.TemporaryDirectory(prefix="pf-twin-cwd-") as directory:
            result = subprocess.run(
                [sys.executable, str(script), "--name", "test_aux_security_feed"],
                cwd=directory, text=True, capture_output=True,
                env={key: value for key, value in os.environ.items()
                     if key != "PINEFORGE_R4D_EV"})
        self.assertEqual(result.returncode, 0, result.stdout + result.stderr)
        self.assertNotIn("not a git repository", result.stdout + result.stderr)

    def test_local_include_forwarder_extracts_included_assertions(self) -> None:
        with tempfile.TemporaryDirectory(prefix="pf-twin-include-") as directory:
            root = Path(directory)
            target = root / "test_target.cpp"
            target.write_text(
                '#define CHECK(x) do {} while (0)\n'
                'void test() {\n'
                '    CHECK(first == 1);\n'
                '    CHECK(second == 2);\n'
                '    REQUIRE(third == 3);\n'
                '}\n')
            forwarder = root / "test_forwarder.cpp"
            forwarder.write_text('#include "test_target.cpp"\n')
            assertions = checker.extract_assertions(
                forwarder.read_text(), str(forwarder))
        self.assertEqual(len(assertions), 3)
        self.assertEqual([item.text for item in assertions], [
            "CHECK(first == 1)",
            "CHECK(second == 2)",
            "REQUIRE(third == 3)",
        ])
        self.assertTrue(all(item.path == str(target) for item in assertions))

    def test_non_local_includes_are_not_followed(self) -> None:
        with tempfile.TemporaryDirectory(prefix="pf-twin-nonlocal-") as directory:
            outer = Path(directory)
            local_dir = outer / "tests"
            subdir = local_dir / "sub"
            sibling = outer / "sibling"
            subdir.mkdir(parents=True)
            sibling.mkdir(parents=True)
            (local_dir / "angle_target.cpp").write_text(
                "void a() { CHECK(angle_only == 1); }\n")
            (subdir / "nested_target.cpp").write_text(
                "void b() { CHECK(nested_only == 2); }\n")
            (sibling / "outside_target.cpp").write_text(
                "void c() { CHECK(outside_only == 3); }\n")
            abs_target = outer / "abs_target.cpp"
            abs_target.write_text("void d() { CHECK(abs_only == 4); }\n")
            source = local_dir / "test_nonlocal.cpp"
            source.write_text(
                '#include <angle_target.cpp>\n'
                f'#include "{abs_target}"\n'
                '#include "sub/nested_target.cpp"\n'
                '#include "../sibling/outside_target.cpp"\n'
                'void test() { CHECK(own_fact == 7); }\n')
            self.assertIsNone(
                checker._resolve_local_include(local_dir, str(abs_target)))
            self.assertIsNone(
                checker._resolve_local_include(local_dir, "sub/missing_nested.cpp"))
            self.assertIsNone(
                checker._resolve_local_include(local_dir, "../sibling/missing_outside.cpp"))
            assertions = checker.extract_assertions(
                source.read_text(), str(source))
        self.assertEqual([item.text for item in assertions],
                         ["CHECK(own_fact == 7)"])

    def test_missing_local_include_is_rejected(self) -> None:
        with tempfile.TemporaryDirectory(prefix="pf-twin-missing-") as directory:
            local_dir = Path(directory) / "tests"
            local_dir.mkdir(parents=True)
            source = local_dir / "test_nonlocal.cpp"
            source.write_text(
                '#include "missing_local.cpp"\n'
                'void test() { CHECK(own_fact == 7); }\n')
            with self.assertRaises(checker.ParityError) as caught:
                checker.extract_assertions(source.read_text(), str(source))
        message = str(caught.exception)
        self.assertIn(str(source), message)
        self.assertIn("missing_local.cpp", message)

    def test_self_and_mutual_local_includes_terminate_once(self) -> None:
        with tempfile.TemporaryDirectory(prefix="pf-twin-cycle-") as directory:
            root = Path(directory)
            self_file = root / "test_self.cpp"
            self_file.write_text(
                '#include "test_self.cpp"\n'
                'void test() { CHECK(self_once == 1); }\n')
            self_assertions = checker.extract_assertions(
                self_file.read_text(), str(self_file))

            file_a = root / "test_mutual_a.cpp"
            file_b = root / "test_mutual_b.cpp"
            file_a.write_text(
                '#include "test_mutual_b.cpp"\n'
                'void a() { CHECK(from_a == 1); }\n')
            file_b.write_text(
                '#include "test_mutual_a.cpp"\n'
                'void b() { CHECK(from_b == 2); }\n')
            mutual_assertions = checker.extract_assertions(
                file_a.read_text(), str(file_a))
        self.assertEqual([item.text for item in self_assertions],
                         ["CHECK(self_once == 1)"])
        self.assertEqual([item.text for item in mutual_assertions],
                         ["CHECK(from_b == 2)", "CHECK(from_a == 1)"])
        self.assertEqual([item.path for item in mutual_assertions],
                         [str(file_b), str(file_a)])

    def test_live_pending_order_mirror_matches_included_target_on_real_tree(
            self) -> None:
        mirror_rel = "tests/test_live_pending_order_mirror.cpp"
        native_rel = "tests/test_native_l4c_pending_mirror.cpp"
        mirror_assertions = checker.extract_assertions(
            (checker.ROOT / mirror_rel).read_text(), mirror_rel)
        native_assertions = checker.extract_assertions(
            (checker.ROOT / native_rel).read_text(), native_rel)
        self.assertGreater(len(native_assertions), 0)
        self.assertEqual(len(mirror_assertions), len(native_assertions))
        self.assertEqual([item.text for item in mirror_assertions],
                         [item.text for item in native_assertions])
        self.assertTrue(
            all(item.path == native_rel for item in mirror_assertions))
        manifest = checker.load_base_manifest(checker.BASE_MANIFEST)
        self.assertEqual(len(manifest["test_live_pending_order_mirror"]), 73)

    def test_included_assertion_keeps_included_path_on_line_collision(self) -> None:
        with tempfile.TemporaryDirectory(prefix="pf-twin-path-") as directory:
            root = Path(directory)
            header = root / "shared_helper.hpp"
            header.write_text(
                "// line 1 in header\n"
                "void helper() { CHECK(from_header == 1); }\n")
            includer = root / "test_includer.cpp"
            includer.write_text(
                '#include "shared_helper.hpp"\n'
                "void test() { CHECK(from_includer == 2); }\n")
            assertions = checker.extract_assertions(
                includer.read_text(), str(includer))
        includer_line_2 = [
            item for item in assertions
            if item.path == str(includer) and item.line == 2
        ]
        header_line_2 = [
            item for item in assertions
            if item.path == str(header) and item.line == 2
        ]
        self.assertEqual([item.text for item in includer_line_2],
                         ["CHECK(from_includer == 2)"])
        self.assertEqual([item.text for item in header_line_2],
                         ["CHECK(from_header == 1)"])

    def test_covering_row_and_range_ledger_ignore_included_line_numbers(
            self) -> None:
        root, inventory, ledger = self.fixture(
            '#include "shared_helper.hpp"\n'
            'void empty_line_two() {}\n'
            'void test() { CHECK(alpha(1)); }\n',
            '| tests/test_case.cpp:4 | CHECK_NEAR(beta(2), 3, 0.1) | '
            'owner-private | tests/test_case_l4d.cpp:2 included line |\n')
        (root / "tests/shared_helper.hpp").write_text(
            "// line 1\n"
            "void helper() { CHECK(from_header(9)); }\n")
        with self.assertRaisesRegex(checker.ParityError,
                                    "covering line has no assertion"):
            checker.check_inventory(
                root=root, inventory=inventory, ledger=ledger,
                base_reader=lambda _: BASE, names=["test_case"])

        base_with_include = (
            '#include "shared_helper.hpp"\n'
            'void test() { CHECK(owner_private_a()); }\n')
        root2, inventory2, ledger2 = self.fixture(
            'void test() { CHECK(from_header(9)); }\n',
            '| tests/test_case.cpp:2-2 | 2 CHECKs | retired owner helper | '
            'no public projection | tests/test_case_l4d.cpp:1 public row |\n',
            base=base_with_include)
        (root2 / "tests/shared_helper.hpp").write_text(
            "// line 1\n"
            "void helper() { CHECK(from_header(9)); }\n")
        with self.assertRaisesRegex(checker.ParityError,
                                    "requires 2 unmatched.*found only 1"):
            checker.check_inventory(
                root=root2, inventory=inventory2, ledger=ledger2,
                base_reader=lambda _: base_with_include, names=["test_case"])

    def public_references(self, rows: str, *, present: tuple[str, ...] = (),
                          absent: tuple[str, ...] = (), overlay: str = "") -> int:
        root, _, ledger = self.fixture(BASE, rows)
        for name in present:
            (root / "tests" / name).write_text(BASE)
        for name in absent:
            (root / "tests" / name).unlink()
        with mock.patch.dict(os.environ, {"PINEFORGE_PRIVATE_FIXTURES": overlay}):
            return checker.check_public_references(root=root, ledger=ledger)

    def test_absent_named_file_requires_a_not_public_statement(self) -> None:
        row = ('| tests/test_case.cpp:4 | CHECK_NEAR(beta(2), 3, 0.1) | owner-private{} | '
               'tests/test_case_l4d.cpp:3 public alpha receipt |\n')
        with self.assertRaisesRegex(checker.ParityError,
                                    r"names tests/test_case\.cpp, which is absent"):
            self.public_references(row.format(""))
        stated = row.format("; tests/test_case.cpp is not in the public tree")
        self.assertEqual(self.public_references(stated), 1)
        with self.assertRaisesRegex(checker.ParityError,
                                    r"names tests/test_case_l4d\.cpp, which is absent"):
            self.public_references(stated, absent=("test_case_l4d.cpp",))
        self.assertEqual(self.public_references(row.format(""), present=("test_case.cpp",)), 0)

    def test_not_public_statement_must_be_true_without_the_overlay(self) -> None:
        row = ('| tests/test_case.cpp:4 | CHECK_NEAR(beta(2), 3, 0.1) | owner-private; '
               '{} is not in the public tree | tests/test_case_l4d.cpp:3 public receipt |\n')
        with self.assertRaisesRegex(checker.ParityError, "but the file is present"):
            self.public_references(row.format("tests/test_case.cpp"), present=("test_case.cpp",))
        self.assertEqual(self.public_references(row.format("tests/test_case.cpp"),
                                                present=("test_case.cpp",), overlay="d1" * 20), 1)
        with self.assertRaisesRegex(checker.ParityError, "does not name it"):
            self.public_references(row.format("tests/test_other.cpp"), present=("test_case.cpp",))

    def test_real_ledger_states_every_absent_file(self) -> None:
        self.assertEqual(checker.check_public_references(), 8)

    def test_row_outside_the_inventory_must_be_marked_documentation_only(self) -> None:
        row = ('| tests/test_other.cpp:4 | CHECK(gamma(3)) | owner-private{} | '
               'tests/test_case_l4d.cpp:{} public receipt |\n')
        with self.assertRaisesRegex(checker.ParityError, "outside the twin inventory"):
            self.check(BASE, row.format("", 3))
        mark = "; " + checker.DOCUMENTATION_ONLY
        self.assertEqual(self.check(BASE, row.format(mark, 3))["ledgered"], 0)
        with self.assertRaisesRegex(checker.ParityError, "covering line has no assertion"):
            self.check(BASE, row.format(mark, 2))
        with self.assertRaisesRegex(checker.ParityError, "but its family is checked"):
            self.check(BASE, '| tests/test_case.cpp:4 | CHECK_NEAR(beta(2), 3, 0.1) | '
                       'owner-private' + mark + ' | tests/test_case_l4d.cpp:3 public row |\n')

    def test_real_ledger_marks_rows_outside_the_inventory(self) -> None:
        rows, ranges = checker.read_appendix(checker.LEDGER)
        checkable = set(checker.inventory_names(checker.INVENTORY))
        marked = [row.location for row in [*rows.values(), *ranges.values()]
                  if checker.DOCUMENTATION_ONLY in row.reason]
        self.assertEqual(len(marked), 4)
        self.assertTrue(all(location.rsplit(":", 1)[0][6:-4] not in checkable
                            for location in marked))


if __name__ == "__main__":
    unittest.main()
