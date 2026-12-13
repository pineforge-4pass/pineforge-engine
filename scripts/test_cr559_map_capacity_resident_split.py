#!/usr/bin/env python3
"""Check the resident map's standalone put ranges and each part's scan."""
from pathlib import Path
import re
import unittest


ROOT = Path(__file__).resolve().parents[1]
PREFIX = 'test_cr559_map_capacity_resident'


def read_sources():
    paths = (ROOT / f'tests/{PREFIX}.cpp',
             ROOT / 'tests/CMakeLists.txt',
             ROOT / 'tests/lanes.d/map-capacity.cmake')
    print('Resident-map cover sources:\n' + '\n'.join(map(str, paths)), flush=True)
    resolved = tuple(path.resolve() for path in paths)
    print('Resident-map cover reads:\n' + '\n'.join(map(str, resolved)), flush=True)
    for path in paths + resolved:
        if (path.name.endswith('.env')
                or any(part in ('.ssh', '.aws', '.codex') for part in path.parts)
                or '/.config/zsh/keys/' in str(path) + '/'
                or '/.config/pineforge/' in str(path) + '/'):
            raise ValueError(f'refusing protected path: {path}')
    return tuple(path.read_text(encoding='utf-8') for path in resolved)


class ResidentMapSlicesCover(unittest.TestCase):
    def test_resident_ranges_and_scan(self):
        cpp, cmake, fragment = read_sources()
        code = re.sub(r'//[^\n]*|/\*.*?\*/', '', cpp, flags=re.S)
        cmake = re.sub(r'#[^\n]*', '', cmake)
        fragment = re.sub(r'#[^\n]*', '', fragment)
        counts = re.findall(r'constexpr int kSliceCount = (\d+);', code)
        self.assertEqual(counts, ['2'])
        count = int(counts[0])
        # The helper passes the final part explicitly under the original name.
        parts = [(f'{PREFIX}_slice_{i}', [PREFIX, '--slice', f'{i}/{count}'])
                 for i in range(1, count)]
        cover = (f'{PREFIX}_slices_cover', [
            '${Python3_EXECUTABLE}', f'${{PROJECT_SOURCE_DIR}}/scripts/{PREFIX}_split.py'])
        rows = re.findall(rf'add_test\(\s*NAME\s+({PREFIX}\w*)\s+COMMAND\s+([^)]+)\)',
                          fragment)
        self.assertCountEqual([(name, command.split()) for name, command in rows],
                              [*parts, cover])

        self.assertEqual(fragment.count(f'pineforge_add_unit_test({PREFIX})'), 1)
        helper, = re.findall(r'function\(pineforge_add_unit_test test_name\)(.*?)endfunction\(\)',
                             cmake, re.S)
        self.assertIn(f'elseif(test_name STREQUAL "{PREFIX}") '
                      'add_test(NAME ${test_name} COMMAND ${test_name} '
                      f'--slice {count}/{count})', ' '.join(helper.split()))
        self.assertNotRegex(cmake, rf'add_test\(\s*NAME\s+{PREFIX}\w*\b')
        properties = re.findall(r'set_tests_properties\(([^)]*?)\bPROPERTIES\s+([^)]*)\)',
                                fragment, re.S)
        workers = [PREFIX] + [name for name, _ in parts]
        self.assertCountEqual([(name, props.split()) for names, props in properties
                               for name in names.split() if name.startswith(PREFIX)],
                              [(name, ['LABELS', 'slow']) for name in workers])

        # The setup in the full row joins transactions only up to the split.
        # Each pair must still have one standalone put in the two rows.
        table, = re.findall(r'kParts\[\]\s*=\s*\{(.*?)\};', code, re.S)
        ranges = [tuple(map(int, item)) for item in
                  re.findall(r'\{\s*(\d+)\s*,\s*(\d+)\s*,\s*(\d+)\s*\}', table)]
        self.assertEqual([part for part, _, _ in ranges], list(range(1, count + 1)))
        end = 0
        for _, first, last in ranges:
            self.assertEqual(first, end)
            self.assertGreater(last, first)
            end = last
        self.assertEqual(end, 1000000)
        self.assertGreater(ranges[0][2], 120000)
        code = ' '.join(code.split())
        self.assertIn('if (slice == 0) return run({0, 0, kParts[kSliceCount - 1].end});', code)
        self.assertIn('for (const auto& part : kParts) { '
                      'if (slice != 0 && part.slice != slice) continue; '
                      'return run(part);', code)
        self.assertIn('checkpoints[] = {1, 4096, 4097, 50000, 50001, 120000, part.end}; '
                      'for (const auto wanted : checkpoints) { '
                      'if (inserted < part.first) { auto batch = session.store.scope(); '
                      'fill_to(std::min(wanted, part.first)); batch.commit(); } '
                      'fill_to(wanted);', code)
        self.assertNotIn('if (part.slice == kSliceCount)', code)
        self.assertIn('const auto reads_before = session.store.read_calls; '
                      'for (cr559::Scalar index = 0; index < inserted; ++index) '
                      'cr559::require(map.get(cr559::key_for(index)) == cr559::value_for(index),',
                      code)
        print(f'Resident-map cover: {count} slices, {end} standalone puts, '
              'each part scans its map', flush=True)


if __name__ == '__main__':
    unittest.main()
