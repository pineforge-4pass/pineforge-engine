#!/usr/bin/env python3
"""Mutation self-test of check_native_feature_rulings.py (R5 audit lane P6).

The check reads the repository's own header, adapter and ADR; each case below
breaks one of them in memory and requires the finding that names the break,
so a check that silently stopped reading its inputs fails here.
"""
from __future__ import annotations

import contextlib
import io
from pathlib import Path
import sys
import unittest

sys.path.insert(0, str(Path(__file__).resolve().parent))

import check_native_feature_rulings as rulings  # noqa: E402

ROOT = rulings.ROOT
HEADER = (ROOT / rulings.HEADER).read_text()
ADAPTER = (ROOT / rulings.ADAPTER).read_text()
ADR = (ROOT / rulings.ADR).read_text()
SOURCE_LAYER = rulings.read_source_layer(ROOT)
# The removals' form for the price-grid unit and the path it resolves to; both
# must come from the checker and the pin files, never restated here blindly --
# the controls below assert the resolution first.
PRIVATE_TEST_CITATION = "the private test `test_native_price_grid`"
PRIVATE_TEST_NAME = "test_native_price_grid"


def read_file(relative: str) -> str | None:
    path = ROOT / relative
    return path.read_text(errors="replace") if path.is_file() else None


def findings(header: str = HEADER, adapter: str = ADAPTER, adr: str = ADR,
             source_layer: str = SOURCE_LAYER, reader=read_file) -> list[str]:
    return rulings.check(header, adapter, adr, source_layer, reader)


def run_main() -> tuple[int, str]:
    """The real main() over the real tree, output captured."""
    buffer = io.StringIO()
    with contextlib.redirect_stdout(buffer):
        code = rulings.main([])
    return code, buffer.getvalue()


def drop_row(adr: str, first_cell_prefix: str) -> str:
    kept = [line for line in adr.splitlines() if not line.startswith(first_cell_prefix)]
    assert len(kept) == len(adr.splitlines()) - 1, first_cell_prefix
    return "\n".join(kept) + "\n"


# project()'s price-tick assignment: every adapter mutation below inserts after
# it. If it moves, the mutations must fail here instead of passing unchanged.
ADAPTER_ANCHOR = "    spec.price_tick = staged.syminfo.mintick;"


def mutate_adapter(addition: str) -> str:
    mutated = ADAPTER.replace(ADAPTER_ANCHOR, ADAPTER_ANCHOR + addition, 1)
    if mutated == ADAPTER:
        raise AssertionError(f"the adapter mutation anchor is gone: {ADAPTER_ANCHOR!r}")
    return mutated


