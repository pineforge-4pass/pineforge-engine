#!/usr/bin/env python3
"""Do the public strategies give the same trades on a Mac as on Linux?

``play`` takes one part of corpus/validation. It turns every strategy.pine into
C++ with a checkout of the converter (pineforge-codegen-oss), builds the library
and those strategies as scripts/run_corpus.sh does, runs them with
scripts/run_strategy.py, and writes the trade lists and what it used. The
committed generated.cpp and engine_trades.csv are removed first, so a strategy
that fails leaves no list behind.

``compare`` reads what the two systems wrote and compares the two lists of each
strategy byte for byte.

  python3 scripts/macos_parity.py play --codegen DIR --part 1 --parts 4 --out DIR
  python3 scripts/macos_parity.py compare --runs DIR --out DIR

.github/workflows/macos-parity.yml runs both. ``compare`` exits 0 when every
strategy has the same list on both systems and was turned into the same C++,
and 1 otherwise.
"""
from __future__ import annotations

import argparse
from concurrent.futures import ThreadPoolExecutor
import csv
import hashlib
import io
import json
import os
from pathlib import Path
import platform
import re
import shutil
import subprocess
import sys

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
MANIFEST = 'play.json'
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
        try:
            source = (folder / 'strategy.pine').read_text(encoding='utf-8')
            produced = transpile(source, filename='strategy.pine').encode('utf-8')
        except Exception as error:  # every failure belongs in the report
            strategies[name] = {'status': 'transpile failed',
                                'message': tail(f'{type(error).__name__}: {error}')}
            continue
        target.write_bytes(produced)
        strategies[name] = {'status': 'transpiled',
                            'cpp_sha256': hashlib.sha256(produced).hexdigest()}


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
    if returncode:
        print(tail(text, 60))
    for name in names:
        found = [library for library in LIBRARIES if (VALIDATION / name / library).is_file()]
        if found:
            strategies[name].update(status='built', library=found[0])
        else:
            errors = [line for line in text.splitlines()
                      if f'validation/{name}/' in line and 'error' in line]
            strategies[name].update(status='build failed',
                                    message=tail('\n'.join(errors[:8])) or tail(text))


def run_one(name: str, library: str, trades_out: Path) -> tuple[str, dict]:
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
    (trades_out / name).mkdir(parents=True, exist_ok=True)
    shutil.copyfile(trades, trades_out / name / 'engine_trades.csv')
    return name, {'status': 'ok'}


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
        build(transpiled, strategies, jobs, out / 'build.log')
    built = [name for name in asked if strategies[name]['status'] == 'built']
    if built:
        # Once, before the runs: two processes must not write the derived feeds.
        subprocess.run([sys.executable, '-B', 'scripts/derive_corpus_feeds.py'],
                       cwd=ROOT, check=True)
        with ThreadPoolExecutor(jobs) as pool:
            for name, result in pool.map(
                    lambda name: run_one(name, strategies[name]['library'], out / 'trades'),
                    built):
                strategies[name].update(result)
    commands = strategy_commands(built)
    manifest = {
        'system': platform.system(),
        'part': args.part,
        'parts': args.parts,
        'limit': args.limit,
        'engine': first_line('git', '-C', str(ROOT), 'rev-parse', 'HEAD'),
        'converter': first_line('git', '-C', str(args.codegen), 'rev-parse', 'HEAD'),
        'corpus': first_line('git', '-C', str(CORPUS), 'rev-parse', 'HEAD'),
        'versions': versions(),
        'compile_command': next(iter(commands.values()), ''),
        'flag_checked': len(commands),
        'without_flag': sorted(name for name, command in commands.items()
                               if SAME_FLAG not in command),
        'corpus_strategies': everything,
        'strategies': strategies,
    }
    (out / MANIFEST).write_text(json.dumps(manifest, indent=1, sort_keys=True) + '\n')
    ran = [name for name in asked if strategies[name]['status'] == 'ok']
    print(f'macos_parity: {len(ran)} of {len(asked)} strategies ran '
          f'(part {args.part} of {args.parts}, {len(everything)} in the corpus)')
    for name in asked:
        entry = strategies[name]
        if entry['status'] != 'ok':
            print(f'  {name}: {entry["status"]}: {tail(entry.get("message", ""), 2)}')
    return 0 if ran else 1


