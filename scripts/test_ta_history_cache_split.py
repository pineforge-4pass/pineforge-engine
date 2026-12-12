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
        # expectation corrected: 5 -> 9, because bypass now has four WMA ranges.
        names = [f'{PREFIX}_slice_{i}' for i in range(1, 10)]
        cover = f'{PREFIX}_slices_cover'
        expected = names + [cover]
        self.assertCountEqual(re.findall(rf'add_test\(\s*NAME\s+({PREFIX}\w*)\b',
                                         cmake + '\n' + fragment), expected)
        self.assertCountEqual([name for name, _ in rows], expected)
        commands = {name: command.split() for name, command in rows}
        self.assertEqual(commands[cover], [
            '${Python3_EXECUTABLE}', '${PROJECT_SOURCE_DIR}/scripts/test_ta_history_cache_split.py'])
        for name in names:
            self.assertEqual(len(commands[name]), 2, name)
            self.assertEqual(commands[name][0], '${test_name}', name)
        groups = [commands[name][1] for name in names]
        self.assertEqual(groups[:5], ['history', 'sequence_1_chunk', 'sequence_2_chunks',
                                      'sequence_bypass', 'sequence_64_chunks'])
        self.assertEqual(groups[5:], [f'sequence_bypass_weighted_{i}' for i in range(1, 5)])
        self.assertEqual(len(set(groups + ['sequence'])), len(names) + 1)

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
        selectors = re.findall(r'const bool (\w+) = (all_sequences \|\| )?group == "(\w+)";', main)
        self.assertEqual([group for _, _, group in selectors], groups[1:5])
        self.assertEqual([bool(whole) for _, whole, _ in selectors], [True, True, False, True])
        guards = [guard for guard, _, _ in selectors]
        self.assertEqual(len(set(guards)), 4)
        self.assertIn('if (!' + ' && !'.join(guards)
                      + ' && range == weighted_groups.end()) return 2;', main)
        self.assertEqual(main.count('const auto large = ta_tape({});'), 1)
        comparisons = re.findall(
            r'if \((\w+)\) (?:\{ ([^{}]*?))?'
            r'require\(ta_tape\(\{(\d+)\}(, false)?\)\.(values|rest) == large\.\5, "[^"]+"\);',
            main)
        self.assertEqual([(guard, int(pages), omit, field)
                          for guard, _, pages, omit, field in comparisons], [
            (guards[0], 1, '', 'values'), (guards[1], 2, '', 'values'),
            ('all_sequences', 0, '', 'values'), (guards[2], 0, ', false', 'rest'),
            (guards[3], 64, '', 'values')])
        # expectation corrected: 5 -> 6, because whole bypass and rest have separate calls.
        self.assertEqual(main.count('ta_tape('), 6)
        self.assertEqual(main.count('require(large.values.size()'), 1)
        for length in ('large.values.size() == 15 * fixed_calls + 8 * series_calls + 6 * 32',
                       'large.weighted.size() == 3 * fixed_calls',
                       'large.weighted.size() + large.rest.size() == large.values.size()'):
            check = f'require({length},'
            self.assertEqual(main.count(check), 1)
            self.assertIn(check, comparisons[0][1])

        # The position of the registered group is its index into the same
        # adjacent bounds used for the run and the default bit comparison.
        flat = ' '.join(code.split())
        bounds, = re.findall(r'weighted_bounds = \{([^}]+)\};', flat)
        self.assertEqual([int(n) for n in bounds.split(',')], [0, 2336, 2595, 2854, 3113])
        self.assertIn('static_assert(weighted_bounds.front() == 0);', flat)
        self.assertIn('static_assert(weighted_bounds.back() == fixed_calls);', flat)
        labels, = re.findall(r'weighted_groups = \{([^}]+)\};', main)
        self.assertEqual(re.findall(r'"(\w+)"', labels), groups[5:])
        self.assertIn('const auto range = std::find(weighted_groups.begin(), '
                      'weighted_groups.end(), group);', main)
        self.assertEqual(main.count('bypass_weighted('), 1)
        self.assertIn(
            'if (range != weighted_groups.end()) { '
            'const auto index = static_cast<std::size_t>(range - weighted_groups.begin()); '
            'const auto first = weighted_bounds[index]; '
            'const auto last = weighted_bounds[index + 1]; '
            'const auto actual = bypass_weighted(first, last); '
            'require(large.weighted.size() >= 3 * last && '
            'std::equal(actual.begin(), actual.end(), large.weighted.begin() + 3 * first, '
            'large.weighted.begin() + 3 * last),', main)
        print('History-cache cover: 9 slices, history once, lengths once, '
              'comparisons 1, 2, 0 (rest), 64 and 4 WMA ranges once each',
              flush=True)


if __name__ == '__main__':
    unittest.main()
