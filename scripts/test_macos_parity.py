#!/usr/bin/env python3
"""The comparison of a Mac's trade lists with those of Linux, on made-up strategies.

The converter, the compiler and the runs have stand-ins. What play() prints and
writes, and what compare() makes of it, is the real thing."""
import argparse
import contextlib
import io
import json
import os
from pathlib import Path
import subprocess
import sys
import tempfile
import types
import unittest
from unittest import mock

sys.path.insert(0, str(Path(__file__).resolve().parent))

import macos_parity  # noqa: E402
from macos_parity import LINUX, MAC  # noqa: E402

NAMES = ('alpha-one', 'bravo-two', 'charlie-three', 'delta-four', 'echo-five')
LIST = ('Trade #,Type,Price USDT,Profit\n'
        '1,Entry long,4321.5,\n'
        '1,Exit long,4400.25,78.75\n'
        '2,Entry short,4390.5,\n')
MESSAGE = 'charlie-three/generated.cpp: no bar at 4321.5'


class MacComparison(unittest.TestCase):
    def setUp(self):
        folder = tempfile.TemporaryDirectory()
        self.addCleanup(folder.cleanup)
        self.root = Path(folder.name)
        self.runs = self.root / 'runs'
        self.summary = self.root / 'summary.md'
        corpus = self.root / 'corpus'
        for name in NAMES:
            (corpus / 'validation' / name).mkdir(parents=True)
            (corpus / 'validation' / name / 'strategy.pine').write_text(f'strategy("{name}")\n')
        recorded = {f'validation/{name}/engine_trades.csv': macos_parity.trades_digest(LIST)
                    for name in NAMES}
        self.derive_feeds = macos_parity.derive_feeds
        for change in (
                mock.patch.multiple(macos_parity, CORPUS=corpus, VALIDATION=corpus / 'validation',
                                    BUILD=self.root / 'build', derive_feeds=mock.Mock(),
                                    read_baseline=lambda: (recorded, 'corpus'),
                                    versions=lambda: {'system': 'a system'},
                                    strategy_commands=lambda names: {
                                        name: f'c++ -ffp-contract=off {name}' for name in names}),
                mock.patch.dict(os.environ, {'GITHUB_STEP_SUMMARY': str(self.summary)})):
            change.start()
            self.addCleanup(change.stop)

    def play(self, system, part=1, parts=1, limit=0, *, lists=None, failed='', cpp='the C++',
             commit='a commit'):
        """One part as play() leaves it, and what it printed."""
        def transpile_all(names, codegen, strategies):
            for name in names:
                strategies[name] = {'status': 'transpiled', 'cpp_sha256': cpp}

        def build(names, strategies, jobs, log):
            for name in names:
                strategies[name].update(status='built', library='strategy.so')

        def run_one(name, library):
            if name == failed:
                return name, {'status': 'run failed', 'message': MESSAGE}
            trades = macos_parity.VALIDATION / name / 'engine_trades.csv'
            trades.write_text((lists or {}).get(name, LIST))
            return name, {'status': 'ok'}

        printed = io.StringIO()
        with mock.patch.multiple(macos_parity, transpile_all=transpile_all, build=build,
                                 run_one=run_one, first_line=lambda *command: commit), \
                mock.patch.object(macos_parity.platform, 'system', return_value=system), \
                contextlib.redirect_stdout(printed), contextlib.redirect_stderr(printed):
            code = macos_parity.play(argparse.Namespace(
                codegen=self.root, part=part, parts=parts, limit=limit,
                out=self.runs / f'{system}-{part}'))
        self.assertEqual(code, 0, printed.getvalue())
        return printed.getvalue()

    def compare(self):
        printed = io.StringIO()
        with contextlib.redirect_stdout(printed):
            code = macos_parity.compare(argparse.Namespace(runs=self.runs))
        self.assertTrue(self.summary.read_text().endswith(printed.getvalue()))
        return code, printed.getvalue()

    def assert_tells_nothing(self, text):
        for told in (*NAMES, '4321.5', '78.75', 'Entry long', 'no bar at'):
            self.assertNotIn(told, text)

    def test_a_play_prints_and_keeps_no_name_no_message_and_no_row(self):
        printed = self.play(LINUX, failed='charlie-three')
        self.assertIn('4 of 5 strategies ran', printed)
        self.assertIn('number 3: run failed', printed)
        self.assert_tells_nothing(printed)
        kept = [path for path in self.runs.rglob('*') if path.is_file()]
        self.assertEqual([path.name for path in kept], ['sums.json'])
        self.assert_tells_nothing(kept[0].read_text())
        details = json.loads((self.root / 'build' / 'details.json').read_text())
        self.assertEqual(details['numbers']['3'], 'charlie-three')
        self.assertEqual(details['strategies']['charlie-three']['message'], MESSAGE)

    def test_what_the_converter_says_stays_on_the_machine(self):
        def transpile(source, filename):
            print(f'{filename}: a warning on {source}', file=sys.stderr)
            return '// C++'

        converter = types.ModuleType('pineforge_codegen')
        converter.transpile = transpile
        strategies, printed = {}, io.StringIO()
        with mock.patch.dict(sys.modules, pineforge_codegen=converter), \
                mock.patch.object(sys, 'path', list(sys.path)), \
                contextlib.redirect_stdout(printed), contextlib.redirect_stderr(printed):
            macos_parity.transpile_all(NAMES[:1], self.root, strategies)
        self.assertEqual(printed.getvalue(), '')
        self.assertEqual(strategies['alpha-one']['status'], 'transpiled')
        self.assertIn('a warning on strategy("alpha-one")', strategies['alpha-one']['said'])

    def test_what_the_feeds_say_stays_on_the_machine(self):
        def run(command, *, cwd, stdout, stderr):
            self.assertIs(stderr, subprocess.STDOUT)
            stdout.write(b'cannot read a-price-file.csv\n')
            return subprocess.CompletedProcess(command, 1)

        (self.root / 'build').mkdir()
        with mock.patch.object(macos_parity.subprocess, 'run', run), \
                self.assertRaisesRegex(RuntimeError, r'not derived, see build/feeds\.log$'):
            self.derive_feeds()
        self.assertEqual((self.root / 'build' / 'feeds.log').read_text(),
                         'cannot read a-price-file.csv\n')

    def test_the_sum_of_a_line_says_nothing_without_the_source(self):
        lists = {}
        for name in NAMES[:2]:
            (macos_parity.VALIDATION / name / 'engine_trades.csv').write_text(LIST)
            lists[name] = macos_parity.list_sums(macos_parity.VALIDATION / name)
        one, two = lists.values()
        self.assertEqual(one['trades_sha256'], two['trades_sha256'])
        self.assertEqual(len(one['lines']), 4)
        self.assertFalse(set(one['lines']) & set(two['lines']))
        self.assertEqual([title for title, _ in one['columns']],
                         ['Trade #', 'Type', 'Price USDT', 'Profit'])

    def test_the_same_lists_in_two_parts_are_the_same(self):
        for system in (LINUX, MAC):
            for part in (1, 2):
                self.play(system, part, 2)
        code, printed = self.compare()
        self.assertEqual(code, 0, printed)
        self.assertIn('**5 of 5 strategies have the same trade list on Linux and on the Mac**, '
                      '0 have another one, 0 have none on one side.', printed)
        self.assertIn('corpus_parity_baseline.txt: 0\n', printed)
        self.assertIn('without -ffp-contract=off: 0 of 5 checked', printed)

    def test_another_list_is_named_with_its_line_and_columns(self):
        self.play(LINUX)
        self.play(MAC, lists={'bravo-two': LIST.replace('78.75', '78.7500001')})
        code, printed = self.compare()
        self.assertEqual(code, 1)
        self.assertIn('4 of 5 strategies', printed)
        self.assertIn('1 have another one, 0 have none', printed)
        self.assertIn('| 2 | 3 | Profit |\n', printed)
        self.assert_tells_nothing(printed)

    def test_a_list_that_ends_earlier_is_named(self):
        self.play(LINUX, lists={'echo-five': LIST.rsplit('2,', 1)[0]})
        self.play(MAC)
        code, printed = self.compare()
        self.assertEqual(code, 1)
        self.assertIn('| 5 | 4 | Trade #, Type, Price USDT, Profit |\n', printed)
        self.assertIn('corpus_parity_baseline.txt: 1\n', printed)

    def test_a_list_that_is_missing_on_one_side_is_named(self):
        for part in (1, 2):
            self.play(LINUX, part, 2)
        self.play(MAC, 1, 2, failed='charlie-three')
        code, printed = self.compare()
        self.assertEqual(code, 1)
        self.assertIn('2 of 5 strategies', printed)
        self.assertIn('0 have another one, 3 have none on one side', printed)
        for row in ('| 2 | the Mac | not played |', '| 3 | the Mac | run failed |',
                    '| 4 | the Mac | not played |'):
            self.assertIn(row + '\n', printed)

    def test_nothing_at_all_is_no_pass(self):
        self.runs.mkdir()
        code, printed = self.compare()
        self.assertEqual(code, 1, printed)

    def test_another_cpp_or_another_source_is_no_pass(self):
        self.play(LINUX)
        for change, told in (({'cpp': 'another C++'}, '(must be none): 5'),
                             ({'commit': 'another commit'}, '2 different sources (must be one)')):
            with self.subTest(change=change):
                self.play(MAC, **change)
                code, printed = self.compare()
                self.assertEqual(code, 1)
                self.assertIn('5 of 5 strategies', printed)
                self.assertIn(told, printed)

    def test_a_sample_is_judged_by_what_was_asked(self):
        for system in (LINUX, MAC):
            self.play(system, limit=2)
        code, printed = self.compare()
        self.assertEqual(code, 0, printed)
        self.assertIn('2 of 2 strategies', printed)
        self.assertIn('a sample: 2 of the 5 strategies', printed)

    def test_an_error_on_a_public_machine_is_told_by_kind_and_place_alone(self):
        printed = io.StringIO()
        try:
            raise ValueError(MESSAGE)
        except ValueError as error:
            with contextlib.redirect_stderr(printed):
                macos_parity.tell_kind_and_place(type(error), error, error.__traceback__)
        self.assertRegex(printed.getvalue(),
                         r'^macos_parity: ValueError in line \d+ of test_macos_parity\.py\n$')


if __name__ == '__main__':
    unittest.main()