class NativeFeatureRulings(unittest.TestCase):
    def test_the_repository_is_clean(self):
        self.assertEqual(findings(), [])

    def test_inventory_is_the_ruled_one(self):
        fields = rulings.spec_fields(HEADER)
        declared = rulings.adapter_declared(ADAPTER, fields)
        undeclared = [field for field in fields if field not in declared]
        self.assertEqual(undeclared, [
            "price_grid", "grid_rounding", "max_abs_units", "max_open_lots",
            "initial_margin_fraction", "risk", "report_open_position_at_end",
            "calculate_unfinished_period", "open_bar_view", "subscriptions", "auxiliary_feed",
            "quantity_tolerance"])
        kinds = {field: row.kind for row in rulings.parse_rulings(ADR) for field in row.fields}
        self.assertEqual({field for field, kind in kinds.items() if kind == "native-only"},
                         {"price_grid", "grid_rounding", "risk"})
        self.assertEqual({field for field, kind in kinds.items() if kind == "adapter-hook"},
                         {"calculate_unfinished_period", "subscriptions"})

    def test_a_new_spec_field_without_a_ruling_fails(self):
        mutated = HEADER.replace("    std::optional<NativeRiskLimits> risk;",
                                 "    std::optional<NativeRiskLimits> risk;\n"
                                 "    std::optional<double> max_notional;", 1)
        self.assertNotEqual(mutated, HEADER)
        found = findings(header=mutated)
        self.assertEqual(len(found), 1)
        self.assertIn("max_notional: the adapter never declares it and no ruling row covers it", found[0])

    def test_an_emptied_table_reports_every_undeclared_field(self):
        begin = ADR.index(rulings.BEGIN_MARKER) + len(rulings.BEGIN_MARKER)
        end = ADR.index(rulings.END_MARKER)
        found = findings(adr=ADR[:begin] + "\n" + ADR[end:])
        # expectation corrected: 13 -> 12, because project() sets series_wait_for_close now.
        self.assertEqual(len(found), 12)
        self.assertTrue(all("no ruling row covers it" in finding for finding in found))

    def test_missing_markers_are_a_shape_error(self):
        with self.assertRaises(rulings.ShapeError):
            findings(adr=ADR.replace(rulings.BEGIN_MARKER, ""))

    def test_a_dropped_ruling_fails(self):
        found = findings(adr=drop_row(ADR, "| `risk` |"))
        self.assertEqual(found, [f"risk: the adapter never declares it and no ruling row covers it "
                                 f"({rulings.ADR}, between the native-feature-rulings markers)"])

    def test_a_ruling_outliving_an_adapter_declaration_fails(self):
        mutated = mutate_adapter("\n    spec.price_grid = NativePriceGrid::QuantizeFillsAndTriggers;")
        self.assertNotEqual(mutated, ADAPTER)
        found = findings(adapter=mutated)
        self.assertEqual(len(found), 1)
        self.assertIn("price_grid: stale ruling", found[0])

    def test_a_member_assignment_counts_as_a_declaration(self):
        fields = rulings.spec_fields(HEADER)
        self.assertIn("intrabar", rulings.adapter_declared(ADAPTER, fields))  # spec.intrabar.value = ...
        mutated = mutate_adapter("\n    spec.subscriptions.push_back({});")
        self.assertIn("subscriptions", rulings.adapter_declared(mutated, fields))
        # A comparison is not an assignment, and a comment is not code.
        mutated = mutate_adapter("\n    if (spec.price_grid == NativePriceGrid::None) {}\n"
                                 "    // spec.risk = limits;")
        declared = rulings.adapter_declared(mutated, fields)
        self.assertNotIn("price_grid", declared)
        self.assertNotIn("risk", declared)

    def test_a_helper_that_fills_the_spec_by_reference_fails(self):
        helper = "\nvoid declare_risk(NativeRunSpec& out) { out.risk = NativeRiskLimits{}; }\n"
        found = findings(source_layer=SOURCE_LAYER + helper)
        self.assertEqual(len(found), 1)
        self.assertIn("risk: stale ruling -- the source layer assigns a member of that name "
                      "outside project()", found[0])
        # The adapter's own `risk_` state is a different identifier and stays clean.
        self.assertFalse(rulings.assigned_through_any_object("risk_.halted = true;", "risk"))
        self.assertFalse(rulings.assigned_through_any_object("if (a.risk == b) {}", "risk"))

    def test_ruled_member_writes_follow_the_declared_receiver(self):
        # Change the receiver type, keeping the member write identical. A named
        # receiver can have the opposite type to the enclosing method's this.
        run, spec = "OrderLink::Run", "NativeRunSpec"
        for owner, parameter, receiver, stale in (
                (run, spec, "", False),
                (spec, run, "", True),
                (run, spec, "this->", False),
                (spec, run, "this->", True),
                (spec, run + "&", "other.", False),
                (run, spec, "other.", True),
                (run, spec + "*", "other->", True)):
            with self.subTest(owner=owner, parameter=parameter, receiver=receiver):
                method = (f"\nvoid {owner}::reset({parameter} other) {{"
                          f" if (enabled) {{ {receiver}risk = {{}}; }} }}\n")
                found = findings(source_layer=SOURCE_LAYER + method)
                if stale:
                    self.assertEqual(len(found), 1, found)
                    self.assertIn("risk: stale ruling -- the source layer assigns", found[0])
                else:
                    self.assertEqual(found, [])

        local = "\nvoid OrderLink::reset() { Run other(host_, config); other.risk = {}; }\n"
        self.assertEqual(findings(source_layer=SOURCE_LAYER + local), [])

        # An inline body can precede its member declaration. Only the field's
        # declared type distinguishes these two holders.
        for kind, stale in (("pine::orders::Risk", False), ("std::optional<NativeRiskLimits>", True)):
            holder = ("struct Run { void reset() { risk = {}; } "
                      f"{kind} risk{{}}; }};")
            self.assertEqual(rulings.assigned_through_any_object(holder, "risk"), stale)
        self.assertTrue(rulings.assigned_through_any_object(
            "void NativeRunSpec::add() { subscriptions.push_back({}); }", "subscriptions"))
        self.assertFalse(rulings.assigned_through_any_object(
            "void NativeRunSpec::add(Buffer& subscriptions) { subscriptions.push_back({}); }",
            "subscriptions"))

    def test_a_second_spec_construction_site_fails(self):
        found = findings(source_layer=SOURCE_LAYER + "\nvoid other() { NativeRunSpec second; }\n")
        self.assertEqual(len(found), 1)
        self.assertIn("builds 2 NativeRunSpec locals", found[0])

    def test_a_missing_consumer_fails(self):
        mutated = ADR.replace("`examples/native/native_price_grid_c.c`",
                              "`examples/native/native_price_grid_gone.c`", 1)
        found = findings(adr=mutated)
        self.assertEqual(found, ["price_grid, grid_rounding: consumer "
                                 "examples/native/native_price_grid_gone.c does not exist"])

    def test_a_consumer_that_never_spells_the_field_fails(self):
        def reader(relative: str) -> str | None:
            text = read_file(relative)
            if relative == "examples/native/native_risk_limits_strategy.cpp" and text is not None:
                return "int main() { return 0; }\n"
            return text
        found = findings(reader=reader)
        self.assertEqual(found, ["risk: consumer examples/native/native_risk_limits_strategy.cpp "
                                 "never spells it"])

    def test_a_native_only_ruling_needs_an_example_and_a_test(self):
        row = next(line for line in ADR.splitlines() if line.startswith("| `risk` |"))
        cells = row.split("|")
        without_examples = "|".join(cells[:5] + [" `tests/test_native_risk_limits.cpp` "] + cells[6:])
        found = findings(adr=ADR.replace(row, without_examples, 1))
        self.assertEqual(found, ["risk: a native-only ruling needs an examples/native/ host that exercises it"])
        without_tests = "|".join(cells[:5] + [" `examples/native/native_risk_limits_strategy.cpp` "] + cells[6:])
        found = findings(adr=ADR.replace(row, without_tests, 1))
        self.assertEqual(found, ["risk: a native-only ruling needs a tests/ unit that pins it"])

    def test_a_ruling_for_a_name_that_is_no_field_fails(self):
        mutated = ADR.replace("| `open_bar_view` |", "| `open_bar_veiw` |", 1)
        found = findings(adr=mutated)
        self.assertTrue(any("open_bar_veiw: the ruling table names it, but NativeRunSpec has no such field"
                            in finding for finding in found))
        self.assertTrue(any(finding.startswith("open_bar_view: the adapter never declares it")
                            for finding in found))

    def test_an_adapter_hook_ruling_needs_the_hook_called(self):
        mutated = SOURCE_LAYER.replace("declare_timeframe_subscriptions(", "declare_nothing(")
        found = findings(source_layer=mutated)
        self.assertEqual(found, ["subscriptions: the source layer never calls the hook "
                                 "`declare_timeframe_subscriptions` the ruling names"])

    def test_a_row_without_one_kind_is_a_shape_error(self):
        with self.assertRaises(rulings.ShapeError):
            findings(adr=ADR.replace("| `open_bar_view` | **adapter-policy** |",
                                     "| `open_bar_view` | retained |", 1))


