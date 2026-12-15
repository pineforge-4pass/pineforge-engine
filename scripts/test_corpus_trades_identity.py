#!/usr/bin/env python3
"""Unit tests for the corpus byte-identity checker's judgements."""
import hashlib
import io
import sys
import unittest
from contextlib import redirect_stderr, redirect_stdout
from datetime import timezone
from pathlib import Path
from tempfile import TemporaryDirectory
from unittest.mock import patch

sys.path.insert(0, str(Path(__file__).resolve().parent))

import corpus_trades_identity as identity  # noqa: E402
from corpus_trades_identity import (  # noqa: E402
    ALLOWED_EXTRA_COLUMNS, first_differing_rows, header_problem, parse_subset,
    subset_paths,
)
from verify_corpus import parse_trades  # noqa: E402

ROOT = Path(__file__).resolve().parents[1]

TAPE = ('a,b,c\n'
        '1,2,3\n'
        '4,5,6\n')
EXTENDED = (f'a,b,c,{ALLOWED_EXTRA_COLUMNS[0]}\n'
            '1,2,3,\n'
            '4,5,6,open\n')
ENTRY_COLUMN = 'Engine entry incarnation'
LEGACY_COLUMN = 'Engine entry ID'
MIXED_HEADER = f'{ENTRY_COLUMN},Signal,{LEGACY_COLUMN}\n'
ENTRY_HEADER = f'Signal,{ENTRY_COLUMN},Price'
ENTRY_TAPE = f'{ENTRY_HEADER}\nlimit,17,10.00\n'