def trade_count(text: str) -> int:
    return len({row[0] for row in csv.reader(io.StringIO(text)) if row} - {'Trade #'})


def first_difference(left: str, right: str) -> tuple[str, str, str, str]:
    """(trade, column, value on the left, value on the right) where two lists part."""
    one = list(csv.reader(io.StringIO(left)))
    two = list(csv.reader(io.StringIO(right)))
    header = one[0] if one else []
    for index, (a, b) in enumerate(zip(one, two)):
        if a == b:
            continue
        for column in range(max(len(a), len(b))):
            x = a[column] if column < len(a) else ''
            y = b[column] if column < len(b) else ''
            if x != y:
                trade = 'header' if index == 0 else (a or b)[0]
                name = header[column] if column < len(header) else f'column {column + 1}'
                return trade, name, x, y
    if len(one) != len(two):
        longer = one if len(one) > len(two) else two
        row = longer[min(len(one), len(two))]
        return (row[0] if row else ''), '(one list ends here)', str(len(one)), str(len(two))
    return '', '(line ends or quoting)', '', ''


def new_side() -> dict:
    return {'strategies': {}, 'corpus': set(), 'corpus_commits': set(), 'limit': 0,
            'versions': [], 'commands': [], 'flag_checked': 0, 'without_flag': set()}


def load_runs(runs: Path) -> dict[str, dict]:
    """What each system wrote, its parts put together."""
    systems: dict[str, dict] = {}
    for path in sorted(runs.rglob(MANIFEST)):
        data = json.loads(path.read_text())
        side = systems.setdefault(data['system'], new_side())
        for name, entry in data['strategies'].items():
            entry['trades'] = path.parent / 'trades' / name / 'engine_trades.csv'
            side['strategies'][name] = entry
        side['corpus'].update(data['corpus_strategies'])
        side['corpus_commits'].add(data['corpus'])
        side['limit'] = max(side['limit'], data['limit'])
        side['flag_checked'] += data['flag_checked']
        side['without_flag'].update(data['without_flag'])
        for key, value in (('versions', data['versions']), ('commands', data['compile_command'])):
            if value and value not in side[key]:
                side[key].append(value)
    return systems


def cell(value: object) -> str:
    return ' '.join(str(value).split())


def table(headings: list[str], rows: list[tuple], most: int = 60) -> list[str]:
    out = ['| ' + ' | '.join(headings) + ' |', '|' + ' --- |' * len(headings)]
    out += ['| ' + ' | '.join(cell(value).replace('|', '\\|')[:200] for value in row) + ' |'
            for row in rows[:most]]
    if len(rows) > most:
        out.append(f'\n{len(rows) - most} more rows are in the kept files.')
    return out


def write_tsv(path: Path, headings: list[str], rows: list[tuple], first: str = '') -> None:
    lines = ([f'# {first}'] if first else []) + ['\t'.join(headings)]
    lines += ['\t'.join(cell(value) for value in row) for row in rows]
    path.write_text('\n'.join(lines) + '\n')


