#!/usr/bin/env python3
"""Check the history-cache CTest partition without running the sequences."""
from pathlib import Path
import re
import unittest


ROOT = Path(__file__).resolve().parents[1]
PREFIX = 'test_ta_history_cache'


def read_sources():
    paths = (ROOT / 'tests/test_ta_history_cache.cpp',
             ROOT / 'tests/CMakeLists.txt',
             ROOT / 'tests/lanes.d/ta-history-cache.cmake')
    print('History-cache cover sources:\n' + '\n'.join(map(str, paths)), flush=True)
    return tuple(path.read_text(encoding='utf-8') for path in paths)


class HistoryCacheSlicesCover(unittest.TestCase):
    def test_each_comparison_once(self):
        cpp, cmake, fragment = read_sources()
        cmake = re.sub(r'#[^\n]*', '', cmake)
        fragment = re.sub(r'#[^\n]*', '', fragment)
        self.assertEqual(fragment.count(f'pineforge_add_unit_test({PREFIX})'), 1)
        block, = re.findall(
            rf'elseif\(test_name STREQUAL "{PREFIX}"\)(.*?)\s+elseif\(', cmake, re.S)
        rows = re.findall(r'add_test\(\s*NAME\s+(\w+)\s+COMMAND\s+([^)]+)\)', block)
        names = [f'{PREFIX}_slice_{i}' for i in range(1, 6)]
        cover = f'{PREFIX}_slices_cover'
        self.assertCountEqual(re.findall(rf'add_test\(\s*NAME\s+({PREFIX}\w*)\b',
                                         cmake + '\n' + fragment), names + [cover])
        self.assertCountEqual([name for name, _ in rows], names + [cover])
        commands = {name: command.split() for name, command in rows}
        self.assertEqual(commands[cover], [
            '${Python3_EXECUTABLE}', '${PROJECT_SOURCE_DIR}/scripts/test_ta_history_cache_split.py'])
        for name in names:
            self.assertEqual(len(commands[name]), 2, name)
            self.assertEqual(commands[name][0], '${test_name}', name)
        groups = [commands[name][1] for name in names]
        self.assertEqual(groups[0], 'history')

        # Join the actual command arguments to their guards, then to the
        # capacities in the executable's bit comparisons.
        code = re.sub(r'//[^\n]*|/\*.*?\*/', '', cpp, flags=re.S)
        main = ' '.join(code.split('int main(', 1)[1].split())
        self.assertIn('const std::string_view group = argc > 1 ? argv[1] : "";', main)
        self.assertIn('if (argc > 2) return 2;', main)
        history, = re.findall(
            r'if \(argc == 1 \|\| group == "history"\) \{ (.*?) \} '
            r'if \(group == "history"\) return 0;', main)
        calls = re.findall(r'(\w+)\((?:capacity)?\);', history)
        self.assertEqual(calls, [
            'cold_pages', 'moved_cache_owners', 'scope_latching', 'series_boundaries',
            'typed_series', 'held_history', 'semantic_caps', 'extrema_rescans'])
        self.assertEqual(re.findall(r'(\w+)\((?:capacity)?\);', main), calls)
        self.assertIn('for (WindowCacheCapacity capacity : {', history)
        self.assertEqual(re.findall(r'WindowCacheCapacity\{(\d*)\}', history),
                         ['0', '1', '2', '64', ''])
        self.assertEqual(re.findall(r'(\w+)\(capacity\);', history), calls[3:])

        self.assertIn('const bool all_sequences = argc == 1 || group == "sequence";', main)
        selectors = re.findall(r'const bool (\w+) = all_sequences \|\| group == "(\w+)";', main)
        self.assertEqual([group for _, group in selectors], groups[1:])
        self.assertEqual(len(set(groups + ['sequence'])), 6)
        guards = [guard for guard, _ in selectors]
        self.assertEqual(len(set(guards)), 4)
        self.assertIn('if (!' + ' && !'.join(guards) + ') return 2;', main)
        self.assertEqual(main.count('const auto large = ta_tape({});'), 1)
        comparisons = re.findall(
            r'if \((\w+)\) (?:\{ ([^{}]*?))?'
            r'require\(ta_tape\(\{(\d+)\}\)\.values == large\.values, "[^"]+"\);', main)
        self.assertEqual([guard for guard, _, _ in comparisons], guards)
        self.assertEqual([int(pages) for _, _, pages in comparisons], [1, 2, 0, 64])
        self.assertEqual(main.count('ta_tape('), 5)
        length = 'require(large.values.size() == 15 * fixed_calls + 8 * series_calls + 6 * 32,'
        self.assertEqual(main.count('require(large.values.size()'), 1)
        self.assertIn(length, comparisons[0][1])
        print('History-cache cover: history once, length once, comparisons 1, 2, 0, 64 once each',
              flush=True)


if __name__ == '__main__':
    unittest.main()