class PinnedTrades(unittest.TestCase):
    def setUp(self):
        directory = TemporaryDirectory(dir=ROOT)
        self.addCleanup(directory.cleanup)
        self.corpus = Path(directory.name)
        (self.corpus / 'CMakeLists.txt').touch()
        self.path = f'validation/sample/{identity.TRADES}'
        (self.corpus / self.path).parent.mkdir(parents=True)
        baseline = patch.object(identity, 'BASELINE', self.corpus / 'baseline.txt')
        baseline.start()
        self.addCleanup(baseline.stop)

    def gate(self, produced, *options, tape=ENTRY_TAPE):
        (self.corpus / self.path).write_bytes(produced.encode())

        def git(corpus, command, *args):
            return {'ls-files': self.path, 'rev-parse': 'abc', 'show': tape}[command]

        argv = ['corpus_trades_identity.py', '--corpus', str(self.corpus), *options]
        with patch.object(identity, 'git', git), patch.object(sys, 'argv', argv), \
                redirect_stdout(io.StringIO()), redirect_stderr(io.StringIO()):
            return identity.main()

    def digest(self, text):
        self.assertEqual(self.gate(text, '--update', tape=text), 0)
        return identity.read_baseline()[0][self.path]

    def test_renumbering_entries_keeps_the_same_digest(self):
        for column in (ENTRY_COLUMN, LEGACY_COLUMN):
            with self.subTest(column=column):
                tape = ENTRY_TAPE.replace(ENTRY_COLUMN, column)
                self.assertEqual(self.digest(tape), self.digest(tape.replace('17', '82')))
                lots = tape + 'limit,82,10.00\n'
                renumbered = lots.replace('17', '3').replace('82', '9')
                self.assertEqual(self.digest(lots), self.digest(renumbered))

    def test_two_lots_differ_from_two_fragments_of_one_lot(self):
        for column in (ENTRY_COLUMN, LEGACY_COLUMN):
            with self.subTest(column=column):
                lots = ENTRY_TAPE.replace(ENTRY_COLUMN, column) + 'limit,82,10.00\n'
                fragments = lots.replace('82', '17')
                self.assertNotEqual(self.digest(lots), self.digest(fragments))

    def test_lot_sharing_across_identity_columns_moves_the_digest(self):
        lots = MIXED_HEADER + '17,buy,\n,buy,82\n'
        fragments = MIXED_HEADER + '17,buy,\n,buy,17\n'
        self.assertNotEqual(self.digest(lots), self.digest(fragments))

    def test_legacy_changes_under_a_set_primary_do_not_move_the_digest(self):
        original = MIXED_HEADER + '17,buy,3\n82,buy,3\n'
        changed = MIXED_HEADER + '17,buy,3\n82,buy,9\n'
        self.assertEqual(self.digest(original), self.digest(changed))

    def test_zero_and_blank_identities_have_the_same_digest(self):
        blank_digest = self.digest(MIXED_HEADER + ',buy,\n17,buy,\n')
        for row in ('0,buy,', ',buy,0', ' 0 ,buy,17', ' ,buy,17'):
            with self.subTest(row=row):
                self.assertEqual(self.digest(MIXED_HEADER + row + '\n17,buy,\n'), blank_digest)

    def test_one_rank_per_row_in_first_seen_order(self):
        text = MIXED_HEADER + '82,buy,3\n,sell,\n,buy,17\n"82",buy,9\n'
        expected = MIXED_HEADER + '1,buy,1\n,sell,\n2,buy,2\n1,buy,1\n'
        self.assertEqual(self.digest(text), hashlib.sha256(expected.encode()).hexdigest())

    def test_verifier_chooses_the_first_nonempty_identity_before_stripping(self):
        path = self.corpus / self.path
        header = f'Trade #,Type,Date and time,Price,{LEGACY_COLUMN},{ENTRY_COLUMN}\n'
        for primary, expected in [(' 17 ', '17'), ('', '82'), (' 0 ', ''), (' ', '')]:
            with self.subTest(primary=primary):
                path.write_text(header +
                                f'1,Entry long,2025-01-01 10:00,10,82,{primary}\n'
                                '1,Exit long,2025-01-01 11:00,11,,\n')
                trade, = parse_trades(path, tz=timezone.utc)
                self.assertEqual(trade.entry_identity, expected)

    def test_other_changes_move_the_digest(self):
        pinned = self.digest(ENTRY_TAPE)
        changes = {
            'value': ENTRY_TAPE.replace('10.00', '10.01'),
            'number spelling': ENTRY_TAPE.replace('10.00', '10.0'),
            'quoting': ENTRY_TAPE.replace('limit', '"limit"'),
            'final newline': ENTRY_TAPE.rstrip('\n'),
            'extra row': ENTRY_TAPE + 'stop,18,9.00\n',
            'missing row': ENTRY_HEADER + '\n',
            'header': ENTRY_TAPE.replace('Price', 'Qty'),
        }
        for change, text in changes.items():
            with self.subTest(change=change):
                self.assertNotEqual(self.digest(text), pinned)

    def test_quoted_comma_before_the_entry_number_keeps_the_right_fields(self):
        text = f'{ENTRY_HEADER}\n"buy, ""limit""",17,10.00\nsell,,9.00'
        expected = f'{ENTRY_HEADER}\n"buy, ""limit""",1,10.00\nsell,,9.00'
        self.assertEqual(self.digest(text), hashlib.sha256(expected.encode()).hexdigest())

    def test_a_line_break_inside_a_quoted_field_is_rejected(self):
        text = f'{ENTRY_HEADER}\n"buy\nlimit",17,10.00\n'
        with self.assertRaisesRegex(ValueError, 'quoted field.*line break'):
            self.digest(text)

    def test_crlf_and_lf_files_have_the_same_digest(self):
        crlf = ENTRY_TAPE.replace('\n', '\r\n')
        self.assertEqual(self.digest(crlf), self.digest(ENTRY_TAPE))

    def test_without_the_entry_column_the_digest_hashes_the_full_text(self):
        digest = self.digest('Signal,Price\r\n"buy, limit",10.00\r\n')
        text = (self.corpus / self.path).read_text()
        self.assertEqual(digest, hashlib.sha256(text.encode()).hexdigest())

    def test_update_then_check_matches_until_a_trade_value_moves(self):
        self.assertEqual(self.gate(ENTRY_TAPE, '--update'), 0)
        self.assertEqual(self.gate(ENTRY_TAPE), 0)
        self.assertEqual(self.gate(ENTRY_TAPE.replace('17', '82')), 0)
        self.assertEqual(self.gate(ENTRY_TAPE.replace('10.00', '10.01')), 1)


class HeaderRule(unittest.TestCase):
    def test_identical_header_is_no_problem(self):
        self.assertIsNone(header_problem('p', TAPE, TAPE))

    def test_declared_trailing_column_is_an_extension(self):
        self.assertIsNone(header_problem('p', TAPE, EXTENDED))

    def test_undeclared_trailing_column_is_drift(self):
        produced = 'a,b,c,Engine mood\n1,2,3,\n4,5,6,\n'
        problem = header_problem('p', TAPE, produced)
        self.assertIsNotNone(problem)
        self.assertIn('undeclared trailing column', problem)
        self.assertIn('Engine mood', problem)

    def test_a_renamed_recorded_column_is_drift(self):
        produced = 'a,b,C\n1,2,3\n4,5,6\n'
        problem = header_problem('p', TAPE, produced)
        self.assertIsNotNone(problem)
        self.assertIn('header changed', problem)

    def test_a_dropped_recorded_column_is_drift(self):
        produced = 'a,b\n1,2\n4,5\n'
        self.assertIn('header changed', header_problem('p', TAPE, produced))

    def test_an_empty_file_is_a_problem(self):
        self.assertIn('empty trades file', header_problem('p', TAPE, ''))


