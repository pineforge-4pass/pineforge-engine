#!/usr/bin/env python3
"""Do the strategies of the corpus give the same trades on a Mac as on Linux?

``play`` takes one part of corpus/validation. It turns every strategy.pine into
C++ with a checkout of the converter (pineforge-codegen-oss), builds the library
and those strategies as scripts/run_corpus.sh does, and runs them with
scripts/run_strategy.py. The committed generated.cpp and engine_trades.csv are
removed first, so a strategy that fails leaves no list behind.

Anybody can read what a workflow prints and keeps. So a strategy is a number
here, the place of its folder in name order from 1 on, and ``play`` prints and
writes to --out no name, no message and no row: only how each strategy ended and
the sums of its C++ and of its trade list. The names with their messages are in
build-macos-parity/details.json, which stays on the machine.

``compare`` holds the sums of the two systems against each other. It names the
strategies whose lists differ, with the first line and the columns that do, and
those that have no list on one side.

  python3 scripts/macos_parity.py play --codegen DIR --part 1 --parts 4 --out DIR
  python3 scripts/macos_parity.py compare --runs DIR

.github/workflows/macos-parity.yml runs both. ``compare`` exits 0 when every
strategy has the same list on both systems and was turned into the same C++,
and 1 otherwise.
"""
from __future__ import annotations

import argparse
from concurrent.futures import ThreadPoolExecutor
import contextlib
import csv
import hashlib
import hmac
import io
from itertools import zip_longest
import json
import os
from pathlib import Path
import platform
import re
import subprocess
import sys
from types import TracebackType

ROOT = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(ROOT / 'scripts'))
from corpus_trades_identity import read_baseline, trades_digest  # noqa: E402
from validate_corpus_sha import strategy_target  # noqa: E402

CORPUS = ROOT / 'corpus'
VALIDATION = CORPUS / 'validation'
MINUTE_BARS = CORPUS / 'data' / 'ohlcv_ETH-USDT-USDT_1m.csv'
BUILD = ROOT / 'build-macos-parity'
LINUX, MAC = 'Linux', 'Darwin'  # platform.system()
NAMES = {LINUX: 'Linux', MAC: 'the Mac'}
LIBRARIES = ('strategy.so', 'strategy.dylib')
SUMS = 'sums.json'
DETAILS = 'details.json'
SAME_FLAG = '-ffp-contract=off'


def corpus_strategies() -> list[str]:
    """The folders scripts/run_corpus.sh runs, in name order."""
    return sorted(path.name for path in VALIDATION.iterdir()
                  if path.is_dir() and ((path / 'strategy.pine').is_file()
                                        or (path / 'generated.cpp').is_file()))


