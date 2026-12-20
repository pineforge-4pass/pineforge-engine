"""Compare the registered CTest slices with the original C++ case populations."""
from collections import Counter
from pathlib import Path
import argparse
import re


TESTS = Path(__file__).resolve().parent
# Each tuple is one nonempty slice. The identities come from the original
# invocation lists, independently of the executable table being collected.
POPULATIONS = {
    'test_feed_projection_security': (
        'feed-projection-pages', (
            ('compare_feeds<false, 0>',), ('compare_feeds<false, 1>',),
            ('compare_feeds<false, 2>',), ('compare_feeds<true, 0>',),
            ('compare_feeds<true, 1>',), ('compare_feeds<true, 2>',),
            ('doors_and_failure_atomicity', 'tape_capacity_admission'),
        )),
}


def read_sources(paths):
    return [path.read_text(encoding='utf-8') for path in paths]


def equal(what, actual, expected):
    if actual != expected:
        raise ValueError(f'NOT COMPARED: {what}: expected {expected!r}, found {actual!r}')


def check(family):
    fragment, expected = POPULATIONS[family]
    count = len(expected)
    cpp, cmake, lane = read_sources((
        TESTS / (family + '.cpp'), TESTS / 'CMakeLists.txt',
        TESTS / 'lanes.d' / (fragment + '.cmake')))
    cmake, lane = (re.sub(r'#[^\n]*', '', s) for s in (cmake, lane))
    rows = re.findall(rf'add_test\(NAME ({family}(?:_\w+)?)\s+COMMAND\s+([^)]*)\)',
                      cmake + '\n' + lane)
    registered = [(name, ' '.join(command.split())) for name, command in rows]
    wanted = [(f'{family}_slice_{i}', f'{family} --slice {i}/{count}')
              for i in range(1, count + 1)]
    wanted.append((f'{family}_slices_cover',
                   '${Python3_EXECUTABLE} ${PROJECT_SOURCE_DIR}/tests/ctest_population_split.py '
                   + family))
    equal('registered commands', Counter(registered), Counter(wanted))
    equal('shared executable', lane.count(f'pineforge_add_unit_test({family})'), 1)
    default_row = r'add_test\(NAME \$\{test_name\} COMMAND \$\{test_name\}\)'
    generic = re.findall(r'elseif\((NOT test_name STREQUAL "test_l4g_runtime_budget"[^)]*)\)\s*'
                         rf'(?:{default_row}|if\(ARGC EQUAL 1 OR NOT _pf_unit_NO_DEFAULT_ROW\)'
                         rf'\s*{default_row}\s*endif\(\))', cmake)
    equal('generic CTest registration', len(generic), 1)
    equal('plain CTest row excluded', f'AND NOT test_name STREQUAL "{family}"' in generic[0], True)

    cpp = re.sub(r'//[^\n]*|/\*.*?\*/', '', cpp, flags=re.DOTALL)
    equal('selector denominator', re.findall(r'constexpr int kSliceCount = (\d+);', cpp),
          [str(count)])
    tables = re.findall(r'constexpr Case kCases\[\] = \{(.*?)\n\};', cpp, re.DOTALL)
    equal('execution tables', len(tables), 1)
    parts = [[] for _ in expected]
    for line in tables[0].strip().splitlines():
        row = re.fullmatch(r'\s*\{(\w+(?:<\w+, \d+>)?), ([1-9])\},', line)
        if not row or int(row[2]) > count:
            raise ValueError(f'NOT COMPARED: expected case and slice 1..{count}, found {line!r}')
        parts[int(row[2]) - 1].append(row[1])
    equal('dispatch through the selected table',
          bool(re.search(r'for \(const auto& entry : kCases\) \{\s*'
                         r'if \(slice != 0 && entry\.slice != slice\) continue;\s*'
                         r'\+\+selected;\s*entry\.run\((?:input|large)?\);\s*\}', cpp)), True)
    for i, (part, original) in enumerate(zip(parts, expected), 1):
        equal(f'slice {i}/{count}', part, list(original))
    actual = Counter(name for part in parts for name in part)
    original_count = {'test_feed_projection_security': 8}[family]
    equal('case count', len(actual), original_count)
    equal('each case occurs once', set(actual.values()), {1})
    print(f'{family}: original={original_count}, per slice={list(map(len, parts))}, '
          f'union={len(actual)}')


if __name__ == '__main__':
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('family', choices=POPULATIONS)
    check(parser.parse_args().family)
