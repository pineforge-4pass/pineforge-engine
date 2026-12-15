#!/usr/bin/env python3
"""Mutation controls for the repo-local, literal-aware A29 parity guard."""
from __future__ import annotations

from pathlib import Path
import contextlib
import hashlib
import io
import json
import os
import subprocess
import sys
import tempfile
import unittest
from unittest import mock

import check_twin_parity as checker
import update_twin_parity_fixtures as fixture_tool
from check_private_fixture_reads import load_removed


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
        (tests / "private_fixture_paths.txt").write_text(
            "D tests/invented_private\nF tests/invented_private/helper.hpp\n")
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

    def test_fixture_refresh_follows_the_cited_assertion(self) -> None:
        revision = "a" * 40
        case = "tests/test_case_l4d.cpp"
        identity = "tests/test_pending_order_identity_l4d.cpp"
        key = "tests/test_pending_order_identity.cpp:93-463"
        before = "void test() {\n    CHECK(other);\n    CHECK(kept);\n    CHECK(moved);\n}\n"
        current = before.replace("    CHECK(moved);", "\n\n\n    CHECK(moved);")
        root, inventory, ledger = self.fixture(
            current,
            f"| tests/test_case.cpp:1 | CHECK(a) | hidden | {case}:3 kept; {case}:4 moved |\n"
            f"\n{checker.RANGE_TABLE_HEADING}\n"
            f"| {key} | 97 CHECKs | old group | hidden | {identity}:2 gone; {identity}:3 twice |\n")
        (root / identity).write_text(
            "void test() {\n\n\n    REQUIRE(extra);\n    REQUIRE(twice);\n    REQUIRE(twice);\n}\n")
        inventory.write_text('{"removed": []}')
        ledger.write_text(f"Evidence for base `{revision}`.\n\n" + ledger.read_text())
        git_output = {
            ("rev-parse", checker.BASE + "^{tree}"): "0" * 40,
            ("show", f"{revision}:{case}"): before,
            ("show", f"{revision}:{identity}"): (
                "void test() {\n    REQUIRE(gone);\n    REQUIRE(twice);\n}\n"),
        }
        written_inventory = root / "tests/twin_parity_inventory.json"
        written_ledger = root / "tests/twin_parity_ledger.md"
        outputs = (written_inventory, written_ledger, root / "tests/twin_parity_base.json")

        def refresh(source_inventory: Path, source_ledger: Path) -> tuple[int, str]:
            argv = ["fixture_tool", "--inventory", str(source_inventory),
                    "--ledger", str(source_ledger)]
            errors = io.StringIO()
            fake_git = mock.Mock(side_effect=lambda *args: git_output[args])
            with mock.patch.object(fixture_tool, "ROOT", root), \
                    mock.patch.object(fixture_tool, "git", fake_git), \
                    mock.patch.object(sys, "argv", argv), contextlib.redirect_stderr(errors):
                status = fixture_tool.main()
            return status, errors.getvalue()

        status, errors = refresh(inventory, ledger)
        written = written_ledger.read_text()
        for citation in (f"{case}:3 kept", f"{case}:7 moved",
                         f"{identity}:2 gone", f"{identity}:3 twice"):
            with self.subTest(citation=citation):
                self.assertIn(citation, written)
        self.assertEqual(written.count(key), 1)
        self.assertNotIn("old group", written)
        self.assertNotEqual(status, 0)
        self.assertIn(f"{identity}:2: 0 matches at HEAD for REQUIRE(gone)", errors)
        self.assertIn(f"{identity}:3: 2 matches at HEAD for REQUIRE(twice)", errors)
        self.assertNotIn(case, errors)
        first = [path.read_bytes() for path in outputs]
        self.assertEqual(refresh(written_inventory, written_ledger), (status, errors))
        self.assertEqual([path.read_bytes() for path in outputs], first)

    def test_refresh_repairs_a_doubled_range_using_the_manifest_base(self) -> None:
        revision = "b" * 40
        identity = "tests/test_pending_order_identity_l4d.cpp"
        key = "tests/test_pending_order_identity.cpp:93-463"
        root, _, ledger = self.fixture(
            BASE, f"\n{checker.RANGE_TABLE_HEADING}\n"
            f"| {key} | 97 CHECKs | group | hidden | {identity}:1 original |\n"
            f"| {key} | 97 CHECKs | group | hidden | {identity}:2 appended |\n")
        (root / identity).write_text("\nREQUIRE(other);\nREQUIRE(place);\nREQUIRE(fill);\n")
        (root / "tests/twin_parity_base.json").write_text(json.dumps({"base": revision}))
        with mock.patch.object(fixture_tool, "ROOT", root), \
                mock.patch.object(fixture_tool, "git", return_value="REQUIRE(place);\n") as git:
            written = fixture_tool.refresh_ledger(ledger.read_text())
        git.assert_called_once_with("show", f"{revision}:{identity}")
        self.assertEqual(written.count(key), 1)
        self.assertIn(f"{identity}:3 original", written)

    def test_fixture_refresh_keeps_every_observable_rewrite(self) -> None:
        root, inventory, ledger = self.fixture(BASE, "")
        names = [f"test_invented_rewrite_{index:02d}" for index in range(1, 24)]
        entries = {}
        expected = {}
        git_output = {("rev-parse", checker.BASE + "^{tree}"): "0" * 40}
        for index, name in enumerate(names, 1):
            base_count = 1 + index % 3
            base_calls = " ".join(f"CHECK(before == {row});" for row in range(base_count))
            git_output["show", f"{checker.BASE}:tests/{name}.cpp"] = (
                f"void test() {{ {base_calls} }}\n")
            twin_name = f"{name}_l4d.cpp"
            calls = [f"CHECK(value == {index})"]
            if index % 2:
                calls.append(f"REQUIRE(sequence == {index + 1})")
            source = "void test() {\n    " + ";\n    ".join(calls) + ";\n}\n"
            (root / "tests" / twin_name).write_text(source)
            reason = f"  Invented reason {index}.\n  Keep these spaces. "
            entries[name] = {
                "twin": "stale.cpp",
                "baseAssertions": 10,
                "twinAssertions": 11,
                "twinAssertionSha256": "0" * 64,
                "reason": reason,
            }
            expected[name] = {
                "twin": twin_name,
                "baseAssertions": base_count,
                "twinAssertions": len(calls),
                "twinAssertionSha256": hashlib.sha256(
                    ("\n".join(calls) + "\n").encode()).hexdigest(),
                "reason": reason,
            }
        inventory.write_text(json.dumps({"removed": names, "observableRewrites": entries}))

        def fake_git(*args: str) -> str:
            return git_output[args]

        # Give the base tool a fixed map made only of invented names. Both runs
        # carry it, so a tool that rebuilds the entries from that map instead of
        # from the inventory it reads keeps only those twenty, with its reason.
        legacy_map = {name: "Old invented reason." for name in names[:20]}

        def run_tool(inventory_path: Path, ledger_path: Path) -> None:
            argv = ["fixture_tool", "--inventory", str(inventory_path),
                    "--ledger", str(ledger_path)]
            with mock.patch.object(fixture_tool, "ROOT", root), \
                    mock.patch.object(fixture_tool, "git", side_effect=fake_git), \
                    mock.patch.object(fixture_tool, "assertion_lines", return_value=[1, 2, 3]), \
                    mock.patch.object(fixture_tool, "OBSERVABLE_REWRITES", legacy_map,
                                      create=True), \
                    mock.patch.object(sys, "argv", argv):
                fixture_tool.main()

        def identity_rows(path: Path) -> int:
            return sum(
                line.startswith("| tests/test_pending_order_identity.cpp:")
                for line in path.read_text().splitlines()
            )

        written_inventory = root / "tests/twin_parity_inventory.json"
        written_base = root / "tests/twin_parity_base.json"
        written_ledger = root / "tests/twin_parity_ledger.md"

        # The round trip goes through the tool's own entry point, main(); the
        # expected entries are computed above from the invented twins.
        run_tool(inventory, ledger)
        rewrites = json.loads(written_inventory.read_text())["observableRewrites"]
        print("Expected rewrite entries:", len(expected), "got:", len(rewrites))
        for name in sorted(set(expected) | set(rewrites)):
            print("Rewrite entry", name)
            print("  expected:", json.dumps(expected.get(name), sort_keys=True))
            print("  got:     ", json.dumps(rewrites.get(name), sort_keys=True))
        print("Identity rows after first run:", identity_rows(written_ledger))
        self.assertEqual(sorted(rewrites), sorted(expected))
        self.assertEqual(rewrites, expected)

        first_files = [
            written_inventory.read_bytes(),
            written_base.read_bytes(),
            written_ledger.read_bytes(),
        ]
        run_tool(written_inventory, written_ledger)
        second_files = [
            written_inventory.read_bytes(),
            written_base.read_bytes(),
            written_ledger.read_bytes(),
        ]
        print("Identity rows after second run:", identity_rows(written_ledger))
        self.assertEqual(second_files[0], first_files[0])
        self.assertEqual(second_files[1], first_files[1])
        self.assertEqual(second_files[2], first_files[2])

    def test_fixture_refresh_keeps_record_and_adds_new_names(self) -> None:
        root, inventory, ledger = self.fixture(BASE, "")
        tests = root / "tests"
        changed, extra, retained, new = (
            "test_case", "test_record_only", "test_recorded_include", "test_unrecorded")
        header = "invented_unavailable.hpp"
        (tests / "private_fixture_paths.txt").write_text(
            f"D tests/invented_private\nF tests/{header}\n")
        # Let the extractor resolve a local include if the recorded source is fetched.
        (tests / f"{retained}.cpp").write_text("")
        inventory.write_text(json.dumps({
            "removed": [changed, new, retained],
            "observableRewrites": {changed: {"reason": "Invented rewrite."}},
        }))
        kept = {
            name: {
                "sourceSha256": str(index) * 64,
                "assertions": [{"line": index, "text": f"  CHECK(saved == {index})  "}],
            }
            for index, name in enumerate((changed, extra, retained), 1)
        }
        written_inventory = tests / "twin_parity_inventory.json"
        written_base = tests / "twin_parity_base.json"
        written_ledger = tests / "twin_parity_ledger.md"
        written_base.write_text(json.dumps({
            "schema": "pineforge-r4-d-twin-base/v2", "base": checker.BASE, "tests": kept,
        }))

        new_source = "void test() {\n    CHECK(fresh == 7);\n}\n"
        show_new = ("show", f"{checker.BASE}:tests/{new}.cpp")
        rev_parse = ("rev-parse", checker.BASE + "^{tree}")
        git_output = {
            ("show", f"{checker.BASE}:tests/{changed}.cpp"): BASE,
            ("show", f"{checker.BASE}:tests/{retained}.cpp"): f'#include "{header}"\n' + BASE,
            show_new: new_source,
            rev_parse: "0" * 40,
        }
        fake_git = mock.Mock(side_effect=lambda *args: git_output[args])

        def run_tool(inventory_path: Path, ledger_path: Path) -> None:
            argv = ["fixture_tool", "--inventory", str(inventory_path),
                    "--ledger", str(ledger_path)]
            output = io.StringIO()
            with mock.patch.object(fixture_tool, "ROOT", root), \
                    mock.patch.object(checker, "ROOT", root), \
                    mock.patch.object(fixture_tool, "git", fake_git), \
                    mock.patch.object(fixture_tool, "assertion_lines", return_value=[1, 2, 3]), \
                    mock.patch.object(sys, "argv", argv), \
                    contextlib.redirect_stdout(output), contextlib.redirect_stderr(output):
                try:
                    result = fixture_tool.main()
                except SystemExit:
                    result = None
            self.assertEqual(result, 0, "refresh stopped with a recorded entry")
            self.assertTrue(header not in output.getvalue(), "refresh named a declared include")

        run_tool(inventory, ledger)
        self.assertEqual(fake_git.call_args_list, [mock.call(*show_new), mock.call(*rev_parse)])
        written_tests = json.loads(written_base.read_text())["tests"]
        self.assertEqual(written_tests[new].get("base"), checker.BASE)
        self.assertEqual(written_tests, {
            **kept,
            new: {
                "base": checker.BASE,
                "sourceSha256": hashlib.sha256(new_source.encode()).hexdigest(),
                "assertions": [{"line": 2, "text": "CHECK(fresh == 7)"}],
            },
        })
        rewrites = json.loads(written_inventory.read_text())["observableRewrites"]
        self.assertEqual(rewrites[changed]["baseAssertions"], 1)

        outputs = (written_inventory, written_base, written_ledger)
        first_bytes = [path.read_bytes() for path in outputs]
        fake_git.reset_mock()
        run_tool(written_inventory, written_ledger)
        fake_git.assert_called_once_with(*rev_parse)
        self.assertEqual([path.read_bytes() for path in outputs], first_bytes)

    def test_fixture_refresh_reports_missing_includes_for_new_names(self) -> None:
        root, inventory, ledger = self.fixture(BASE, "")
        tests = root / "tests"
        directory = "invented_private"
        header = "invented_unavailable.hpp"
        (tests / directory).mkdir()
        (tests / "private_fixture_paths.txt").write_text(
            f"F tests/{header}\nD tests/{directory}\n")
        (tests / "twin_parity_base.json").write_text(json.dumps({"tests": {}}))
        argv = ["fixture_tool", "--inventory", str(inventory), "--ledger", str(ledger)]
        for declaration, name, include in (
            ("file", "test_missing_case", header),
            ("directory", f"{directory}/test_missing_case", header),
            ("undeclared", "test_missing_case", "invented_unlisted.hpp"),
        ):
            with self.subTest(declaration=declaration):
                inventory.write_text(json.dumps({"removed": [name]}))
                (tests / f"{name}.cpp").write_text("")
                fake_git = mock.Mock(return_value=f'#include "{include}"\n' + BASE)
                output = io.StringIO()
                with mock.patch.object(fixture_tool, "ROOT", root), \
                        mock.patch.object(checker, "ROOT", root), \
                        mock.patch.object(fixture_tool, "git", fake_git), \
                        mock.patch.object(sys, "argv", argv), \
                        contextlib.redirect_stdout(output), contextlib.redirect_stderr(output):
                    with self.assertRaises(SystemExit) as caught:
                        fixture_tool.main()
                expected_call = mock.call("show", f"{checker.BASE}:tests/{name}.cpp")
                self.assertTrue(fake_git.call_args_list == [expected_call],
                                "refresh did not fetch just the new source")
                message = str(caught.exception)
                if declaration == "undeclared":
                    self.assertEqual(
                        message, f"cannot read base assertions for {name}: "
                        f"missing local include in tests/{name}.cpp: {include}")
                else:
                    self.assertTrue(
                        message == "cannot read base assertions for test_missing_case: "
                        "missing declared private include",
                        "declared include error should name only the test")
                    self.assertTrue(include not in output.getvalue(),
                                    "refresh named a declared include")

    def test_refresh_omits_only_evidence_from_declared_private_twins(self) -> None:
        root, inventory, ledger = self.fixture(BASE, "")
        tests = root / "tests"
        public, pinned, present, absent = (
            "test_invented_public", "test_invented_row", "test_invented_here",
            "nested/test_invented_away")
        names = (public, pinned, present, absent)
        twins = {name: f"{name}_l4d.cpp" for name in names}
        (tests / "private_fixture_paths.txt").write_text(
            f"F tests/{twins[present]}\nD tests/nested\n")
        (tests / "private_fixture_rows.txt").write_text(f"{pinned}_l4d\n")
        for name in (public, pinned, present):
            (tests / twins[name]).write_text("void test() { CHECK(current == 9); }\n")
        reason = "  Preserve this reason.\n "
        entries = {name: {"reason": reason, "baseAssertions": 10, "twin": "stale.cpp",
                          "twinAssertions": 11, "twinAssertionSha256": "stale"} for name in names}
        inventory.write_text(json.dumps({"removed": names, "observableRewrites": entries}))

        # The present case exposes the old writer even before lookup of the absent twin.
        projection = fixture_tool.refresh_observable_rewrites(
            {present: entries[present]}, tests, {present: [{}, {}]})
        self.assertEqual(set(projection[present]), {"baseAssertions", "reason"})

        mixed_line = f"| covering | tests/{twins[public]}:91 and tests/{twins[absent]}:92 |\n"
        ledger.write_text(ledger.read_text() + mixed_line)
        git_output = {("show", f"{checker.BASE}:tests/{name}.cpp"): BASE for name in names}
        git_output["rev-parse", checker.BASE + "^{tree}"] = "0" * 40
        argv = ["fixture_tool", "--inventory", str(inventory), "--ledger", str(ledger)]
        fake_git = mock.Mock(side_effect=lambda *args: git_output[args])
        with mock.patch.object(fixture_tool, "ROOT", root), \
                mock.patch.object(fixture_tool, "git", fake_git), \
                mock.patch.object(fixture_tool, "assertion_lines", return_value=[1, 2, 3]), \
                mock.patch.object(sys, "argv", argv):
            fixture_tool.main()
        rewrites = json.loads((tests / "twin_parity_inventory.json").read_text())[
            "observableRewrites"]
        self.assertEqual(set(rewrites), set(names))
        for name in (present, absent):
            self.assertEqual(set(rewrites[name]), {"baseAssertions", "reason"})
            self.assertEqual(rewrites[name], {"baseAssertions": 2, "reason": reason})
        for name in (public, pinned):
            self.assertEqual(rewrites[name], {
                "twin": twins[name], "baseAssertions": 2, "twinAssertions": 1,
                "twinAssertionSha256": hashlib.sha256(b"CHECK(current == 9)\n").hexdigest(),
                "reason": reason,
            })
        self.assertTrue(mixed_line in (tests / "twin_parity_ledger.md").read_text())

    def test_refresh_keeps_a_pinned_twin_that_needs_the_private_fixtures(self) -> None:
        name = "test_case"
        header = "missing_fixture.hpp"
        root, _, _ = self.fixture(
            f'#include "{header}"\nvoid test() {{ CHECK(current == 9); }}\n', "")
        tests = root / "tests"
        rows = tests / "private_fixture_rows.txt"
        entry = {"reason": "Invented reason.", "baseAssertions": 10,
                 "twin": "test_case_l4d.cpp", "twinAssertions": 11,
                 "twinAssertionSha256": "committed"}

        def refresh(overlay: str, given: dict = entry) -> dict:
            output = io.StringIO()
            with mock.patch.dict(os.environ, {"PINEFORGE_PRIVATE_FIXTURES": overlay}), \
                    contextlib.redirect_stdout(output):
                rewrites = fixture_tool.refresh_observable_rewrites(
                    {name: given}, tests, {name: [{}, {}]})
            self.printed = output.getvalue()
            return rewrites[name]

        pin = "d1" * 20
        refused = f"cannot refresh observable rewrite {name}: missing local include"
        rows.write_text("other_family_l4d\n")
        with self.assertRaisesRegex(checker.ParityError, refused):
            refresh("")
        rows.write_text("test_case_l4d\n")
        with self.assertRaisesRegex(checker.ParityError, refused):
            refresh(pin)
        with self.assertRaisesRegex(checker.ParityError, refused):
            refresh("", {"reason": entry["reason"], "baseAssertions": 10})

        # Only the count of the recorded base is known without the fixtures.
        self.assertEqual(refresh(""), {**entry, "baseAssertions": 2})
        self.assertEqual(
            self.printed, f"KEPT, private fixtures not present: observable rewrite {name}\n")

        (tests / header).write_text("// overlay header\n")
        self.assertEqual(refresh(pin), {
            **entry, "baseAssertions": 2, "twinAssertions": 1,
            "twinAssertionSha256": hashlib.sha256(b"CHECK(current == 9)\n").hexdigest()})
        self.assertEqual(self.printed, "")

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

    def test_declared_twin_source_refusal_names_the_fixture_revision_and_path(self):
        root, inventory, ledger = self.fixture(BASE, "")
        source = "tests/test_case_l4d.cpp"
        (root / "tests/test_case.cpp").write_text(BASE)
        (root / "tests/private_fixture_rows.txt").write_text("test_case_l4d\n")
        (root / "tests/private_fixture_paths.txt").write_text(
            f"D tests/invented_private\nF {source}\n")
        pin = "c4" * 20

        def compare():
            return checker.check_inventory(root=root, inventory=inventory, ledger=ledger,
                                           base_reader=lambda _: BASE, names=["test_case"])

        with mock.patch.dict(os.environ, PINEFORGE_PRIVATE_FIXTURES=pin):
            self.assertEqual(compare()["matched"], 2)
            (root / source).unlink()
            with self.assertRaises(checker.ParityError) as caught:
                compare()
            self.assertIn(pin, str(caught.exception))
            self.assertIn(source, str(caught.exception))
        with mock.patch.dict(os.environ, PINEFORGE_PRIVATE_FIXTURES=""):
            self.assertEqual(compare()["skipped"], 1)
        # A different match for the discovery glob cannot replace the declared source.
        (root / "tests/test_case_l4a.cpp").write_text(BASE)
        with mock.patch.dict(os.environ, PINEFORGE_PRIVATE_FIXTURES=pin):
            with self.assertRaises(checker.ParityError) as caught:
                compare()
            self.assertIn(source, str(caught.exception))
            self.assertIn(pin, str(caught.exception))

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