def choose(names: list[str], part: int, parts: int, limit: int) -> list[str]:
    """Every parts-th folder from the part-th on; a limit spreads a sample over them."""
    chosen = names[part - 1::parts]
    if limit and len(chosen) > limit:
        chosen = chosen[::len(chosen) // limit][:limit]
    return chosen


def tail(text: str, lines: int = 8) -> str:
    return '\n'.join(line[:300] for line in text.strip().splitlines()[-lines:])


def first_line(*command: str) -> str:
    result = subprocess.run(command, capture_output=True, text=True, errors='replace')
    lines = result.stdout.strip().splitlines()
    return lines[0] if result.returncode == 0 and lines else ''


def transpile_all(names: list[str], codegen: Path, strategies: dict) -> None:
    sys.path.insert(0, str(codegen))
    from pineforge_codegen import transpile

    for name in names:
        folder = VALIDATION / name
        target = folder / 'generated.cpp'
        target.unlink(missing_ok=True)
        said = io.StringIO()  # a warning of the converter can hold a line of the strategy
        try:
            source = (folder / 'strategy.pine').read_text(encoding='utf-8')
            with contextlib.redirect_stdout(said), contextlib.redirect_stderr(said):
                produced = transpile(source, filename='strategy.pine').encode('utf-8')
        except Exception as error:  # every failure belongs in the details
            strategies[name] = {'status': 'transpile failed',
                                'message': tail(f'{type(error).__name__}: {error}')}
            continue
        target.write_bytes(produced)
        strategies[name] = {'status': 'transpiled',
                            'cpp_sha256': hashlib.sha256(produced).hexdigest()}
        if said.getvalue():
            strategies[name]['said'] = tail(said.getvalue())


def build(names: list[str], strategies: dict, jobs: int, log: Path) -> None:
    """The library and these strategies; one that does not compile stops no other."""
    targets = [strategy_target(f'validation/{name}') for name in names]
    configure = [
        'cmake', '-S', str(ROOT), '-B', str(BUILD), '-G', 'Ninja',
        '-DCMAKE_BUILD_TYPE=Release', '-DCMAKE_EXPORT_COMPILE_COMMANDS=ON',
        '-DPINEFORGE_BUILD_TESTS=OFF', '-DPINEFORGE_BUILD_TUTORIAL=OFF',
        '-DPINEFORGE_BUILD_CORPUS_STRATEGIES=ON',
        '-DPINEFORGE_CORPUS_PARITY_SUBSET_TARGETS=' + ';'.join(targets), '-Wno-dev',
    ]
    compile_all = [
        'cmake', '--build', str(BUILD), '--target', 'pineforge_corpus_parity_subset',
        '--parallel', str(jobs), '--', '-k', '0',
    ]
    with log.open('wb') as out:
        for command in (configure, compile_all):
            returncode = subprocess.run(command, cwd=ROOT, stdout=out,
                                        stderr=subprocess.STDOUT).returncode
            if returncode:
                break
    text = log.read_text(errors='replace')
    for name in names:
        found = [library for library in LIBRARIES if (VALIDATION / name / library).is_file()]
        if found:
            strategies[name].update(status='built', library=found[0])
        else:
            errors = [line for line in text.splitlines()
                      if f'validation/{name}/' in line and 'error' in line]
            strategies[name].update(status='build failed',
                                    message=tail('\n'.join(errors[:8])) or tail(text))


def derive_feeds() -> None:
    """Once, before the runs: two processes must not write the derived feeds.

    What it says can name a price file, so it goes into a log of the build folder."""
    log = BUILD / 'feeds.log'
    with log.open('wb') as out:
        result = subprocess.run([sys.executable, '-B', 'scripts/derive_corpus_feeds.py'],
                                cwd=ROOT, stdout=out, stderr=subprocess.STDOUT)
    if result.returncode:
        raise RuntimeError(f'the feeds were not derived, see {BUILD.name}/{log.name}')


def run_one(name: str, library: str) -> tuple[str, dict]:
    """Run one strategy as scripts/run_corpus.sh runs it: from the bar before
    the first recorded trade where nothing says when the recorded run began, and
    with the finer bars for the bar magnifier unless its notes set the samples."""
    trades = VALIDATION / name / 'engine_trades.csv'
    trades.unlink(missing_ok=True)
    notes = VALIDATION / name / 'inputs.json'
    own_samples = notes.is_file() and '"magnifier_' in notes.read_text(encoding='utf-8')
    command = [sys.executable, '-B', 'scripts/run_strategy.py',
               f'corpus/validation/{name}', '--so-name', library,
               '--disable-trading-before-window']
    result = subprocess.run(command, cwd=ROOT, capture_output=True, text=True,
                            errors='replace',
                            env={**os.environ, 'PINEFORGE_CORPUS_PARITY': '1',
                                 'PINEFORGE_RUN_MAGNIFIER_FEED':
                                     '' if own_samples else str(MINUTE_BARS)})
    if result.returncode or not trades.is_file():
        return name, {'status': 'run failed',
                      'message': tail(result.stdout + result.stderr)
                      or f'exit {result.returncode}'}
    return name, {'status': 'ok'}


def list_sums(folder: Path) -> dict:
    """The sum of a trade list, and one for each of its lines and columns.

    A line is short enough to be guessed from its sum. So these are keyed with the
    strategy's own source, and say nothing to somebody who does not have it."""
    trades = folder / 'engine_trades.csv'
    text = trades.read_text(encoding='utf-8')
    key = (folder / 'strategy.pine').read_bytes()

    def keyed(value: str) -> str:
        return hmac.new(key, value.encode('utf-8'), hashlib.sha256).hexdigest()[:12]

    columns = zip_longest(*csv.reader(io.StringIO(text)), fillvalue='')
    return {'trades_sha256': hashlib.sha256(trades.read_bytes()).hexdigest(),
            'digest': trades_digest(text),
            'lines': [keyed(line) for line in text.splitlines()],
            'columns': [[column[0], keyed('\n'.join(column))] for column in columns]}


def versions() -> dict[str, str]:
    """The system, processor and compiler that played."""
    if platform.system() == MAC:
        system = (f'macOS {first_line("sw_vers", "-productVersion")} '
                  f'({first_line("sw_vers", "-buildVersion")})')
        processor = first_line('sysctl', '-n', 'machdep.cpu.brand_string')
    else:
        system = next((line.split('=', 1)[1].strip('"')
                       for line in Path('/etc/os-release').read_text().splitlines()
                       if line.startswith('PRETTY_NAME=')), platform.system())
        processor = next((line.split(':', 1)[1].strip()
                          for line in Path('/proc/cpuinfo').read_text().splitlines()
                          if line.startswith('model name')), '')
    cache = BUILD / 'CMakeCache.txt'
    compiler = re.search(r'^CMAKE_CXX_COMPILER:[A-Z]+=(.*)$',
                         cache.read_text(errors='replace'), re.MULTILINE) if cache.is_file() else None
    return {
        'system': system,
        'machine': platform.machine(),
        'processor': processor,
        'compiler': first_line(compiler.group(1), '--version') if compiler else '',
        'python': platform.python_version(),
    }


def strategy_commands(names: list[str]) -> dict[str, str]:
    """How each of these strategies was compiled."""
    database = BUILD / 'compile_commands.json'
    if not database.is_file():
        return {}
    commands = {}
    for entry in json.loads(database.read_text()):
        source = Path(entry['file'])
        if source.name == 'generated.cpp' and source.parent.name in names:
            commands[source.parent.name] = (entry.get('command')
                                            or ' '.join(entry.get('arguments', [])))
    return commands


def play(args: argparse.Namespace) -> int:
    out = args.out.resolve()
    out.mkdir(parents=True, exist_ok=True)
    BUILD.mkdir(parents=True, exist_ok=True)
    everything = corpus_strategies()
    asked = choose(everything, args.part, args.parts, args.limit)
    if not asked:
        print('macos_parity: the corpus has no strategy to play', file=sys.stderr)
        return 2
    jobs = os.cpu_count() or 1
    strategies: dict[str, dict] = {}
    transpile_all(asked, args.codegen.resolve(), strategies)
    transpiled = [name for name in asked if strategies[name]['status'] == 'transpiled']
    if transpiled:
        build(transpiled, strategies, jobs, BUILD / 'build.log')
    built = [name for name in asked if strategies[name]['status'] == 'built']
    if built:
        derive_feeds()
        with ThreadPoolExecutor(jobs) as pool:
            for name, result in pool.map(
                    lambda name: run_one(name, strategies[name]['library']), built):
                strategies[name].update(result)
    commands = strategy_commands(built)
    numbers = {name: number for number, name in enumerate(everything, 1)}
    (BUILD / DETAILS).write_text(json.dumps(
        {'numbers': {numbers[name]: name for name in asked},
         'strategies': strategies, 'compile_commands': commands}, indent=1) + '\n')
    sums = {}
    for name in asked:
        entry = strategies[name]
        sums[numbers[name]] = {'status': entry['status'],
                               'cpp_sha256': entry.get('cpp_sha256', '')}
        if entry['status'] == 'ok':
            sums[numbers[name]].update(list_sums(VALIDATION / name))
    pinned = read_baseline()[0]
    kept = {
        'system': platform.system(),
        'limit': args.limit,
        'engine': first_line('git', '-C', str(ROOT), 'rev-parse', 'HEAD'),
        'converter': first_line('git', '-C', str(args.codegen), 'rev-parse', 'HEAD'),
        'corpus': first_line('git', '-C', str(CORPUS), 'rev-parse', 'HEAD'),
        'versions': versions(),
        'flag_checked': len(commands),
        'without_flag': sum(SAME_FLAG not in command for command in commands.values()),
        'corpus_strategies': len(everything),
        'not_baseline': [
            numbers[name] for name in asked if strategies[name]['status'] == 'ok'
            and pinned.get(f'validation/{name}/engine_trades.csv') != sums[numbers[name]]['digest']],
        'strategies': sums,
    }
    (out / SUMS).write_text(json.dumps(kept) + '\n')
    ran = [name for name in asked if strategies[name]['status'] == 'ok']
    print(f'macos_parity: {len(ran)} of {len(asked)} strategies ran '
          f'(part {args.part} of {args.parts}, {len(everything)} in the corpus)')
    for name in asked:
        if strategies[name]['status'] != 'ok':
            print(f'  number {numbers[name]}: {strategies[name]["status"]}')
    if len(ran) < len(asked):
        print(f'  names and messages: {BUILD.name}/{DETAILS}')
    return 0 if ran else 1


def new_side() -> dict:
    return {'strategies': {}, 'versions': [], 'flag_checked': 0, 'without_flag': 0,
            'not_baseline': []}


def where_they_part(linux: dict, mac: dict) -> tuple[int, str]:
    """The first line in which two lists differ, and every column that does."""
    pairs = zip_longest(linux['lines'], mac['lines'])
    first = next((line for line, (one, two) in enumerate(pairs, 1) if one != two), 0)
    one, two = dict(linux['columns']), dict(mac['columns'])
    return first, ', '.join(title for title in {**one, **two} if one.get(title) != two.get(title))


def cell(value: object) -> str:
    return ' '.join(str(value).split())


def table(headings: list[str], rows: list[tuple]) -> list[str]:
    out = ['', '| ' + ' | '.join(headings) + ' |', '|' + ' --- |' * len(headings)]
    return out + ['| ' + ' | '.join(cell(value) for value in row) + ' |' for row in rows]


def compare(args: argparse.Namespace) -> int:
    sides = {LINUX: new_side(), MAC: new_side()}
    sources, corpus, limit = set(), 0, 0
    for path in sorted(args.runs.resolve().rglob(SUMS)):
        part = json.loads(path.read_text())
        side = sides[part['system']]
        side['strategies'].update(
            {int(number): entry for number, entry in part['strategies'].items()})
        side['flag_checked'] += part['flag_checked']
        side['without_flag'] += part['without_flag']
        side['not_baseline'] += part['not_baseline']
        if part['versions'] not in side['versions']:
            side['versions'].append(part['versions'])
        sources.add((part['engine'], part['converter'], part['corpus']))
        corpus, limit = max(corpus, part['corpus_strategies']), max(limit, part['limit'])
    asked = set().union(*(side['strategies'] for side in sides.values()))
    expected = sorted(asked) if limit else list(range(1, corpus + 1))
    same, differences, cpp, missing = [], [], [], []
    for number in expected:
        linux, mac = (sides[system]['strategies'].get(number) for system in (LINUX, MAC))
        for system, entry in ((LINUX, linux), (MAC, mac)):
            if entry is None or entry['status'] != 'ok':
                missing.append((number, NAMES[system], entry['status'] if entry else 'not played'))
        if linux and mac and linux['cpp_sha256'] != mac['cpp_sha256']:
            cpp.append((number,))
        if linux and mac and linux['status'] == 'ok' and mac['status'] == 'ok':
            if linux['trades_sha256'] == mac['trades_sha256']:
                same.append(number)
            else:
                differences.append((number, *where_they_part(linux, mac)))
    without = len({row[0] for row in missing})
    headline = (f'{len(same)} of {len(expected)} strategies have the same trade list '
                'on Linux and on the Mac')
    report = [f'**{headline}**, {len(differences)} have another one, '
              f'{without} have none on one side.', '',
              f'- strategies whose C++ differs between the two systems (must be none): {len(cpp)}',
              '- Linux lists that differ from scripts/corpus_parity_baseline.txt: '
              f'{len(sides[LINUX]["not_baseline"])}']
    if limit:
        report.append(f'- a sample: {len(expected)} of the {corpus} strategies of the corpus')
    if len(sources) != 1:
        report.append(f'- the parts are of {len(sources)} different sources (must be one)')
    pinned = read_baseline()[1]
    if any(commit != pinned for _, _, commit in sources):
        report.append(f'- that baseline is of another corpus: {pinned}')
    for system, side in sides.items():
        report.append(f'- strategies compiled on {NAMES[system]} without {SAME_FLAG}: '
                      f'{side["without_flag"]} of {side["flag_checked"]} checked')
    if differences:
        report += table(['another list', 'first line', 'columns'], differences)
    if cpp:
        report += table(['another C++'], cpp)
    if missing:
        report += table(['no list', 'system', 'what'], missing)
    report.append('')
    for engine, converter, commit in sorted(sources):
        report.append(f'- engine {engine}, converter {converter}, corpus {commit}')
    for system, side in sides.items():
        for found in side['versions']:
            report.append(f'- {NAMES[system]}: ' + ', '.join(cell(value) for value in found.values()))
    text = '\n'.join(['## Trade lists on Linux and on a Mac', '', *report]) + '\n'
    print(text, end='')
    summary = os.environ.get('GITHUB_STEP_SUMMARY')
    if summary:
        with open(summary, 'a', encoding='utf-8') as handle:
            handle.write(text)
    return 0 if expected and len(same) == len(expected) and not cpp and len(sources) == 1 else 1


def tell_kind_and_place(kind: type, error: BaseException, trace: TracebackType) -> None:
    """For a machine whose log is public: the text of an error can hold a name."""
    while trace.tb_next:
        trace = trace.tb_next
    place = Path(trace.tb_frame.f_code.co_filename).name
    print(f'macos_parity: {kind.__name__} in line {trace.tb_lineno} of {place}', file=sys.stderr)


def main() -> int:
    if os.environ.get('GITHUB_ACTIONS'):
        sys.excepthook = tell_kind_and_place
    parser = argparse.ArgumentParser(description=__doc__,
                                     formatter_class=argparse.RawDescriptionHelpFormatter)
    commands = parser.add_subparsers(dest='command', required=True)
    one = commands.add_parser('play', help='transpile, build and run one part of the corpus')
    one.add_argument('--codegen', type=Path, required=True, help='checkout of the converter')
    one.add_argument('--part', type=int, default=1)
    one.add_argument('--parts', type=int, default=1)
    one.add_argument('--limit', type=int, default=0,
                     help='play only this many strategies, spread over the part')
    one.add_argument('--out', type=Path, required=True)
    two = commands.add_parser('compare', help='compare what Linux and the Mac wrote')
    two.add_argument('--runs', type=Path, required=True,
                     help='folder that holds what the plays wrote')
    args = parser.parse_args()
    return play(args) if args.command == 'play' else compare(args)


if __name__ == '__main__':
    sys.exit(main())
