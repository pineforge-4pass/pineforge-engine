#!/usr/bin/env python3
"""The two self-tests of the corpus grading fail without their recordings.

scripts/verify_self_test.py spoils a recording from the corpus and
scripts/validation_report_self_test.py grades three of them in two ways. In a
tree without them there is nothing to compare, and that is no pass.
"""
from __future__ import annotations

import contextlib
import io
import sys
import tempfile
import unittest
from pathlib import Path
from unittest import mock

sys.path.insert(0, str(Path(__file__).resolve().parent.parent / 'scripts'))

import validation_report_self_test as report_check  # noqa: E402
import verify_self_test as grading_check  # noqa: E402


class MissingRecordings(unittest.TestCase):
    def setUp(self):
        self._tree = tempfile.TemporaryDirectory()
        self.addCleanup(self._tree.cleanup)
        self.tree = Path(self._tree.name)

    def failed(self, module, *arguments, **places) -> str:
        """What the self-test prints as it fails in this tree."""
        printed = io.StringIO()
        with mock.patch.multiple(module, **places), \
                mock.patch.object(sys, 'argv', ['self-test', *arguments]), \
                contextlib.redirect_stdout(printed):
            code = module.main()
        self.assertEqual(code, 1, printed.getvalue())
        self.assertTrue(printed.getvalue().startswith('NOT COMPARED: '), printed.getvalue())
        return printed.getvalue()

    def test_the_grading_needs_its_recording(self):
        absent = self.tree / grading_check.PROBE.name
        self.assertIn(str(absent), self.failed(grading_check, PROBE=absent))

    def test_the_report_needs_every_recording(self):
        first, *others = sorted(report_check.DRIFT_FIXTURES)
        for name in others:
            (self.tree / 'corpus' / 'validation' / name).mkdir(parents=True)
        for arguments in ((), ('--all',)):
            with self.subTest(arguments=arguments):
                text = self.failed(report_check, *arguments, REPO=self.tree)
                self.assertIn(first, text)
                self.assertNotIn(others[0], text)


if __name__ == '__main__':
    unittest.main()