def compare(args: argparse.Namespace) -> int:
    out = args.out.resolve()
    out.mkdir(parents=True, exist_ok=True)
    systems = load_runs(args.runs.resolve())
    sides = {system: systems.get(system) or new_side() for system in (LINUX, MAC)}
    sampled = any(side['limit'] for side in sides.values())
    corpus = sorted(set().union(*(side['corpus'] for side in sides.values())))
    asked = sorted(set().union(*(side['strategies'] for side in sides.values())))
    expected = asked if sampled else corpus
    pinned, pinned_corpus = read_baseline()
    same, differences, cpp, failures, unusual = [], [], [], [], []
    for name in expected:
        entries = {system: side['strategies'].get(name) for system, side in sides.items()}
        for system, entry in entries.items():
            if entry is None:
                failures.append((name, NAMES[system], 'not played', ''))
            elif entry['status'] != 'ok':
                failures.append((name, NAMES[system], entry['status'], entry.get('message', '')))
        linux, mac = entries[LINUX], entries[MAC]
        if (linux and mac and linux.get('cpp_sha256') and mac.get('cpp_sha256')
                and linux['cpp_sha256'] != mac['cpp_sha256']):
            cpp.append((name, linux['cpp_sha256'], mac['cpp_sha256']))
        if linux and linux['status'] == 'ok':
            digest = trades_digest(linux['trades'].read_text(encoding='utf-8'))
            if pinned.get(f'validation/{name}/engine_trades.csv') != digest:
                unusual.append((name,))
        if linux and mac and linux['status'] == 'ok' and mac['status'] == 'ok':
            left, right = linux['trades'].read_bytes(), mac['trades'].read_bytes()
            if left == right:
                same.append(name)
            else:
                one, two = left.decode('utf-8'), right.decode('utf-8')
                differences.append((name, trade_count(one), trade_count(two),
                                    *first_difference(one, two)))
    headline = (f'{len(same)} of {len(expected)} strategies have the same trade list '
                'on Linux and on the Mac')
    scope = (f'A sample: {len(expected)} of the {len(corpus)} strategies of the corpus were played.'
             if sampled else f'All {len(corpus)} strategies of the corpus were asked for.')
    failed_names = sorted({row[0] for row in failures})
    columns = ['strategy', 'trades on Linux', 'trades on the Mac', 'first trade that differs',
               'column', 'value on Linux', 'value on the Mac']
    write_tsv(out / 'differences.tsv', columns, differences, headline)
    write_tsv(out / 'cpp-differences.tsv',
              ['strategy', 'C++ sha256 on Linux', 'C++ sha256 on the Mac'], cpp)
    write_tsv(out / 'failures.tsv', ['strategy', 'system', 'what', 'message'], failures)
    write_tsv(out / 'linux-not-baseline.tsv', ['strategy'], unusual)
    report = ['## Trade lists on Linux and on a Mac', '', f'**{headline}.** {scope}', '',
              f'- strategies whose C++ differs between the two systems (must be none): {len(cpp)}',
              f'- strategies that failed to build or to run: {len(failed_names)}',
              f'- Linux lists that differ from scripts/corpus_parity_baseline.txt: {len(unusual)}']
    commits = sorted(set().union(*(side['corpus_commits'] for side in sides.values())))
    if pinned_corpus not in commits or len(commits) != 1:
        report.append(f'- the baseline is of corpus {pinned_corpus}, the play of {", ".join(commits)}')
    for system, side in sides.items():
        report.append(f'- strategies compiled on {NAMES[system]} without {SAME_FLAG}: '
                      f'{len(side["without_flag"])} of {side["flag_checked"]} checked')
    if differences:
        report += ['', '### Lists that differ', ''] + table(columns, differences)
    if cpp:
        report += ['', '### C++ that differs', ''] + table(['strategy', 'Linux', 'Mac'], cpp)
    if failures:
        report += ['', '### Failed', ''] + table(['strategy', 'system', 'what', 'message'], failures)
    if unusual:
        report += ['', '### Linux lists that are not the baseline\'s', '',
                   ', '.join(row[0] for row in unusual[:60])]
    report += ['', '### What played', '']
    for system, side in sides.items():
        for found in side['versions']:
            report.append(f'- {NAMES[system]}: ' + ', '.join(cell(v) for v in found.values()))
    for system, side in sides.items():
        if side['commands']:
            report += ['', f'A strategy\'s compile command on {NAMES[system]}:', '',
                       '```', side['commands'][0], '```']
    text = '\n'.join(report) + '\n'
    (out / 'report.md').write_text(text)
    summary = os.environ.get('GITHUB_STEP_SUMMARY')
    if summary:
        with open(summary, 'a', encoding='utf-8') as handle:
            handle.write(text)
    print(headline)
    print(f'C++ differs: {len(cpp)}; failed: {len(failed_names)}; '
          f'Linux not the baseline: {len(unusual)}')
    for row in differences[:40]:
        print('  differs: ' + ' | '.join(cell(value) for value in row))
    for row in failures[:40]:
        print('  failed: ' + ' | '.join(cell(value)[:200] for value in row))
    return 0 if expected and len(same) == len(expected) and not cpp else 1


def main() -> int:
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
    two.add_argument('--out', type=Path, required=True)
    args = parser.parse_args()
    return play(args) if args.command == 'play' else compare(args)


if __name__ == '__main__':
    sys.exit(main())
