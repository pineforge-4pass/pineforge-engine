#!/usr/bin/env python3
"""Check the calc-on-fill bar partition without running the disk store."""
from pathlib import Path
import re
import unittest


ROOT = Path(__file__).resolve().parents[1]
PREFIX = 'test_cr559_map_capacity_calc_on_fill'


def read_sources():
    paths = (ROOT / f'tests/{PREFIX}.cpp',
             ROOT / 'tests/CMakeLists.txt',
             ROOT / 'tests/lanes.d/map-capacity.cmake')
    print('Fill-map cover sources:\n' + '\n'.join(map(str, paths)), flush=True)
    resolved = tuple(path.resolve() for path in paths)
    print('Fill-map cover reads:\n' + '\n'.join(map(str, resolved)), flush=True)
    for path in paths + resolved:
        if (path.name.endswith('.env')
                or any(part in ('.ssh', '.aws', '.codex') for part in path.parts)
                or '/.config/zsh/keys/' in str(path) + '/'
                or '/.config/pineforge/' in str(path) + '/'):
            raise ValueError(f'refusing protected path: {path}')
    return tuple(path.read_text(encoding='utf-8') for path in resolved)


class FillMapSlicesCover(unittest.TestCase):
    def test_each_bar_once(self):
        cpp, cmake, fragment = read_sources()
        code = ' '.join(re.sub(r'//[^\n]*|/\*.*?\*/', '', cpp, flags=re.S).split())
        cmake = re.sub(r'#[^\n]*', '', cmake)
        fragment = re.sub(r'#[^\n]*', '', fragment)
        counts = re.findall(r'constexpr int kSliceCount = (\d+);', code)
        self.assertEqual(counts, ['5'])
        count = int(counts[0])

        # Match each registered name to its actual executable and argument.
        rows = re.findall(rf'add_test\(\s*NAME\s+({PREFIX}\w*)\s+COMMAND\s+([^)]+)\)',
                          fragment)
        expected = [(f'{PREFIX}_slice_{i}', [PREFIX, '--slice', f'{i}/{count}'])
                    for i in range(1, count + 1)]
        expected.append((f'{PREFIX}_slices_cover', [
            '${Python3_EXECUTABLE}', f'${{PROJECT_SOURCE_DIR}}/scripts/{PREFIX}_split.py']))
        self.assertCountEqual([(name, command.split()) for name, command in rows], expected)
        self.assertCountEqual(re.findall(rf'add_test\(\s*NAME\s+({PREFIX}\w*)\b',
                                         cmake + '\n' + fragment),
                              [name for name, _ in expected])
        self.assertEqual(fragment.count(f'pineforge_add_unit_test({PREFIX})'), 1)
        helper, = re.findall(r'function\(pineforge_add_unit_test test_name\)(.*?)endfunction\(\)',
                             cmake, re.S)
        self.assertIn(f'AND NOT test_name STREQUAL "{PREFIX}"', helper)

        # The CLI and the bar selector use the same one-based numbering.
        self.assertIn('int slice = 0; if (argc != 1)', code)
        self.assertIn("slice = argv[2][0] - '0';", code)
        self.assertIn('GrowthFillHost host(slice);', code)
        self.assertIn('GrowthFillHost(int selected_slice) : slice(selected_slice)', code)
        self.assertIn('int commits = 0;', code)
        self.assertEqual(code.count('++commits;'), 1)
        self.assertRegex(code, r'void commit_script_state\(\) override \{ [^{}]*\+\+commits; \}')
        self.assertIn('constexpr auto kParts = [] { std::array<Part, kSliceCount> parts{}; '
                      'for (int i = 0; i < kSliceCount; ++i) parts[i].slice = i + 1; '
                      'return parts; }();', code)
        self.assertEqual(code.count('% kSliceCount'), 1)
        self.assertIn('bool owns_bar() const { for (const auto& part : kParts) { '
                      'if (slice != 0 && part.slice != slice) continue; '
                      'if (commits % kSliceCount == part.slice - 1) return true; '
                      '} return false; }', code)
        self.assertEqual(code.count('if (owns_bar())'), 2)
        self.assertIn('if (owns_bar()) apply(change); else pending_.push_back(change);', code)
        self.assertIn('if (owns_bar()) { map_.restore(*checkpoint_); '
                      'cr559::exact(map_, model_); cr559::exact(alias_, model_); '
                      '++own_restores; } else { pending_.clear(); } ++restores;', code)
        print(f'Fill-map cover: {count} slices, each bar and its restores owned once',
              flush=True)


if __name__ == '__main__':
    unittest.main()
