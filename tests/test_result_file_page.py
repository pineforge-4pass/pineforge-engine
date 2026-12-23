#!/usr/bin/env python3
"""What docs/pages/result-file.md shows is right: the head of a run, and the two programs that print its trades.

    python3 test_result_file_page.py C_COMPILER [TEST ...]
"""
from __future__ import annotations

import json
import os
from pathlib import Path
import re
import subprocess
import sys
import tempfile
import unittest

ROOT = Path(__file__).resolve().parent.parent
PAGE = ROOT / "docs" / "pages" / "result-file.md"
FILES = ROOT / "tests" / "fixtures" / "result_file"
sys.path.insert(0, str(ROOT / "docker"))

from pineforge_result_file import ResultFile

COMPILER = None  # the first argument


def shown(language):
    """The only piece of the page in this language."""
    found = re.findall(rf"^```{language}\n(.*?)^```$", PAGE.read_text(encoding="utf-8"), re.MULTILINE | re.DOTALL)
    if len(found) != 1:
        raise AssertionError(f"the page has {len(found)} pieces of {language}, not one")
    return found[0]


class Page(unittest.TestCase):
    def setUp(self):
        folder = tempfile.TemporaryDirectory()
        self.addCleanup(folder.cleanup)
        self.folder = Path(folder.name)

    def answer(self, command, data):
        """What an example says when this is its run.pfr."""
        (self.folder / "run.pfr").write_bytes(data)
        made = subprocess.run(command, cwd=self.folder, env={**os.environ, "PYTHONPATH": str(ROOT / "docker")},
                              capture_output=True, encoding="utf-8")
        return made.returncode, made.stdout, made.stderr

    def assert_trades(self, *command):
        data = (FILES / "small.pfr").read_bytes()
        self.assertEqual(self.answer(command, data), (0, shown("text"), ""))
        code, text, errors = self.answer(command, data[:-1])
        self.assertEqual((code, text), (1, ""))
        self.assertIn(f"run.pfr, byte {len(data) - 1}: the file ends here", errors)

    def test_the_head_of_a_run(self):
        with ResultFile(FILES / "whole.pfr") as result:
            self.assertEqual(json.dumps(json.loads(shown("json"))), json.dumps(result.head))

    def test_the_example_in_python(self):
        (self.folder / "trades.py").write_text(shown("python"), encoding="utf-8")
        self.assert_trades(sys.executable, "-B", "trades.py")
        code, text, _ = self.answer([sys.executable, "-B", "trades.py"], (FILES / "whole.pfr").read_bytes())
        self.assertEqual((code, text.splitlines()[-1]), (0, "net profit 12.5"))

    def test_the_example_in_c(self):
        (self.folder / "trades.c").write_text(shown("c"), encoding="utf-8")
        subprocess.run([COMPILER, "-std=c99", "-Wall", "-Wextra", "-Wpedantic", "-Wconversion", "-Werror",
                        "-I", str(ROOT / "include"), "trades.c", "-o", "trades"], cwd=self.folder, check=True)
        self.assert_trades(str(self.folder / "trades"))


if __name__ == "__main__":
    COMPILER = sys.argv.pop(1)
    unittest.main()
