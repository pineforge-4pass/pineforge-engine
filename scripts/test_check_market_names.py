#!/usr/bin/env python3
"""Unit tests for scripts/check_market_names.py."""
from __future__ import annotations

import contextlib
import io
from pathlib import Path
import tempfile
import unittest
from unittest import mock

import check_market_names as guard

ZONE = 'is the time zone of a place'
HOURS = 'is the hours of a market'
CLOCK = 'is an hour of the day'
PASSES = r'''// time("D", "0930-1600", "America/New_York") in a comment is no rule
/* and neither is zone == "America/New_York"
   over two lines */
const char* hint = "name the whole day, such as 0400-2000 for a share in America/New_York";
const char* raw = R"(name the hours, such as "0930-1600")";
const char quote = '"', other = '\'';
constexpr long day = 86'400'000, wait = 4 * 60 * 1000;
std::array<char, 960> page;
bool open(const std::string& zone, const std::string& hours, int minute, long ms) {
    if (zone == "UTC" || zone == "Etc/UTC" || hours == "24x7" || minute >= 24 * 60) return true;
    std::cout << 570 << 960;
    return ms > 4 * 60 * 1000 || minute < 60 * 60 || minute == 9600;
}
'''
TABLE = 'constexpr ZoneNames names[]{{"America/New_York", "EST", "EDT"}, {"Asia/Tokyo", "GMT+9", "GMT+9"}};\n'


class MarketNames(unittest.TestCase):
    def setUp(self):
        folder = tempfile.TemporaryDirectory()
        self.addCleanup(folder.cleanup)
        self.root = Path(folder.name).resolve()
        self.write('src/passes.cpp', PASSES)
        self.write('src/timezone_names.hpp', TABLE)

    def write(self, name: str, text: str) -> None:
        path = self.root / name
        path.parent.mkdir(parents=True, exist_ok=True)
        path.write_text(text, encoding='utf-8')

    def run_guard(self, *directories: str) -> tuple[int, list[str]]:
        said = io.StringIO()
        with contextlib.redirect_stderr(said), contextlib.redirect_stdout(said):
            code = guard.main(['--root', str(self.root), *directories])
        return code, said.getvalue().splitlines()

    def assert_refused(self, name: str, text: str, *wanted: str) -> None:
        self.write(name, text)
        code, said = self.run_guard()
        self.assertEqual(code, 1, said)
        self.assertEqual([line.split('. The settings')[0] for line in said], [f'{name}:{want}' for want in wanted])
        (self.root / name).unlink()

    def test_messages_comments_other_numbers_and_the_table_of_names_pass(self):
        code, said = self.run_guard()
        self.assertEqual(code, 0, said)

    def test_the_time_zone_of_a_place_is_refused(self):
        for text, words in (('bool f() { return zone == "America/New_York"; }\n', 'America/New_York'),
                            ('const Rule rules[]{{"America/Argentina/Buenos_Aires", 4, 20}};\n',
                             'America/Argentina/Buenos_Aires'),
                            ('const char* usual = R"(Europe/London)";\n', 'Europe/London')):
            with self.subTest(text=text):
                self.assert_refused('src/rule.cpp', text, f'1: "{words}" {ZONE}')

    def test_hours_are_refused(self):
        for words in ('0930-1600', '1700-1600:23456', '0900-1130,1230-1500', '0930-1200A0900U1300-1600'):
            with self.subTest(words=words):
                self.assert_refused('src/rule.cpp', f'\nstd::string hours = "{words}";\n', f'2: "{words}" {HOURS}')

    def test_an_hour_of_the_day_in_minutes_is_refused(self):
        for text, words in (('return minute >= 4 * 60;', '4 * 60'), ('return minute < 20*60;', '20*60'),
                            ('return minute >= 9 * 60 + 30;', '9 * 60'), ('return 60 * 16 <= minute;', '60 * 16'),
                            ('const int opens = 4 * 60;', '4 * 60'), ('opens(9 * 60 + 30);', '9 * 60'),
                            ('return minute == 570;', '570'), ('return 960 > minute;', '960')):
            with self.subTest(text=text):
                self.assert_refused('src/rule.cpp', f'bool f(int minute) {{\n    {text}\n}}\n', f'2: {words} {CLOCK}')

    def test_each_place_of_a_file_is_named(self):
        self.assert_refused('src/rule.cpp', 'share = zone == "America/New_York"\n    && hours == "0930-1600";\n',
                            f'1: "America/New_York" {ZONE}', f'2: "0930-1600" {HOURS}')

    def test_other_languages_are_read_with_their_own_strings_and_comments(self):
        # A product that nothing is compared with is a wait there.
        self.assert_refused('src/rule.py', "wait = 5 * 60  # 'America/New_York'\n'''and in 'America/New_York'\n'''\n"
                                           "share = zone == 'America/New_York' and minute >= 9 * 60 + 30\n",
                            f'4: "America/New_York" {ZONE}', f'4: 9 * 60 {CLOCK}')
        self.assert_refused('src/rule.ts', "// 'Asia/Tokyo' in a comment\nconst late = () => 960, wait = 5 * 60;\n"
                                           "const share = zone === `Asia/Tokyo` && hours === '0900-1530';\n",
                            f'3: "Asia/Tokyo" {ZONE}', f'3: "0900-1530" {HOURS}')

    def test_a_known_place_passes_and_neither_one_more_nor_one_less(self):
        rule = 'bool f(int minute) { return minute >= 4 * 60; }\n'
        with mock.patch.object(guard, 'KNOWN', {('src/rule.cpp', '4 * 60'): 1}):
            self.write('src/rule.cpp', rule)
            self.assertEqual(self.run_guard()[0], 0)
            self.assert_refused('src/rule.cpp', rule * 2, f'1: 4 * 60 {CLOCK}', f'2: 4 * 60 {CLOCK}')
            self.write('src/rule.cpp', 'bool f(int minute, int opens) { return minute >= opens; }\n')
            code, said = self.run_guard()
        self.assertEqual((code, said), (1, ['src/rule.cpp: 4 * 60 no longer stands there 1 times: '
                                            'correct KNOWN in check_market_names.py']))

    def test_directories_without_code_are_refused(self):
        code, said = self.run_guard('source')
        self.assertEqual((code, said), (1, [f'{self.root}: no code under source']))

    def test_this_tree_knows_no_market_but_at_the_known_places(self):
        self.assertEqual(guard.findings(guard.ROOT), [])


if __name__ == '__main__':
    unittest.main()