class PrivateTestCitations(unittest.TestCase):
    """The removals' fifth-cell form: "the private test `test_native_price_grid`".

    The doc-lint rule (no dead paths) and this check's rule (a native-only
    ruling needs a pinning unit) meet here: the ADR may cite the unit by its
    private test name, and the check accepts it only while the pin files carry
    it -- a pinned private row or a removed tests/ source -- reads it field for
    field whenever the tree holds it, and counts it as NOT an executed
    consumer while it is absent (the summary says so).
    """

    def test_the_real_citation_resolves_through_the_pin_files(self):
        # The controls below are only about the real citation if these hold.
        self.assertIn(PRIVATE_TEST_CITATION, ADR)
        self.assertTrue(rulings.private_test_is_pinned(ROOT, PRIVATE_TEST_NAME))
        self.assertTrue(
            (ROOT / 'tests' / 'private_fixture_rows.txt').read_text().splitlines()
            .count(PRIVATE_TEST_NAME) >= 1)
        source = rulings.private_test_source(ROOT, PRIVATE_TEST_NAME)
        self.assertEqual(source, 'tests/test_native_price_grid.cpp')
        unit = ROOT / source
        if unit.is_file():
            # The overlay world: the unit the pin files name is in the tree, so
            # the citation resolves through the file itself -- and the file
            # really is the consumer the ruling rules (it spells both fields),
            # which is what the pinned-unit branch below turns on.
            text = unit.read_text(errors='replace')
            for field in ('price_grid', 'grid_rounding'):
                self.assertIn(field, text)
        else:
            # The public world: the unit is gone, the pin files are the whole
            # authority for the citation (asserted just above), and a file left
            # behind at this path would be a removal that missed one.
            self.assertFalse(unit.exists())
        ruled = {field: ruling for ruling in rulings.parse_rulings(ADR)
                 for field in ruling.fields}
        self.assertEqual(ruled['price_grid'].private_tests, (PRIVATE_TEST_NAME,))

    def test_green_the_pinned_private_unit_passes_with_the_private_consumer_note(self):
        # Control (a): the tree as it is -- the ruling passes, and the summary
        # counts what the check could execute. Which count is the tree's own
        # world: with the overlay the pinned private unit is in the tree and is
        # read like any other consumer (every ruling backed, no note); without
        # it the pin files alone carry the citation, so the note names the one
        # path the check could not read.
        self.assertEqual(findings(), [])
        code, output = run_main()
        self.assertEqual(code, 0, output)
        # expectation corrected: 12 -> 11 rulings, because project() sets series_wait_for_close now.
        if (ROOT / 'tests' / 'test_native_price_grid.cpp').is_file():
            self.assertIn('11 of 11 rulings backed by an executed native consumer', output)
            self.assertNotIn('name consumers the tree does not carry', output)
            self.assertNotIn('private consumers:', output)
        else:
            self.assertIn('10 of 11 rulings backed by an executed native consumer', output)
            self.assertIn('private consumers: 1: tests/test_native_price_grid.cpp', output)

    def test_red_a_name_that_is_neither_public_nor_pinned_fails(self):
        # Control (b): renaming the citation to a name the tree does not hold
        # and the pin files do not carry is a finding -- and the ruling still
        # lacks its tests/ unit, so the native-only rule fires too.
        mutated = ADR.replace(PRIVATE_TEST_CITATION,
                              'the private test `test_neither_public_nor_pinned`', 1)
        self.assertNotEqual(mutated, ADR)
        found = findings(adr=mutated)
        self.assertEqual(found, [
            "price_grid, grid_rounding: the ruling names the private test "
            "test_neither_public_nor_pinned, which is neither in the tree nor a "
            "pinned private test (tests/private_fixture_rows.txt, "
            "tests/private_fixture_paths.txt)",
            "price_grid, grid_rounding: a native-only ruling needs a tests/ unit "
            "that pins it"])

    def test_a_pinned_citation_that_the_tree_holds_is_read_field_for_field(self):
        # The overlay world (the tree holds the unit): the file is read like
        # any consumer path, so a unit that stops spelling the field is named.
        def reader(relative: str) -> str | None:
            if relative == 'tests/test_native_price_grid.cpp':
                return 'int main() { return 0; }\n'
            return read_file(relative)

        self.assertEqual(findings(reader=reader), [
            "price_grid: consumer tests/test_native_price_grid.cpp never spells it",
            "grid_rounding: consumer tests/test_native_price_grid.cpp never spells it"])

    def test_a_pinned_flag_alone_does_not_excuse_a_unit_the_tree_has(self):
        # The reverse reading: a citation whose unit the tree holds is read
        # even when the pin files also carry it -- the present world is never
        # excused by the pin. Full text -> the ruling passes; the same tree
        # with the file gone -> the private-consumer note decides.
        def reader(relative: str) -> str | None:
            if relative == 'tests/test_native_price_grid.cpp':
                return 'price_grid grid_rounding\n'
            return read_file(relative)

        self.assertEqual(findings(reader=reader), [])

    def test_a_pinned_private_test_does_not_satisfy_adapter_policy_rulings(self):
        # The citation only matters where a tests/ unit is required (or for the
        # spell check). A ruling whose consumers are all examples keeps its own
        # requirement; the citation must not buy an absent pin either.
        row = next(line for line in ADR.splitlines() if line.startswith("| `open_bar_view` |"))
        cells = row.split("|")
        mutated_row = "|".join(
            cells[:5] + [" `examples/native/native_calc_on_fills_strategy.cpp`, "
                         "the private test `test_also_not_pinned` "] + cells[6:])
        found = findings(adr=ADR.replace(row, mutated_row, 1))
        self.assertEqual(found, [
            "open_bar_view: the ruling names the private test "
            "test_also_not_pinned, which is neither in the tree nor a pinned "
            "private test (tests/private_fixture_rows.txt, "
            "tests/private_fixture_paths.txt)"])


if __name__ == "__main__":
    unittest.main()