class Localisation(unittest.TestCase):
    def test_renumbering_entries_reports_nothing(self):
        produced = ENTRY_TAPE.replace('17', '82')
        self.assertEqual(first_differing_rows('p', ENTRY_TAPE, produced, lines=20), [])

    def test_a_changed_lot_partition_shows_the_original_numbers(self):
        tape = ENTRY_TAPE + 'limit,82,10.00\n'
        produced = f'{ENTRY_HEADER}\nlimit,3,10.00\nlimit,3,10.00\n'
        lines = first_differing_rows('p', tape, produced, lines=20)
        self.assertEqual(len(lines), 3)
        self.assertIn('row 3', lines[0])
        self.assertIn('limit,82,10.00', lines[1])
        self.assertIn('limit,3,10.00', lines[2])

    def test_only_the_final_newline_differs(self):
        produced = ENTRY_TAPE.rstrip('\n')
        lines = first_differing_rows('p', ENTRY_TAPE, produced, lines=20)
        self.assertIn('row 2', lines[0])

    def test_an_extra_final_row_after_renumbering_reports_the_counts(self):
        produced = ENTRY_TAPE.replace('17', '82') + 'limit,82,10.00\n'
        lines = first_differing_rows('p', ENTRY_TAPE, produced, lines=20)
        self.assertEqual(lines, ['  p: 1 tape rows, 2 produced'])

    def test_a_quoting_change_shows_both_complete_rows(self):
        tape = ENTRY_TAPE + 'stop,18,9.00\n'
        produced = (f'{ENTRY_HEADER},{ALLOWED_EXTRA_COLUMNS[0]}\n'
                    'limit,82,10.00,\n'
                    '"stop",83,9.00,open\n')
        lines = first_differing_rows('p', tape, produced, lines=20)
        self.assertEqual(len(lines), 3)
        self.assertIn('row 3', lines[0])
        self.assertIn('stop,18,9.00', lines[1])
        self.assertIn('"stop",83,9.00,open', lines[2])

    def test_reports_the_first_row_that_moved_on_a_recorded_column(self):
        produced = 'a,b,c\n1,2,3\n4,5,7\n'
        lines = first_differing_rows('p', TAPE, produced, lines=20)
        self.assertIn('row 3', lines[0])
        self.assertIn('4,5,6', lines[1])
        self.assertIn('4,5,7', lines[2])

    def test_an_extension_only_difference_says_so(self):
        lines = first_differing_rows('p', TAPE, EXTENDED, lines=20)
        self.assertEqual(len(lines), 1)
        self.assertIn('trailing column', lines[0])

    def test_a_row_count_change_is_reported(self):
        produced = 'a,b,c\n1,2,3\n'
        lines = first_differing_rows('p', TAPE, produced, lines=20)
        self.assertIn('2 tape rows, 1 produced', lines[0])

    def test_the_line_budget_is_respected(self):
        produced = 'a,b,c\n9,9,9\n8,8,8\n'
        self.assertEqual(len(first_differing_rows('p', TAPE, produced, lines=2)), 2)


class SubsetFile(unittest.TestCase):
    def test_comments_blanks_and_trailing_slashes_are_ignored(self):
        text = ('# header\n'
                '\n'
                'validation/a-01   # the reason\n'
                'validation/b-01/\n'
                '   # indented comment\n')
        self.assertEqual(parse_subset(text), ['validation/a-01', 'validation/b-01'])

    def test_a_repeated_probe_is_named_once(self):
        self.assertEqual(parse_subset('validation/a-01\nvalidation/a-01\n'),
                         ['validation/a-01'])

    def test_an_empty_file_names_no_probe(self):
        self.assertEqual(parse_subset('# only a comment\n'), [])

    def test_paths_are_the_probes_trades_files(self):
        self.assertEqual(subset_paths('validation/a-01\n'),
                         ['validation/a-01/engine_trades.csv'])

    def test_the_shipped_subset_is_a_nonempty_slice_of_the_baseline(self):
        """The rows the pull-request gate judges must all be pinned."""
        pinned = {line.split(None, 1)[1].strip()
                  for line in (ROOT / 'scripts/corpus_parity_baseline.txt').read_text().splitlines()
                  if line and not line.startswith('#')}
        paths = subset_paths((ROOT / 'scripts/corpus_parity_subset.txt').read_text())
        self.assertGreaterEqual(len(paths), 20)
        self.assertLess(len(paths), len(pinned))
        self.assertEqual([path for path in paths if path not in pinned], [])


if __name__ == '__main__':
    unittest.main()
