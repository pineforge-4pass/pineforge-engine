#!/usr/bin/env python3
"""Check the ready programs for live prices; scripts/build_prebuilt_live.sh runs both commands.

  check_live_programs.py system PROGRAM...
      A program has to start wherever the release's archives do: it may need the C and
      C++ runtime only, and no glibc newer than theirs.
  check_live_programs.py play ARCHIVE EXCHANGE STRATEGY
      What a stranger does, on a machine without a compiler and without a network: unpack
      ARCHIVE, start both programs and send recorded prices through both into a ledger.
      EXCHANGE is the tests folder of pineforge-feed; its stand-in exchange serves the
      prices on this machine. STRATEGY is the engine's compiled example.
"""
from contextlib import closing
import json
from pathlib import Path
import re
import shutil
import sqlite3
import subprocess
import sys
import tarfile
import tempfile
import threading

from check_prebuilt_glibc import CEILING, numeric_version, version_exceeds_ceiling


RUNTIME = re.compile(r'(ld-linux[\w-]*|libc|libdl|libgcc_s|libm|libpthread|librt|libstdc\+\+)\.so\.\d+')
COMPILERS = ('cc', 'c++', 'gcc', 'g++', 'clang', 'clang++')


def system_findings(table: str) -> list[str]:
    """What a program asks of the system beyond that, read from readelf's table of it."""
    needed = re.findall(r'\(NEEDED\)\s+Shared library: \[(.+)\]', table)
    findings = [] if needed else ['names no library, so this is no table of a dynamic program']
    findings += [f'needs {name}' for name in needed if not RUNTIME.fullmatch(name)]
    for name in sorted(set(re.findall(r'\bName: (GLIBC_\S+)', table))):
        version = numeric_version(name)
        if version is None or version_exceeds_ceiling(version):
            findings.append(f'needs {name}, but glibc {".".join(map(str, CEILING))} has to do')
    return findings


def system(programs: list[str]) -> None:
    for program in programs:
        table = subprocess.run(['readelf', '--wide', '--dynamic', '--version-info', program],
                               check=True, stdout=subprocess.PIPE, text=True).stdout
        findings = system_findings(table)
        if findings:
            raise SystemExit(f'{program} ' + '; '.join(findings))
        print(f'{program} needs the C and C++ runtime only')


def play(archive: str, exchange: str, strategy: str) -> None:
    compilers = [name for name in COMPILERS if shutil.which(name)]
    if compilers:
        raise SystemExit(f'a stranger has no compiler, but here is {", ".join(compilers)}')
    with tempfile.TemporaryDirectory() as folder:
        root = Path(folder)
        with tarfile.open(archive) as packed:
            packed.extractall(root, filter='data')
        programs, = root.glob('*/bin')
        feed, live = str(programs / 'pineforge-feed'), str(programs / 'pineforge-live')
        subprocess.run([feed, '--version'], check=True)
        subprocess.run([live, '--help'], check=True)

        # The stand-in reads the program's path from the command line while it is loaded.
        sys.path.insert(0, exchange)
        sys.argv = ['mock_venue', feed]
        import mock_venue
        server = mock_venue.MockServer([[mock_venue.candle(240000)]])
        threading.Thread(target=server.serve_forever, daemon=True).start()
        venue, market, symbol = mock_venue.VENUES[server.venue]
        origin = f'127.0.0.1:{server.server_address[1]}'

        warmup, ledger = root / 'warmup.csv', root / 'orders.sqlite3'
        warmup.write_text('timestamp,open,high,low,close,volume\n60000,10,10,10,10,1\n')
        # Three closed minutes follow the warmup. The example orders at the end of the
        # first one, and the order is filled at the open of the second.
        prices = subprocess.Popen(
            [feed, 'run', '--venue', venue, '--market', market, '--symbol', symbol, '--mode', 'bars',
             '--state-dir', str(root / 'feed-state'), '--start', '120000', '--max-messages', '3',
             '--rest-url', f'http://{origin}', '--ws-url', f'ws://{origin}', '--allow-insecure-http'],
            stdout=subprocess.PIPE)
        played = subprocess.run(
            [live, 'run', '--strategy', strategy, '--warmup', str(warmup), '--mode', 'bars',
             '--script-tf', '1', '--feed', '-', '--ledger', str(ledger), '--symbol', f'TEST:{symbol}'],
            stdin=prices.stdout, stdout=subprocess.PIPE, text=True, timeout=300)
        prices.stdout.close()
        codes = prices.wait(timeout=300), played.returncode
        if codes != (0, 0):
            raise SystemExit(f'pineforge-feed ended with {codes[0]} and pineforge-live with {codes[1]}')
        with closing(sqlite3.connect(ledger)) as book:
            written, = book.execute('SELECT count(*) FROM inputs').fetchone()
        orders = subprocess.run([live, 'actions', '--ledger', str(ledger), '--after', '0'],
                                check=True, stdout=subprocess.PIPE, text=True).stdout.splitlines()
        found = json.loads(played.stdout)['inputs_committed'], written, len(orders)
        if found != (3, 3, 1):
            raise SystemExit('of 3 prices and 1 order, pineforge-live counts %d prices, and its ledger '
                             'holds %d prices and %d orders' % found)
        print('3 recorded prices went through both programs into the ledger, and 1 order came out')


if __name__ == '__main__':
    command, *arguments = sys.argv[1:] or ['']
    if command == 'system' and arguments:
        system(arguments)
    elif command == 'play' and len(arguments) == 3:
        play(*arguments)
    else:
        raise SystemExit(__doc__)