PRIVATE_FIXTURE_SKIP_LITERAL = "SKIP private fixtures not present: "


def committed_private_rewrites(entries: dict) -> dict:
    """Select from the public path pin without consulting the writer or the stored twin key."""
    dirs, files = load_removed(checker.ROOT)
    return {name: entry for name, entry in entries.items()
            if any(path.match(f"tests/{name}_l4*.cpp") for path in map(Path, files))
            or any(parent.as_posix() in dirs for parent in (Path("tests") / name).parents)}


class CommittedTwinParity(unittest.TestCase):
    def test_public_inventory_omits_private_twin_fields(self) -> None:
        entries = json.loads(checker.INVENTORY.read_text())["observableRewrites"]
        private = committed_private_rewrites(entries)
        fields = {"twin", "twinAssertions", "twinAssertionSha256"}
        offenders = [sorted(fields.intersection(entry)) for entry in private.values()
                     if not fields.isdisjoint(entry)]
        print("Private rewrite entries:", len(private))
        for keys in offenders:
            print(", ".join(keys))
        self.assertTrue(private, "NOT COMPARED: no declared private rewrite entries")
        self.assertFalse(offenders, "private rewrite contains twin fields")

    def test_public_round_trip(self) -> None:
        tests_dir = checker.ROOT / "tests"
        inventory_bytes = checker.INVENTORY.read_bytes()
        inventory = json.loads(inventory_bytes)
        entries = inventory["observableRewrites"]
        base = json.loads(checker.BASE_MANIFEST.read_text())
        base_rows = {name: test["assertions"] for name, test in base["tests"].items()}
        rewrites = fixture_tool.refresh_observable_rewrites(entries, tests_dir, base_rows)
        print(f"Committed rewrite entries: {len(entries)}; recomputed: {len(rewrites)}")
        self.assertTrue(rewrites == entries, "public rewrite entries differ")

        inventory["observableRewrites"] = rewrites
        encoded = fixture_tool.serialize_inventory(inventory).encode()
        self.assertTrue(encoded == inventory_bytes, "public inventory bytes differ")

        ledger_bytes = checker.LEDGER.read_bytes()
        rebuilt = fixture_tool.refresh_ledger(ledger_bytes.decode())
        self.assertTrue(rebuilt.encode() == ledger_bytes, "public ledger bytes differ")

    def test_fixture_round_trip(self) -> None:
        tests_dir = checker.ROOT / "tests"
        entries = json.loads(checker.INVENTORY.read_text())["observableRewrites"]
        private = committed_private_rewrites(entries)
        if not checker.private_fixtures_overlay():
            self.skipTest(PRIVATE_FIXTURE_SKIP_LITERAL + f"{len(private)} private twins")
        for name in private:
            field = "twin"
            try:
                twin = checker.find_twin(tests_dir, name)
                field = "twinAssertions"
                rows = checker.extract_assertions(twin.read_text(), twin.name, root=tests_dir)
                self.assertTrue(len(rows) > 0, "NOT COMPARED: twinAssertions")
                field = "twinAssertionSha256"
                checker._assertion_digest(rows)
            except (OSError, UnicodeError, checker.ParityError):
                raise self.failureException("NOT COMPARED: " + field) from None


if __name__ == "__main__":
    result = unittest.main(exit=False).result
    if not result.wasSuccessful():
        raise SystemExit(1)
    if result.skipped and len(result.skipped) == result.testsRun:
        print(result.skipped[0][1])
        raise SystemExit(77)
