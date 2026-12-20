#!/usr/bin/env python3
"""Check that a tracked script reports a matching word without printing it."""
import hashlib
from pathlib import Path
import sys
import unittest
from unittest import mock

sys.path.insert(0, str(Path(__file__).resolve().parents[1] / 'scripts'))
from test_check_public_role_words import RepoCase, guard, run_guard


class ScriptMachineNames(RepoCase):
    def test_tracked_script_word_is_reported_without_its_name(self) -> None:
        name = 'InventedShelf47'
        digest = hashlib.sha256(name.lower().encode('ascii')).hexdigest()
        path = 'scripts/nested/settings.txt'
        self.track('README.md', 'Public guide\n')
        self.track(path, f'first line\nprefix_{name}.example\n')
        with mock.patch.object(guard, 'MACHINE_NAME_SHA256', (digest,), create=True):
            code, out = run_guard(self.root)
            self.assertEqual(code, 1, out)
            self.assertIn(f'{path}:2: internal machine name', out.splitlines())
            self.assertNotIn(name.lower(), out.lower())

            self.track(path, f'{name}x x{name}\n')
            (self.root / 'scripts/untracked').write_text(name, encoding='utf-8')
            code, out = run_guard(self.root)
            self.assertEqual(code, 0, out)


if __name__ == '__main__':
    unittest.main()
